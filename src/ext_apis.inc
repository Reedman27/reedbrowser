// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
//
// More WebExtensions APIs: commands (keyboard shortcuts), notifications, permissions.request with a
// consent prompt, downloads, bookmarks/history/search (backed by the browser's own store), and the
// rest of the tabs/windows surface. Included at the end of extensions.cpp so it can use the runtime's
// internals; it is not a separate translation unit.
//
// Behaviour follows the MDN WebExtensions reference and the API groups Epiphany's
// src/webextension/api/*.c implements (GPL-3.0-or-later; compatible with AGPL-3.0 via section 13).

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "Ctrl+Shift+Y", "Alt+Comma", "MacCtrl+F2" -> GDK keyval + modifiers. Returns false if unparsable.
bool parse_shortcut(const std::string &spec, guint *keyval, GdkModifierType *mods) {
    *keyval = 0;
    unsigned m = 0;
    std::stringstream ss(spec);
    std::string part;
    std::vector<std::string> parts;
    while (std::getline(ss, part, '+')) {
        auto f = part.find_first_not_of(' '), l = part.find_last_not_of(' ');
        if (f != std::string::npos) parts.push_back(part.substr(f, l - f + 1));
    }
    if (parts.empty()) return false;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        std::string p = lower(parts[i]);
        if (p == "ctrl" || p == "command" || p == "macctrl") m |= GDK_CONTROL_MASK;
        else if (p == "alt" || p == "option") m |= GDK_ALT_MASK;
        else if (p == "shift") m |= GDK_SHIFT_MASK;
        else return false;
    }
    std::string k = parts.back();
    static const std::map<std::string, guint> named = {
        {"comma", GDK_KEY_comma}, {"period", GDK_KEY_period}, {"home", GDK_KEY_Home}, {"end", GDK_KEY_End},
        {"pageup", GDK_KEY_Page_Up}, {"pagedown", GDK_KEY_Page_Down}, {"space", GDK_KEY_space}, {"insert", GDK_KEY_Insert},
        {"delete", GDK_KEY_Delete}, {"up", GDK_KEY_Up}, {"down", GDK_KEY_Down}, {"left", GDK_KEY_Left}, {"right", GDK_KEY_Right},
        {"medianexttrack", GDK_KEY_AudioNext}, {"mediaprevtrack", GDK_KEY_AudioPrev}, {"mediaplaypause", GDK_KEY_AudioPlay},
        {"mediastop", GDK_KEY_AudioStop}};
    if (k.size() == 1 && std::isalnum(static_cast<unsigned char>(k[0]))) *keyval = gdk_keyval_to_lower(gdk_unicode_to_keyval(static_cast<guint32>(std::tolower(static_cast<unsigned char>(k[0])))));
    else if (auto it = named.find(lower(k)); it != named.end()) *keyval = it->second;
    else if ((k[0] == 'F' || k[0] == 'f') && k.size() <= 3 && std::isdigit(static_cast<unsigned char>(k[1]))) {
        int n = std::atoi(k.c_str() + 1);
        if (n >= 1 && n <= 12) *keyval = GDK_KEY_F1 + static_cast<guint>(n - 1);
    }
    *mods = static_cast<GdkModifierType>(m);
    // Firefox requires a modifier unless the key is a function or media key.
    bool bare_ok = (*keyval >= GDK_KEY_F1 && *keyval <= GDK_KEY_F12) || lower(k).rfind("media", 0) == 0;
    return *keyval != 0 && (m != 0 || bare_ok);
}

std::string base64_of(const guchar *data, gsize len) {
    gchar *b = g_base64_encode(data, len);
    std::string out = b ? b : "";
    g_free(b);
    return out;
}

