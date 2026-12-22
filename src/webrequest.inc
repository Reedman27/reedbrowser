// SPDX-License-Identifier: AGPL-3.0-only
// Included at the end of extensions.cpp.
//
// Blocking webRequest (onBeforeRequest / onBeforeSendHeaders with "blocking").
//
// src/webprocess/reed-webprocess.cpp runs inside every web process and hooks
// WebKitWebPage::send-request. For requests that match a URL pattern of some
// extension's blocking listener it writes one JSON line to our Unix socket and
// waits for the answer. Here we map the page to its tab, ask each interested
// extension's background page in turn (window.__reedWRBlock in ext/api.js),
// and write back {cancel | redirectUrl | headers}.
//
// The socket lives in a private 0700 directory under the user runtime dir and
// is bind-mounted read-only into the web-process sandbox. A web process can
// only ask "what should happen to this request"; it cannot reach any other API.

namespace {

// Sec-Fetch-Dest (set by WebKit before send-request) -> webRequest.ResourceType
std::string wr_type(const std::string &dest, const std::string &method, const std::string &mode, const std::string &url) {
    static const std::map<std::string, std::string> m = {
        {"document", "main_frame"}, {"iframe", "sub_frame"}, {"frame", "sub_frame"}, {"style", "stylesheet"},
        {"script", "script"}, {"worker", "script"}, {"sharedworker", "script"}, {"serviceworker", "script"},
        {"audioworklet", "script"}, {"paintworklet", "script"}, {"image", "image"}, {"font", "font"},
        {"audio", "media"}, {"video", "media"}, {"track", "media"}, {"object", "object"}, {"embed", "object"},
        {"manifest", "web_manifest"}, {"report", "csp_report"}, {"xslt", "xslt"}};
    auto it = m.find(dest);
    if (it != m.end()) return it->second;
    if (dest == "empty") return (method == "POST" && mode == "no-cors") ? "beacon" : "xmlhttprequest";
    return guess_type(url, false);
}

std::string base_domain(const std::string &url) {
    std::string h;
    if (GUri *u = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr)) { if (g_uri_get_host(u)) h = g_uri_get_host(u); g_uri_unref(u); }
    if (h.empty()) return h;
    const char *b = soup_tld_get_base_domain(h.c_str(), nullptr);
    return b ? b : h;
}

struct WrConn {
    ExtensionManager::Impl *d;
    GSocketConnection *conn;
    GDataInputStream *in;
};

void wr_read_next(WrConn *c);

void wr_on_line(GObject *, GAsyncResult *res, gpointer ud) {
    auto *c = static_cast<WrConn *>(ud);
    gsize len = 0;
    GError *err = nullptr;
    char *line = g_data_input_stream_read_line_finish_utf8(c->in, res, &len, &err);
    if (!line) {  // web process went away
        if (err) g_error_free(err);
        g_object_unref(c->in);
        g_object_unref(c->conn);
        delete c;
        return;
    }
    c->d->wr_handle(g_io_stream_get_output_stream(G_IO_STREAM(c->conn)), line);
    g_free(line);
    wr_read_next(c);
}

void wr_read_next(WrConn *c) {
    g_data_input_stream_read_line_async(c->in, G_PRIORITY_HIGH, nullptr, wr_on_line, c);
}

} // namespace

WebKitWebView *ExtensionManager::Impl::view_for_page(guint64 page_id, int *tab_id) {
    for (auto &[v, info] : views)
        if (webkit_web_view_get_page_id(v) == page_id) { *tab_id = info.tab_id; return v; }
    return nullptr;
}

std::string ExtensionManager::Impl::wr_filters_json() const {
    std::set<std::string> all;
    for (auto &e : exts)
        if (e->enabled && !e->removed) {
            for (auto &p : e->wr_patterns) all.insert(p);
            if (e->wr_pending()) all.insert("<all_urls>");
        }
    std::string out = "[";
    for (auto &p : all) { if (out.size() > 1) out += ","; out += quote(p); }
    return out + "]";
}

void ExtensionManager::Impl::wr_broadcast() {
    if (!wr_service) return;
    webkit_web_context_send_message_to_all_extensions(
        webkit_web_context_get_default(), webkit_user_message_new("reed-wr-filters", g_variant_new_string(wr_filters_json().c_str())));
}

void ExtensionManager::Impl::wr_handle(GOutputStream *out, const std::string &line, int attempt) {
    Json req = parse(line);
    JsonObject *o = req.obj();
    if (!o) return;
    gint64 seq = member(o, "seq") ? json_node_get_int(member(o, "seq")) : 0;
    static const bool debug = g_getenv("REED_DEBUG_WEBREQUEST") != nullptr;
    auto reply = [out = G_OUTPUT_STREAM(g_object_ref(out)), seq](const std::string &body) {
        if (debug && !body.empty()) g_message("[webRequest]   #%" G_GINT64_FORMAT " -> %s", seq, body.c_str());
        std::string l = "{\"seq\":" + std::to_string(seq) + (body.empty() ? "" : "," + body) + "}\n";
        g_output_stream_write_all(out, l.data(), l.size(), nullptr, nullptr, nullptr);
        g_object_unref(out);
    };

    int tab = -1;
    guint64 page = member(o, "page") ? static_cast<guint64>(json_node_get_int(member(o, "page"))) : 0;
    if (debug) g_message("[webRequest] #%" G_GINT64_FORMAT " page %" G_GUINT64_FORMAT " asks about %s", seq, page, str_of(o, "url").c_str());
    if (!view_for_page(page, &tab)) {
        // Going to another site starts a new web process, and its first requests can overtake WebKit's message that
        // says which tab the process now belongs to. Allowing those would let them slip past every blocker.
        const std::string wanted_url = str_of(o, "url");
        const bool document = str_of(o, "dest") == "document";
        bool is_private = false;
        for (WebKitWebView *v : private_views)
            is_private |= webkit_web_view_get_page_id(v) == page || (document && wanted_url == (webkit_web_view_get_uri(v) ? webkit_web_view_get_uri(v) : ""));
        if (!is_private && document) {  // cannot wait: the tab switches only after this request. Match the address instead.
            int matches = 0;
            for (auto &[v, info] : views)
                if (webkit_web_view_is_loading(v) && wanted_url == (webkit_web_view_get_uri(v) ? webkit_web_view_get_uri(v) : "")) { tab = info.tab_id; ++matches; }
            if (matches != 1) tab = -1;
        } else if (!is_private && attempt < 60) {  // at most about a second
            struct Retry { Impl *d; GOutputStream *out; std::string line; int attempt; };
            g_timeout_add(16, +[](gpointer p) -> gboolean {
                std::unique_ptr<Retry> r(static_cast<Retry *>(p));
                r->d->wr_handle(r->out, r->line, r->attempt);
                g_object_unref(r->out);
                return G_SOURCE_REMOVE;
            }, new Retry{this, out, line, attempt + 1});  // takes over the reference that `reply` would have dropped
            return;
        }
        if (tab < 0) { if (debug) g_message("[webRequest]   not a tab: allowed"); reply(""); return; }  // extensions never see it
    }

    std::string url = str_of(o, "url"), doc = str_of(o, "doc"), method = str_of(o, "method", "GET"), dest = str_of(o, "dest"), mode;
    std::string headers = "[";
    if (JsonArray *ha = arr_of(o, "headers"))
        for (guint i = 0; i < json_array_get_length(ha); i++) {
            JsonArray *pr = json_array_get_array_element(ha, i);
            if (!pr || json_array_get_length(pr) < 2) continue;
            const char *n = json_array_get_string_element(pr, 0), *v = json_array_get_string_element(pr, 1);
            if (!n || !v) continue;
            if (!g_ascii_strcasecmp(n, "Sec-Fetch-Mode")) mode = v;
            if (headers.size() > 1) headers += ",";
            headers += "{\"name\":" + quote(n) + ",\"value\":" + quote(v) + "}";
        }
    headers += "]";
    std::string type = wr_type(dest, method, mode, url);
    bool main = type == "main_frame";
    static unsigned long counter = 0;
    std::string origin = (doc.empty() || doc == "about:blank" || (main && doc == url)) ? "" : doc;
    bool third = !origin.empty() && base_domain(origin) != base_domain(url);
    std::string det = "{\"requestId\":" + quote("wr" + std::to_string(++counter)) + ",\"url\":" + quote(url) + ",\"method\":" + quote(method) +
                      ",\"type\":" + quote(type) + ",\"tabId\":" + std::to_string(tab) + ",\"frameId\":" + (type == "sub_frame" ? "1" : "0") +
                      ",\"parentFrameId\":" + (main ? "-1" : "0") + ",\"timeStamp\":" + std::to_string(g_get_real_time() / 1000.0) +
                      ",\"thirdParty\":" + (third ? "true" : "false") + ",\"incognito\":false,\"cookieStoreId\":\"firefox-default\"" +
                      ",\"frameAncestors\":[],\"urlClassification\":{\"firstParty\":[],\"thirdParty\":[]},\"requestHeaders\":" + headers;
    if (!origin.empty()) det += ",\"originUrl\":" + quote(origin);
    if (!main && !doc.empty()) det += ",\"documentUrl\":" + quote(doc);
    det += "}";

    // Ask each extension in turn; the first cancel or redirect wins, header changes carry over to the next one.
    std::vector<std::string> order;
    for (auto &e : exts)
        if (e->enabled && !e->removed && (!e->wr_patterns.empty() || e->wr_pending()) && e->has_permission("webRequestBlocking") &&
            (!e->bg_page.empty() || !e->bg_scripts.empty()) &&
            (e->host_allowed(url) || (!origin.empty() && e->host_allowed(origin))))
            order.push_back(e->uuid);
    if (order.empty()) { reply(""); return; }

    struct Chain { std::vector<std::string> order; std::string det; bool headers_changed = false; std::string headers_out; };
    auto ch = std::make_shared<Chain>(Chain{std::move(order), det, false, ""});
    // Each pending callback holds the chain alive; the step function only refers to itself weakly (no cycle).
    using Step = std::function<void(size_t)>;
    auto step = std::make_shared<Step>();
    std::weak_ptr<Step> wstep = step;
    *step = [this, ch, wstep, reply](size_t i) {
        auto self = wstep.lock();
        if (i >= ch->order.size()) { reply(ch->headers_changed ? "\"headers\":" + ch->headers_out : ""); return; }
        Ext *e = by_uuid(ch->order[i]);
        if (!e || !e->enabled || e->removed) { (*self)(i + 1); return; }
        // Like Firefox, requests wait for a starting background page instead of slipping past its listeners.
        // (The web process gives up after its timeout and allows the request if this takes too long.)
        if (!e->bg_ready) { e->waiting.push_back([self, i]() { (*self)(i); }); return; }
        run_js(e->bg, "", "return window.__reedWRBlock ? await window.__reedWRBlock(JSON.parse(p)) : null;", ch->det,
               [ch, self, reply, i](bool ok, const std::string &json) {
                   Json r = parse(ok ? json : "null");
                   JsonObject *ro = r.obj();
                   if (ro && bool_of(ro, "cancel", false)) { reply("\"cancel\":true"); return; }
                   std::string redirect = ro ? str_of(ro, "redirectUrl") : "";
                   if (!redirect.empty()) { reply("\"redirectUrl\":" + quote(redirect)); return; }
                   if (JsonArray *ha = ro ? arr_of(ro, "requestHeaders") : nullptr) {
                       std::string pairs = "[", objs = "[";
                       for (guint k = 0; k < json_array_get_length(ha); k++) {
                           JsonObject *h = json_array_get_object_element(ha, k);
                           if (!h) continue;
                           std::string n = str_of(h, "name"), v = str_of(h, "value");
                           if (n.empty()) continue;
                           if (pairs.size() > 1) { pairs += ","; objs += ","; }
                           pairs += "[" + quote(n) + "," + quote(v) + "]";
                           objs += "{\"name\":" + quote(n) + ",\"value\":" + quote(v) + "}";
                       }
                       ch->headers_changed = true;
                       ch->headers_out = pairs + "]";
                       Json dj = parse(ch->det);  // later extensions see the modified headers
                       if (JsonObject *dob = dj.obj()) {
                           Json hn = parse(objs + "]");
                           json_object_set_member(dob, "requestHeaders", json_node_copy(hn.n));
                           ch->det = dump(dj.n);
                       }
                   }
                   (*self)(i + 1);
               });
    };
    (*step)(0);
}