std::string downloads_dir() {
    const char *d = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    std::string dir = d && *d ? d : std::string(g_get_home_dir()) + "/Downloads";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

std::string unique_path(const std::string &dir, std::string name) {
    for (char &c : name) if (c == '/' || c == '\\') c = '_';
    if (name.empty() || name == "." || name == "..") name = "download";
    std::string path = dir + "/" + name;
    for (int n = 1; fs::exists(path); ++n) {
        auto dot = name.find_last_of('.');
        std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
        std::string ext = dot == std::string::npos || dot == 0 ? "" : name.substr(dot);
        path = dir + "/" + stem + " (" + std::to_string(n) + ")" + ext;
    }
    return path;
}

std::vector<std::string> json_strings(JsonNode *n) {
    std::vector<std::string> out;
    if (!n || !JSON_NODE_HOLDS_ARRAY(n)) return out;
    JsonArray *a = json_node_get_array(n);
    for (guint i = 0; i < json_array_get_length(a); ++i) {
        JsonNode *e = json_array_get_element(a, i);
        if (JSON_NODE_HOLDS_VALUE(e) && json_node_get_value_type(e) == G_TYPE_STRING) out.push_back(json_node_get_string(e));
    }
    return out;
}

int int_of(JsonObject *o, const char *k, int def) {
    JsonNode *n = o ? member(o, k) : nullptr;
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) == G_TYPE_STRING) return def;
    return static_cast<int>(json_node_get_int(n));
}

}  // namespace

struct DlCtx { ExtensionManager::Impl *mgr; guint64 id; };
static void dl_settle(DlCtx *x, WebKitDownload *d, const char *state) {
    for (auto &rec : x->mgr->downloads) {
        if (rec.id != x->id || rec.dl != d || rec.state != "in_progress") continue;
        rec.state = state;
        if (const char *dest = webkit_download_get_destination(d)) {
            gchar *path = g_filename_from_uri(dest, nullptr, nullptr);
            rec.filename = path ? path : dest;
            g_free(path);
        }
        Ext *owner = x->mgr->by_uuid(rec.uuid);
        std::string ev = "[{\"id\":" + std::to_string(rec.id) + ",\"state\":{\"previous\":\"in_progress\",\"current\":" + quote(rec.state) + "}}]";
        if (owner && owner->enabled) x->mgr->fire(*owner, "downloads.onChanged", ev, false);
    }
}

void ExtensionManager::Impl::parse_commands(Ext &e) {
    e.commands.clear();
    JsonNode *cn = member(e.manifest.obj(), "commands");
    if (!cn || !JSON_NODE_HOLDS_OBJECT(cn)) return;
    JsonObject *co = json_node_get_object(cn);
    GList *names = json_object_get_members(co);
    for (GList *l = names; l; l = l->next) {
        const char *name = static_cast<const char *>(l->data);
        JsonObject *c = json_node_get_object(json_object_get_member(co, name));
        if (!c) continue;
        Ext::Command cmd;
        cmd.name = name;
        cmd.description = localize(e, str_of(c, "description"));
        if (JsonNode *sk = member(c, "suggested_key"); sk && JSON_NODE_HOLDS_OBJECT(sk)) {
            JsonObject *s = json_node_get_object(sk);
            cmd.shortcut = str_of(s, "linux", str_of(s, "default"));
        }
        // User overrides (commands.update) are stored per extension.
        std::string over = read_file(store_dir + "/" + e.uuid + "/shortcut-" + sha_key(cmd.name));
        if (!over.empty()) cmd.shortcut = over == "-" ? "" : over;
        if (!cmd.shortcut.empty() && !parse_shortcut(cmd.shortcut, &cmd.keyval, &cmd.mods)) cmd.keyval = 0;
        e.commands.push_back(cmd);
    }
    g_list_free(names);
}

std::string ExtensionManager::Impl::download_json(const DownloadRec &d) {
    bool exists = !d.filename.empty() && fs::exists(d.filename);
    guint64 got = d.dl ? webkit_download_get_received_data_length(d.dl) : (exists ? fs::file_size(d.filename) : 0);
    return "{\"id\":" + std::to_string(d.id) + ",\"url\":" + quote(d.url) + ",\"finalUrl\":" + quote(d.url) +
           ",\"filename\":" + quote(d.filename) + ",\"state\":" + quote(d.state) + ",\"exists\":" + (exists ? "true" : "false") +
           ",\"paused\":false,\"canResume\":false,\"danger\":\"safe\",\"incognito\":false,\"bytesReceived\":" + std::to_string(got) +
           ",\"totalBytes\":-1,\"fileSize\":-1,\"mime\":\"\",\"byExtensionId\":" + quote(by_uuid(d.uuid) ? by_uuid(d.uuid)->id : "") + "}";
}

bool ExtensionManager::Impl::dispatch_more(MsgCtx *c, const std::string &op, JsonObject *args, ReplyHandle *r) {
    Ext &e = *c->ext;

    // ------------------------------------------------------------------ permissions
    if (op.rfind("perm.", 0) == 0) {
        JsonObject *m = e.manifest.obj();
        std::set<std::string> required, optional;
        for (auto &p : strings_of(m, "permissions")) required.insert(p);
        for (auto &p : strings_of(m, "host_permissions")) required.insert(p);
        for (auto &p : strings_of(m, "optional_permissions")) optional.insert(p);
        for (auto &p : strings_of(m, "optional_host_permissions")) optional.insert(p);
        auto is_origin = [](const std::string &p) { return p == "<all_urls>" || p.find("://") != std::string::npos; };
        auto have = [&](const std::string &p) {
            if (required.count(p) || e.granted.count(p)) return true;
            if (!is_origin(p)) return false;
            for (const auto *set : {&required, &e.granted})  // an origin is held if any held host pattern covers it
                for (auto &h : *set) if (is_origin(h) && matchpattern::covers(h, p)) return true;
            return false;
        };
        JsonObject *q = json_node_get_object(member(args, "p"));
        std::vector<std::string> asked = json_strings(q ? member(q, "permissions") : nullptr);
        for (auto &o : json_strings(q ? member(q, "origins") : nullptr)) asked.push_back(o);
        auto perms_json = [is_origin](const std::vector<std::string> &list) {
            std::string ps = "[", os = "[";
            for (auto &p : list) { std::string &t = is_origin(p) ? os : ps; if (t.size() > 1) t += ","; t += quote(p); }
            return "{\"permissions\":" + ps + "],\"origins\":" + os + "]}";
        };
        if (op == "perm.getAll") {
            std::vector<std::string> all(required.begin(), required.end());
            for (auto &g : e.granted) if (!required.count(g)) all.push_back(g);
            respond_ok(r, perms_json(all));
            return true;
        }
        if (op == "perm.contains") {
            bool ok = true;
            for (auto &p : asked) ok = ok && have(p);
            respond_ok(r, ok ? "true" : "false");
            return true;
        }
        if (op == "perm.remove") {
            std::vector<std::string> gone;
            for (auto &p : asked) {
                if (required.count(p)) { respond_err(r, "Cannot remove required permission " + p); return true; }
                if (e.granted.erase(p)) gone.push_back(p);
            }
            if (!gone.empty()) { save_registry(); fire(e, "permissions.onRemoved", "[" + perms_json(gone) + "]", false); }
            respond_ok(r, gone.empty() ? "false" : "true");
            return true;
        }
        if (op == "perm.request") {
            std::vector<std::string> missing;
            for (auto &p : asked) {
                if (have(p)) continue;
                bool declared = optional.count(p) > 0;
                if (!declared && is_origin(p)) for (auto &o : optional) if (is_origin(o) && matchpattern::covers(o, p)) declared = true;
                if (!declared) {
                    respond_err(r, "Cannot request permission " + p + " since it was not declared in optional_permissions");
                    return true;
                }
                missing.push_back(p);
            }
            if (missing.empty()) { respond_ok(r, "true"); return true; }
            if (!host.confirm) { respond_ok(r, "false"); return true; }
            std::string body = e.name + " is asking for additional access:\n\n";
            for (auto &p : missing) body += "  • " + p + "\n";
            body += "\nAllow it?";
            host.confirm(e.name + " wants more permissions", body, [this, &e, missing, r, perms_json](bool yes) {
                if (yes && !e.removed) {
                    for (auto &p : missing) e.granted.insert(p);
                    save_registry();
                    fire(e, "permissions.onAdded", "[" + perms_json(missing) + "]", false);
                }
                respond_ok(r, yes ? "true" : "false");
            });
            return true;
        }
        respond_err(r, "unknown " + op);
        return true;
    }

    // ------------------------------------------------------------------ commands
    if (op == "commands.getAll") {
        std::string out = "[";
        for (auto &cmd : e.commands) {
            if (out.size() > 1) out += ",";
            out += "{\"name\":" + quote(cmd.name) + ",\"description\":" + quote(cmd.description) + ",\"shortcut\":" + quote(cmd.shortcut) + "}";
        }
        respond_ok(r, out + "]");
        return true;
    }
    if (op == "commands.update" || op == "commands.reset") {
        std::string name = str_of(args, "name");
        std::string shortcut = op == "commands.reset" ? "" : str_of(args, "shortcut");
        guint kv; GdkModifierType mods;
        if (!shortcut.empty() && !parse_shortcut(shortcut, &kv, &mods)) { respond_err(r, "Invalid shortcut: " + shortcut); return true; }
        std::string path = store_dir + "/" + e.uuid + "/shortcut-" + sha_key(name);
        std::error_code ec;
        if (op == "commands.reset") fs::remove(path, ec); else write_file(path, shortcut.empty() ? "-" : shortcut);
        parse_commands(e);
        respond_ok(r, "null");
        return true;
    }

    // ------------------------------------------------------------------ notifications
    if (op.rfind("notifications.", 0) == 0) {
        GApplication *app = g_application_get_default();
        if (op == "notifications.create") {
            std::string id = str_of(args, "id");
            if (id.empty()) id = random_uuid();
            JsonObject *o = json_node_get_object(member(args, "opts"));
            GNotification *n = g_notification_new(str_of(o, "title", e.name).c_str());
            g_notification_set_body(n, str_of(o, "message").c_str());
            std::string icon = str_of(o, "iconUrl");
            if (!icon.empty() && icon.find("://") == std::string::npos) {
                std::string p = (fs::path(e.dir) / fs::path(icon).relative_path()).lexically_normal().string();
                if (p.rfind(e.dir, 0) == 0 && fs::exists(p)) { GFile *f = g_file_new_for_path(p.c_str()); GIcon *gi = g_file_icon_new(f); g_notification_set_icon(n, gi); g_object_unref(gi); g_object_unref(f); }
            }
            g_notification_set_default_action_and_target(n, "app.ext-notification", "s", (e.uuid + "\n" + id).c_str());
            if (app) g_application_send_notification(app, ("ext-" + e.uuid + "-" + id).c_str(), n);
            g_object_unref(n);
            e.notifications.insert(id);
            respond_ok(r, quote(id));
            return true;
        }
        if (op == "notifications.clear") {
            std::string id = str_of(args, "id");
            bool had = e.notifications.erase(id) > 0;
            if (app && had) g_application_withdraw_notification(app, ("ext-" + e.uuid + "-" + id).c_str());
            if (had) fire(e, "notifications.onClosed", "[" + quote(id) + ",false]", false);
            respond_ok(r, had ? "true" : "false");
            return true;
        }
        if (op == "notifications.getAll") {
            std::string out = "{";
            for (auto &id : e.notifications) { if (out.size() > 1) out += ","; out += quote(id) + ":true"; }
            respond_ok(r, out + "}");
            return true;
        }
        respond_err(r, op + " is not supported");
        return true;
    }

    // ------------------------------------------------------------------ downloads
    if (op.rfind("downloads.", 0) == 0) {
        auto find = [&](guint64 id) -> DownloadRec * { for (auto &d : downloads) if (d.id == id) return &d; return nullptr; };
        if (op == "downloads.download") {
            JsonObject *o = json_node_get_object(member(args, "o"));
            std::string url = str_of(o, "url"), filename = fs::path(str_of(o, "filename")).filename().string();
            std::string data = str_of(args, "data");  // blob:/data: URLs are read in the page and passed as base64
            DownloadRec rec; rec.id = next_download_id++; rec.uuid = e.uuid; rec.url = url;
            if (!data.empty()) {
                gsize len = 0;
                guchar *raw = g_base64_decode(data.c_str(), &len);
                std::string name = filename.empty() ? "download" : filename;
                rec.filename = unique_path(downloads_dir(), name);
                bool ok = write_file(rec.filename, std::string(reinterpret_cast<char *>(raw), len));
                g_free(raw);
                if (!ok) { respond_err(r, "Could not write the file"); return true; }
                rec.state = "complete";
                downloads.push_back(rec);
                respond_ok(r, std::to_string(rec.id));
                fire(e, "downloads.onCreated", "[" + download_json(rec) + "]", false);
                fire(e, "downloads.onChanged", "[{\"id\":" + std::to_string(rec.id) + ",\"state\":{\"previous\":\"in_progress\",\"current\":\"complete\"}}]", false);
                return true;
            }
            if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0 && url.rfind("moz-extension://" + e.uuid + "/", 0) != 0) {
                respond_err(r, "Type error for parameter options: url is not a downloadable URL"); return true;
            }
            WebKitDownload *dl = webkit_network_session_download_uri(session, url.c_str());
            if (!dl) { respond_err(r, "Download failed to start"); return true; }
            if (!filename.empty()) g_object_set_data_full(G_OBJECT(dl), "reed-suggested-name", g_strdup(filename.c_str()), g_free);
            rec.dl = dl;  // owned (transfer full); released when it settles
            downloads.push_back(rec);
            auto *ctx = new DlCtx{this, rec.id};
            g_object_set_data_full(G_OBJECT(dl), "reed-dlctx", ctx, +[](gpointer p) { delete static_cast<DlCtx *>(p); });
            g_signal_connect(dl, "failed", G_CALLBACK(+[](WebKitDownload *d, GError *, gpointer ud) { dl_settle(static_cast<DlCtx *>(ud), d, "interrupted"); }), ctx);
            // After "failed" WebKit also emits "finished"; dl_settle() only acts on the first.
            g_signal_connect(dl, "finished", G_CALLBACK(+[](WebKitDownload *d, gpointer ud) { dl_settle(static_cast<DlCtx *>(ud), d, "complete"); }), ctx);
            respond_ok(r, std::to_string(rec.id));
            fire(e, "downloads.onCreated", "[" + download_json(downloads.back()) + "]", false);
            return true;
        }
        if (op == "downloads.search" || op == "downloads.erase") {
            JsonObject *q = json_node_get_object(member(args, "q"));
            int want_id = int_of(q, "id", -1);
            std::string want_state = str_of(q, "state"), want_url = str_of(q, "url");
            std::string out = "[";
            std::vector<guint64> hit;
            for (auto &d : downloads) {
                if (d.uuid != e.uuid) continue;  // extensions only see their own downloads
                if (want_id >= 0 && d.id != static_cast<guint64>(want_id)) continue;
                if (!want_state.empty() && d.state != want_state) continue;
                if (!want_url.empty() && d.url != want_url) continue;
                if (out.size() > 1) out += ",";
                out += op == "downloads.erase" ? std::to_string(d.id) : download_json(d);
                hit.push_back(d.id);
            }
            if (op == "downloads.erase")
                downloads.erase(std::remove_if(downloads.begin(), downloads.end(), [&](DownloadRec &d) {
                    if (std::find(hit.begin(), hit.end(), d.id) == hit.end()) return false;
                    if (d.dl) g_object_unref(d.dl);
                    return true;
                }), downloads.end());
            respond_ok(r, out + "]");
            return true;
        }
        DownloadRec *d = find(static_cast<guint64>(int_of(args, "id", -1)));
        if (op == "downloads.showDefaultFolder") {
            gchar *u = g_filename_to_uri(downloads_dir().c_str(), nullptr, nullptr);
            if (u) { g_app_info_launch_default_for_uri(u, nullptr, nullptr); g_free(u); }
            respond_ok(r, "null");
            return true;
        }
        if (!d || d->uuid != e.uuid) { respond_err(r, "Invalid download id"); return true; }
        if (op == "downloads.cancel") {
            if (d->dl && d->state == "in_progress") webkit_download_cancel(d->dl);
            respond_ok(r, "null");
            return true;
        }
        if (op == "downloads.open" || op == "downloads.show") {
            if (d->state != "complete") { respond_err(r, "Download is not complete"); return true; }
            std::string target = op == "downloads.open" ? d->filename : fs::path(d->filename).parent_path().string();
            gchar *u = g_filename_to_uri(target.c_str(), nullptr, nullptr);
            if (u) { g_app_info_launch_default_for_uri(u, nullptr, nullptr); g_free(u); }
            respond_ok(r, op == "downloads.show" ? "true" : "null");
            return true;
        }
        if (op == "downloads.removeFile") {
            std::error_code ec;
            fs::remove(d->filename, ec);
            respond_ok(r, "null");
            return true;
        }
        respond_err(r, op + " is not supported");
        return true;
    }

    // ------------------------------------------------------------------ bookmarks / history / search (browser data)
    if (op.rfind("bookmarks.", 0) == 0 || op.rfind("history.", 0) == 0 || op.rfind("search.", 0) == 0) {
        if (!host.data_api) { respond_err(r, op + " is not available"); return true; }
        std::string a = "{}";
        if (args) { Json tmp(json_node_alloc()); json_node_init_object(tmp.n, args); a = dump(tmp.n); }
        std::string out;
        if (!host.data_api(op, a, &out)) { respond_err(r, out.empty() ? op + " failed" : out); return true; }
        respond_ok(r, out.empty() ? "null" : out);
        // Tell every extension that can see bookmarks what changed.
        if (op == "bookmarks.create" || op == "bookmarks.remove" || op == "bookmarks.update") {
            std::string evname = op == "bookmarks.create" ? "bookmarks.onCreated" : op == "bookmarks.remove" ? "bookmarks.onRemoved" : "bookmarks.onChanged";
            Json created = parse(out);
            std::string id = op == "bookmarks.create" ? str_of(created.obj(), "id") : str_of(args, "id");
            for (auto &x : exts) if (x->enabled && x->bg && x->has_permission("bookmarks")) fire(*x, evname, "[" + quote(id) + "," + out + "]", false);
        }
        return true;
    }

    // ------------------------------------------------------------------ tabs / windows extras
    auto view_of = [&](int id) -> WebKitWebView * {
        if (id < 0 && host.list_tabs) for (auto &t : host.list_tabs()) if (t.active) id = t.id;
        auto it = tab_views.find(id);
        return it == tab_views.end() ? nullptr : it->second;
    };
    auto tab_reply = [&](int id) {
        if (host.list_tabs) for (auto &t : host.list_tabs()) if (t.id == id) { respond_ok(r, tab_json(t, &e)); return; }
        respond_ok(r, "null");
    };
    if (op == "tabs.duplicate") {
        int id = int_of(args, "id", -1);
        std::string url;
        if (host.list_tabs) for (auto &t : host.list_tabs()) if (t.id == id) url = t.url;
        if (url.empty() || !host.open_tab) { respond_err(r, "Invalid tab ID: " + std::to_string(id)); return true; }
        tab_reply(host.open_tab(url, true));
        return true;
    }
    if (op == "tabs.goBack" || op == "tabs.goForward") {
        WebKitWebView *v = view_of(int_of(args, "id", -1));
        if (!v) { respond_err(r, "Invalid tab ID"); return true; }
        if (op == "tabs.goBack") webkit_web_view_go_back(v); else webkit_web_view_go_forward(v);
        respond_ok(r, "null");
        return true;
    }
    if (op == "tabs.getZoom" || op == "tabs.setZoom") {
        WebKitWebView *v = view_of(int_of(args, "id", -1));
        if (!v) { respond_err(r, "Invalid tab ID"); return true; }
        if (op == "tabs.getZoom") { respond_ok(r, std::to_string(webkit_web_view_get_zoom_level(v))); return true; }
        JsonNode *zn = member(args, "zoom");
        double z = zn && JSON_NODE_HOLDS_VALUE(zn) ? json_node_get_double(zn) : 0.0;
        if (z <= 0) z = 1.0;
        if (z < 0.3 || z > 5.0) { respond_err(r, "Zoom value is out of range (0.3-5)"); return true; }
        webkit_web_view_set_zoom_level(v, z);
        respond_ok(r, "null");
        return true;
    }
    if (op == "tabs.move") {
        int index = int_of(args, "index", -1);
        JsonNode *idn = member(args, "ids");
        if (idn && JSON_NODE_HOLDS_ARRAY(idn) && host.move_tab) {
            JsonArray *a = json_node_get_array(idn);
            for (guint i = 0; i < json_array_get_length(a); ++i) host.move_tab(static_cast<int>(json_array_get_int_element(a, i)), index < 0 ? -1 : index + static_cast<int>(i));
        }
        respond_ok(r, "[]");
        return true;
    }
    if (op == "tabs.discard" || op == "tabs.hide" || op == "tabs.show" || op == "tabs.highlight") { respond_ok(r, "[]"); return true; }
    if (op == "tabs.captureVisibleTab") {
        int tid = -1; std::string turl;
        if (!tab_target(e, nullptr, &tid, &turl) || !tab_access(e, tid, turl)) { respond_err(r, "Missing activeTab permission or host permission for the tab"); return true; }
        WebKitWebView *v = view_of(tid);
        if (!v) { respond_err(r, "No active tab"); return true; }
        webkit_web_view_get_snapshot(v, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
            [](GObject *src, GAsyncResult *res, gpointer ud) {
                auto *rr = static_cast<std::pair<Impl *, ReplyHandle *> *>(ud);
                GError *err = nullptr;
                GdkTexture *tex = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(src), res, &err);
                if (!tex) { rr->first->respond_err(rr->second, err ? err->message : "snapshot failed"); if (err) g_error_free(err); delete rr; return; }
                GBytes *png = gdk_texture_save_to_png_bytes(tex);
                gsize len = 0;
                const guchar *data = static_cast<const guchar *>(g_bytes_get_data(png, &len));
                rr->first->respond_ok(rr->second, quote("data:image/png;base64," + base64_of(data, len)));
                g_bytes_unref(png);
                g_object_unref(tex);
                delete rr;
            }, new std::pair<Impl *, ReplyHandle *>(this, r));
        return true;
    }
    if (op == "windows.create") {
        JsonObject *o = json_node_get_object(member(args, "o"));
        std::vector<std::string> urls = json_strings(o ? member(o, "url") : nullptr);
        if (urls.empty() && o) { std::string u = str_of(o, "url"); if (!u.empty()) urls.push_back(u); }
        if (urls.empty()) urls.push_back("about:blank");
        std::string tabs = "[";
        for (auto &u : urls) {
            if (u.rfind("http", 0) != 0 && u.rfind("moz-extension://", 0) != 0 && u != "about:blank") continue;
            if (u.rfind("moz-extension://", 0) == 0 && u.rfind("moz-extension://" + e.uuid + "/", 0) != 0) continue;
            int id = host.open_tab ? host.open_tab(u, true) : -1;
            if (host.list_tabs) for (auto &t : host.list_tabs()) if (t.id == id) { if (tabs.size() > 1) tabs += ","; tabs += tab_json(t, &e); }
        }
        respond_ok(r, "{\"id\":1,\"focused\":true,\"incognito\":false,\"type\":\"normal\",\"state\":\"normal\",\"alwaysOnTop\":false,\"tabs\":" + tabs + "]}");
        return true;
    }
    return false;
}