void ExtensionManager::enable_request_hooks(const std::string &module_dir) {
    Impl *d = d_.get();
    if (d->wr_service) return;
    std::string so = module_dir + "/libreed-webprocess.so";
    if (!g_file_test(so.c_str(), G_FILE_TEST_EXISTS)) {
        g_message("ReedBrowser: %s not found; extensions get observe-only webRequest", so.c_str());
        return;
    }
    std::string dir = std::string(g_get_user_runtime_dir()) + "/reedbrowser-" + std::to_string(getpid());
    if (g_mkdir_with_parents(dir.c_str(), 0700) != 0) return;
    chmod(dir.c_str(), 0700);
    d->wr_socket_path = dir + "/webrequest.sock";
    unlink(d->wr_socket_path.c_str());
    GSocketAddress *addr = g_unix_socket_address_new(d->wr_socket_path.c_str());
    d->wr_service = g_socket_service_new();
    GError *err = nullptr;
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(d->wr_service), addr, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, nullptr, nullptr, &err)) {
        g_warning("ReedBrowser: cannot listen on %s: %s", d->wr_socket_path.c_str(), err->message);
        g_error_free(err);
        g_object_unref(addr);
        g_clear_object(&d->wr_service);
        return;
    }
    g_object_unref(addr);
    gboolean (*on_incoming)(GSocketService *, GSocketConnection *, GObject *, gpointer) = [](GSocketService *, GSocketConnection *conn, GObject *, gpointer ud) -> gboolean {
        auto *c = new WrConn{static_cast<Impl *>(ud), G_SOCKET_CONNECTION(g_object_ref(conn)), nullptr};
        c->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
        g_data_input_stream_set_newline_type(c->in, G_DATA_STREAM_NEWLINE_TYPE_LF);
        wr_read_next(c);
        return TRUE;
    };
    g_signal_connect(d->wr_service, "incoming", G_CALLBACK(on_incoming), d);
    g_socket_service_start(d->wr_service);

    // Clean the socket up at exit (best effort; a stale directory is harmless and removed on the next run with this pid).
    static std::string cleanup_sock, cleanup_dir;
    cleanup_sock = d->wr_socket_path;
    cleanup_dir = dir;
    atexit(+[]() { unlink(cleanup_sock.c_str()); rmdir(cleanup_dir.c_str()); });

    WebKitWebContext *wc = webkit_web_context_get_default();
    webkit_web_context_add_path_to_sandbox(wc, dir.c_str(), TRUE);
    if (!g_str_has_prefix(module_dir.c_str(), "/usr/")) webkit_web_context_add_path_to_sandbox(wc, module_dir.c_str(), TRUE);
    struct Init { Impl *d; std::string dir; };
    auto *init = new Init{d, module_dir};
    void (*on_init)(WebKitWebContext *, gpointer) = [](WebKitWebContext *ctx, gpointer ud) {
        auto *in = static_cast<Init *>(ud);
        webkit_web_context_set_web_process_extensions_directory(ctx, in->dir.c_str());
        // The current filters go in the init data so a fresh web process blocks from its very first request.
        webkit_web_context_set_web_process_extensions_initialization_user_data(
            ctx, g_variant_new("(ss)", in->d->wr_socket_path.c_str(), in->d->wr_filters_json().c_str()));
    };
    g_signal_connect_data(wc, "initialize-web-process-extensions", G_CALLBACK(on_init), init,
                          +[](gpointer p, GClosure *) { delete static_cast<Init *>(p); }, GConnectFlags(0));
}