bool ExtensionManager::handle_key(guint keyval, GdkModifierType mods, int active_tab) {
    const unsigned want = GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK;
    keyval = gdk_keyval_to_lower(keyval);
    for (auto &e : d_->exts) {
        if (!e->enabled) continue;
        for (auto &cmd : e->commands) {
            if (!cmd.keyval || cmd.keyval != keyval || (static_cast<unsigned>(mods) & want) != (static_cast<unsigned>(cmd.mods) & want)) continue;
            if (cmd.name == "_execute_action" || cmd.name == "_execute_browser_action" || cmd.name == "_execute_page_action") {
                if (!e->popup.empty() && d_->on_open_popup) d_->on_open_popup(e->uuid);
                else action_clicked(e->uuid, active_tab);
                return true;
            }
            if (cmd.name.rfind("_execute_", 0) == 0) return true;  // sidebar: not available
            if (!e->bg) return true;
            e->active_tab_grants.insert(active_tab);  // a shortcut is a user gesture: grants activeTab like Firefox
            std::string tab = "null";
            if (d_->host.list_tabs) for (auto &t : d_->host.list_tabs()) if (t.id == active_tab) tab = d_->tab_json(t, e.get());
            d_->fire(*e, "commands.onCommand", "[" + quote(cmd.name) + "," + tab + "]", false);
            return true;
        }
    }
    return false;
}

void ExtensionManager::set_popup_opener(std::function<void(const std::string &)> open_popup) { d_->on_open_popup = std::move(open_popup); }

void ExtensionManager::notification_clicked(const std::string &uuid, const std::string &id) {
    Ext *e = d_->by_uuid(uuid);
    if (!e || !e->enabled || !e->notifications.count(id)) return;
    d_->fire(*e, "notifications.onClicked", "[" + quote(id) + "]", false);
}
