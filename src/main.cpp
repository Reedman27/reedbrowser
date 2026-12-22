// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
// ReedBrowser 0.7.0: native GTK4 + WebKitGTK 6.0 browser.
// WebKit owns rendering, GPU compositing, networking and renderer isolation.

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <gdk/gdkkeysyms.h>
#include <webkit/webkit.h>
#include <sqlite3.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <utility>

#include "store.hpp"
#include "extensions.hpp"
#include "filters.hpp"
#include "importer.hpp"
#include "urlutil.hpp"

#ifndef REEDBROWSER_VERSION
#define REEDBROWSER_VERSION "0.7.0"
#endif

namespace {

struct Browser;
struct Tab {
    int id{0};
    Browser *browser{};
    WebKitWebView *view{};
    WebKitNetworkSession *session{};
    WebKitUserContentManager *content_manager{};
    GtkWidget *tab_label{};
    GtkWidget *title_label{};
    GtkWidget *favicon{};      // site icon in the tab
    GtkWidget *audio_btn{};    // speaker: shown while the page plays audio; click to mute
    GTlsCertificate *tls_cert{};  // certificate of a page that failed TLS checks (for "accept the risk")
    std::string tls_host, tls_uri;
    bool private_mode{false};
    bool needs_load{false};     // restored or opened in the background: `uri` is loaded when the tab is first shown
    bool home_nav{false};       // load_home() was called: the next reed://newtab/ navigation is ours
    bool error_page{false};     // showing one of our error pages, not the site at `uri`
    bool error_pending{false};  // ... which was handed to WebKit but is not on screen yet
    bool committed{false};      // the current load reached the screen (a download or a cancelled load never does)
    std::string source_of;      // "view source" tab: the address whose source it shows
    std::string title{"New tab"};
    std::string uri;
    std::vector<WebKitUserContentFilter *> list_filters;  // ad-blocking lists currently attached to this tab
};

struct Browser {
    GtkApplication *app{};
    GtkWidget *window{};
    GtkWidget *toolbar{};
    GtkWidget *notebook{};
    GtkWidget *address{};
    GtkWidget *status{};
    GtkWidget *progress{};
    std::string theme{"system"};
    std::string accent{"#3584e4"};
    std::string density{"comfortable"};
    std::string tab_position{"left"};
    int ui_font_size{100};
    GtkWidget *find_revealer{};
    GtkWidget *find_entry{};
    GtkWidget *find_count{};
    WebKitNetworkSession *normal_session{};
    WebKitNetworkSession *private_session{};
    WebKitUserContentFilterStore *filter_store{};
    WebKitUserContentFilter *content_filter{};
    Store store;
    std::unique_ptr<ExtensionManager> ext;
    std::unique_ptr<FilterManager> filters;
    // Start-up: main-frame loads wait (briefly) for the blocking lists, as Epiphany does, so the first
    // pages are not shown unfiltered while the compiled lists are still being read from disk.
    bool lists_ready = false;
    guint lists_hold_timer = 0;
    std::vector<std::pair<int, std::string>> held_loads;  // tab id, uri
    int next_tab_id{1};
    std::vector<std::unique_ptr<Tab>> tabs;
    std::unordered_map<WebKitDownload *, std::string> downloads;
    std::string data_dir;
    std::string cache_dir;
    std::string download_dir;
    bool shutting_down{false};
    guint session_timer{0};            // pending schedule_save_session()
    std::string saved_session;         // what the last save wrote, to skip identical writes
    std::set<std::string> private_blocking_off;  // sites with blocking off in private tabs; never written to disk
    GtkWidget *manager_win{};   // bookmark manager window, if open
    GtkWidget *ext_box{};
    GtkWidget *bookmark_btn{}, *bookmark_bar{};
    std::vector<std::string> closed_uris;       // toolbar container for extension buttons
    std::string home_token;     // per-session secret so web pages cannot forge reed:// actions
    std::string search_engine{"duckduckgo"};
    bool restore_session{true};
    GtkWidget *perm_bar{}, *perm_label{}, *perm_remember{};  // site permission prompt
    WebKitPermissionRequest *perm_request{};
    std::string perm_origin, perm_kind;
    GtkWidget *suggest_pop{}, *suggest_list{};  // address bar suggestions
    bool suggest_lock{false};
    bool address_focused{false};
    bool address_dirty{false};  // the user typed in the address bar; don't overwrite it on page events
    std::string hover_link;
    bool web_fullscreen{false};
    GtkWidget *reload_btn{};            // turns into Stop while the active tab loads
    guint status_timer{0};              // hides the message in the corner again
    guint focus_idle{0};                // pending focus_content()
    bool want_address{false};           // ... which should go to the address bar
    GtkWidget *downloads_btn{};         // shown once something was downloaded in this session
    GtkWidget *downloads_win{}, *downloads_list{};
    guint downloads_timer{0};
    bool quit_confirmed{false};         // the user agreed to stop running downloads
    struct HistCtx *history{};          // open history window, if any
};

// Forward declarations for features defined after the settings UI.
static void bookmarks_changed(Browser *b);
static void show_bookmark_manager(Browser *b);
static void show_bookmark_editor(Browser *b, long long id);
static void show_import_wizard(Browser *b);
static void refresh_extension_buttons(Browser *b);
static void rebuild_bookmark_bar(Browser *b);
static void toggle_bookmark_bar(Browser *b);
static void show_downloads(Browser *b);
static void reopen_closed_tab(Browser *b);
static void show_history(Browser *b);
static void print_page(Browser *b);
static void show_settings(Browser *b);
static void refresh_home_tabs(Browser *b);
static void view_source(Browser *b);
static void toggle_fullscreen(Browser *b);
static void open_extension_options(Browser *b, const std::string &uuid);
static void show_extension_manager(Browser *b);
static void start_extension_install(Browser *b, WebKitWebView *origin, const std::string &source, int install_id);
static void attach_amo_support(Browser *b, WebKitWebView *view, WebKitUserContentManager *ucm);
static gboolean on_decide_policy(WebKitWebView *view, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type, gpointer data);

static std::string home_path(const char *leaf) {
    const char *home = g_get_home_dir();
    return std::string(home ? home : ".") + "/" + leaf;
}

// The new-tab page has its own address, and with it its own origin. It used to be loaded as about:blank,
// which *inherits the origin of the page that opened the tab*: a website could window.open() a tab and
// read the bookmarks and history shown in it.
static const char *const kHomeUri = "reed://newtab/";
static const char *const kErrorBase = "reed://error/";    // base address (origin) of our error pages
static const char *const kSourceBase = "reed://source/";  // ... and of "view source" pages
static const char *const kNoLoad = "reed://none/";        // create_tab(): leave the view empty, the caller fills it
static bool is_home_uri(const char *uri) { return g_strcmp0(uri, kHomeUri) == 0; }
static bool shows_home(const Tab *tab) { return !tab->needs_load && !tab->error_page && is_home_uri(webkit_web_view_get_uri(tab->view)); }
// Addresses as extensions see them: Firefox's name for the new-tab page instead of our internal one.
static std::string public_uri(const char *uri) { return !uri ? "" : g_str_has_prefix(uri, "reed://") ? "about:newtab" : uri; }

static void ask_user(Browser *b, const std::string &title, const std::string &body, std::function<void(bool)> done,
                     const char *yes_label = "Allow", const char *no_label = "Deny");
static WebKitWebView *create_tab(Browser *b, bool private_mode, const std::string &uri, bool background, WebKitWebView *related = nullptr);

// A short message in the bottom corner. It lies over the page, so nothing moves, and goes away by itself
// (`keep`: until the next message, used for the address of the link under the pointer). "" hides it.
static void set_status(Browser *b, const std::string &s, bool keep = false) {
    if (!b->status) return;
    if (b->status_timer) { g_source_remove(b->status_timer); b->status_timer = 0; }
    gtk_label_set_text(GTK_LABEL(b->status), s.c_str());
    gtk_widget_set_visible(b->status, !s.empty() && !b->web_fullscreen);
    if (s.empty() || keep) return;
    b->status_timer = g_timeout_add(5000, +[](gpointer d) -> gboolean {
        auto *br = static_cast<Browser *>(d);
        br->status_timer = 0;
        if (br->status) gtk_widget_set_visible(br->status, FALSE);
        return G_SOURCE_REMOVE;
    }, b);
}

static void perm_finish(Browser *b, bool allow, bool remember);
static void sync_permission_bar(Browser *b);

static void close_on_escape(GtkWidget *win) {
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey *, guint keyval, guint, GdkModifierType, gpointer w) -> gboolean {
        if (keyval != GDK_KEY_Escape) return FALSE;
        gtk_window_close(GTK_WINDOW(w));
        return TRUE;
    }), win);
    gtk_widget_add_controller(win, keys);
}

// ---- ad / tracker blocking lists (FilterManager) -------------------------------------------------
using urlutil::host_of;
using urlutil::origin_of;
using urlutil::starts_with;
using urlutil::uri_escape;
static std::string g_engine = "duckduckgo";  // current search engine (mirrors Browser::search_engine)
static std::string normalize_input(const std::string &input) { return urlutil::normalize_input(input, g_engine); }
static void detach_lists(Tab *tab) {
    for (auto *f : tab->list_filters) webkit_user_content_manager_remove_filter(tab->content_manager, f);
    tab->list_filters.clear();
}
// Attach the lists unless the user turned blocking off for `host`.
static bool blocking_off(Browser *b, const Tab *tab, const std::string &host) {
    return b->filters->blocking_off(host) || (tab->private_mode && b->private_blocking_off.count(host));
}
static void apply_lists(Browser *b, Tab *tab, const std::string &host) {
    detach_lists(tab);
    if (!b->filters || blocking_off(b, tab, host)) return;
    for (auto *f : b->filters->filters()) { webkit_user_content_manager_add_filter(tab->content_manager, f); tab->list_filters.push_back(f); }
}
static void toggle_site_blocking(Browser *b);

static std::string html_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '\"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
        }
    }
    return out;
}

static Tab *active_tab(Browser *b) {
    if (!b || !b->notebook) return nullptr;
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(b->notebook),
                                                gtk_notebook_get_current_page(GTK_NOTEBOOK(b->notebook)));
    if (!page) return nullptr;
    for (auto &tab : b->tabs) if (GTK_WIDGET(tab->view) == page) return tab.get();
    return nullptr;
}

static std::string link_inner(const std::string &title, const std::string &uri) {
    std::string t = title.empty() ? uri : title;
    std::string host = uri;
    size_t p = host.find("://"); if (p != std::string::npos) host = host.substr(p + 3);
    if (host.rfind("www.", 0) == 0) host = host.substr(4);
    host = host.substr(0, host.find('/'));
    unsigned h = 0; for (unsigned char c : host) h = h * 31 + c;
    std::string letter = "?";
    for (unsigned char c : host.empty() ? t : host) if (std::isalnum(c)) { letter = std::string(1, (char)std::toupper(c)); break; }
    return "<i style=\"--h:" + std::to_string(h % 360) + "\">" + letter + "</i><span>" + html_escape(t) + "</span>";
}

static std::string homepage_html(Browser *b, bool private_mode) {
    std::string html = R"HTML(<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; form-action reed:"><title>New Tab</title><style>
:root{color-scheme:light dark;--accent:#6ea8fe}*{box-sizing:border-box}body{margin:0;min-height:100vh;background:radial-gradient(1100px 520px at 50% -8%,#e9eefb 0%,#f5f6f8 60%);color:#20242b;font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}.wrap{max-width:820px;margin:0 auto;padding:11vh 28px 60px}.logo{display:flex;align-items:center;gap:14px;margin-bottom:6px}.mark{width:46px;height:46px;border-radius:14px;background:linear-gradient(135deg,var(--reed-accent),#7c5cff);display:grid;place-items:center;color:#fff;font-weight:700;font-size:25px;box-shadow:0 8px 24px color-mix(in srgb,var(--reed-accent) 35%,transparent)}.brand{font-size:36px;font-weight:700;letter-spacing:-1.2px;margin:0}.sub{color:#747b86;margin:0 0 30px 60px;margin-top:-2px}.search{display:flex;background:#fff;border:1px solid #dce0e6;border-radius:999px;padding:15px 22px;box-shadow:0 6px 26px #1720331a;transition:border-color .15s,box-shadow .15s}.search input{border:0;outline:0;background:transparent;color:inherit;width:100%;font:inherit;font-size:16px}.section{margin-top:38px}.heading{font-size:11.5px;font-weight:700;letter-spacing:.12em;color:#747b86;margin-bottom:14px;display:flex;align-items:center}.links{display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:10px}.link{display:flex;align-items:center;gap:11px;padding:11px 14px;border:1px solid #e0e3e8;border-radius:14px;background:#fff;color:inherit;text-decoration:none;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;transition:transform .12s,border-color .12s,background .12s}.link:hover{border-color:#8b9bb6;background:#fafbfc;transform:translateY(-1px)}.link i{flex:none;width:28px;height:28px;border-radius:9px;display:grid;place-items:center;font-style:normal;font-weight:700;font-size:13px;color:#fff;background:hsl(var(--h,220) 55% 48%)}.link span{overflow:hidden;text-overflow:ellipsis}.muted{color:#858c96;font-size:13px}@media(prefers-color-scheme:dark){body{background:radial-gradient(1100px 520px at 50% -8%,#1d2230 0%,#14161b 62%);color:#e7e9ed}.search,.link{background:#1c1f26;border-color:#2d323d}.link:hover{background:#242832;border-color:#4a5262}.sub,.heading,.muted{color:#8f98a6}}</style></head><body><main class="wrap"><div class="logo"><div class="mark">R</div><h1 class="brand">ReedBrowser</h1></div><div class="sub">A quieter place to browse.</div><form class="search" action="reed://search" method="get"><input type="hidden" name="t" value="@TOKEN@"><input name="q" autofocus autocomplete="off" placeholder="Search the web or enter an address" aria-label="Search"></form>)HTML";
    {
        const auto &eng = urlutil::engine(b->search_engine);
        auto put = [&](const char *key, const std::string &val) { auto p = html.find(key); if (p != std::string::npos) html.replace(p, strlen(key), html_escape(val)); };
        put("@TOKEN@", b->home_token);
        put("Search the web or enter an address", std::string("Search with ") + eng.name + " or enter an address");
    }
    html += "<style>:root{--reed-accent:" + b->accent + ";} .search:focus-within{border-color:var(--reed-accent);box-shadow:0 0 0 3px color-mix(in srgb,var(--reed-accent) 22%,transparent)}.link:hover{border-color:var(--reed-accent)!important}</style>";
    if (b->theme == "dark") html += "<style>:root{color-scheme:dark}body{background:radial-gradient(1100px 520px at 50% -8%,#1d2230 0%,#14161b 62%)!important;color:#e7e9ed!important}.search,.link{background:#1c1f26!important;border-color:#2d323d!important;color:#e7e9ed!important}.link:hover{background:#242832!important}.sub,.heading,.muted{color:#9ba3b0!important}</style>";
    else if (b->theme == "light") html += "<style>:root{color-scheme:light}body{color:#20242b!important}.search,.link{background:white!important;color:#20242b!important}</style>";
    {
        const std::string t = "?t=" + b->home_token;
        html += "<style>.tile{display:flex;align-items:center;gap:2px;min-width:0}.tile .link{flex:1;min-width:0}"
                ".tile .act{font-size:12px;text-decoration:none;color:inherit;opacity:.35;padding:4px 5px;border-radius:6px}"
                ".tile:hover .act{opacity:.9}.tile .act:hover{background:rgba(127,127,127,.25)}.tile .rm:hover{color:#e5484d}"
                ".folder{margin:14px 0 8px;font-size:12px;opacity:.7}.hl{font-size:12px;margin-left:12px;text-decoration:none;color:var(--reed-accent)}</style>";
        html += "<section class=\"section\"><div class=\"heading\">BOOKMARKS<a class=\"hl\" href=\"reed://manage" + t + "\">Manage</a>"
                "<a class=\"hl\" href=\"reed://import" + t + "\">Import</a></div>";
        auto bookmarks = b->store.bookmarks_full();
        if (bookmarks.empty()) html += "<div class=\"links\"><span class=\"muted\">Your saved sites will appear here. Press Ctrl+D on a page to save it, or use Import.</span></div>";
        std::string current = "\x01";
        bool open = false;
        for (const auto &row : bookmarks) {
            if (row.folder != current) {
                if (open) html += "</div>";
                current = row.folder;
                if (!current.empty()) html += "<div class=\"folder\">&#128193; " + html_escape(current) + "</div>";
                html += "<div class=\"links\">"; open = true;
            }
            std::string id = std::to_string(row.id);
            html += "<span class=\"tile\"><a class=\"link\" href=\"" + html_escape(row.uri) + "\">" + link_inner(row.title, row.uri) + "</a>"
                    "<a class=\"act\" title=\"Edit bookmark\" href=\"reed://edit/" + id + t + "\">&#9998;</a>"
                    "<a class=\"act rm\" title=\"Remove bookmark\" href=\"reed://remove/" + id + t + "\">&#10005;</a></span>";
        }
        if (open) html += "</div>";
        html += "</section>";
    }
    if (!private_mode) {
        html += "<section class=\"section\"><div class=\"heading\">RECENT</div><div class=\"links\">";
        auto recent = b->store.recent_unique(8);
        if (recent.empty()) html += "<span class=\"muted\">No browsing history yet.</span>";
        for (const auto &row : recent)
            html += "<a class=\"link\" href=\"" + html_escape(row.uri) + "\">" + link_inner(row.title, row.uri) + "</a>";
        html += "</div></section>";
    }
    html += "</main></body></html>";
    return html;
}


// ---- extension entries in the page context menu -------------------------------
struct MenuClickData {
    Browser *browser; int tab_id; WebKitWebView *view;
    ExtensionManager::MenuClick click; std::string uuid;
};
static void menu_selection_done(GObject *src, GAsyncResult *res, gpointer ud) {
    std::unique_ptr<MenuClickData> d(static_cast<MenuClickData *>(ud));
    if (JSCValue *v = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(src), res, nullptr)) {
        if (jsc_value_is_string(v)) { char *t = jsc_value_to_string(v); d->click.selection = t ? t : ""; g_free(t); }
        g_object_unref(v);
    }
    if (d->browser->ext) d->browser->ext->context_menu_clicked(d->uuid, d->click, d->tab_id);
}
static void on_ext_menu_activate(GSimpleAction *, GVariant *, gpointer ud) {
    auto *src = static_cast<MenuClickData *>(ud);
    auto *d = new MenuClickData(*src);
    webkit_web_view_evaluate_javascript(d->view, "String(window.getSelection())", -1, nullptr, nullptr, nullptr, menu_selection_done, d);
}
static gboolean on_tab_context_menu(WebKitWebView *view, WebKitContextMenu *menu, WebKitHitTestResult *hit, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    if (!b->ext || b->ext->extension_count() == 0) return FALSE;
    std::vector<std::string> ctx;
    bool other = false;
    if (webkit_hit_test_result_context_is_link(hit)) { ctx.push_back("link"); other = true; }
    if (webkit_hit_test_result_context_is_image(hit)) { ctx.push_back("image"); other = true; }
    if (webkit_hit_test_result_context_is_media(hit)) { ctx.push_back("video"); ctx.push_back("audio"); other = true; }
    if (webkit_hit_test_result_context_is_selection(hit)) { ctx.push_back("selection"); other = true; }
    if (webkit_hit_test_result_context_is_editable(hit)) { ctx.push_back("editable"); other = true; }
    if (!other) ctx.push_back("page");
    auto items = b->ext->context_menu_items(ctx);
    if (items.empty()) return FALSE;

    const char *uri = webkit_web_view_get_uri(view);
    ExtensionManager::MenuClick base;
    base.page_url = uri ? uri : "";
    base.editable = webkit_hit_test_result_context_is_editable(hit);
    if (webkit_hit_test_result_context_is_link(hit)) { const char *l = webkit_hit_test_result_get_link_uri(hit); base.link_url = l ? l : ""; }
    if (webkit_hit_test_result_context_is_image(hit) || webkit_hit_test_result_context_is_media(hit)) {
        const char *m = webkit_hit_test_result_get_media_uri(hit);
        if (!m && webkit_hit_test_result_context_is_image(hit)) m = webkit_hit_test_result_get_image_uri(hit);
        base.src_url = m ? m : "";
        base.media_type = webkit_hit_test_result_context_is_image(hit) ? "image" : "video";
    }
    webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());
    int counter = 0;
    auto make_item = [&](const ExtensionManager::MenuItem &it, WebKitContextMenu *into, const std::string &prefix) -> WebKitContextMenuItem * {
        if (it.type == "separator") return webkit_context_menu_item_new_separator();
        std::string label = it.title.empty() ? it.id : it.title;
        std::string sel = base.selection;
        size_t pos = label.find("%s");
        if (pos != std::string::npos) label.replace(pos, 2, "…");
        auto *d = new MenuClickData{b, tab->id, view, base, it.uuid};
        d->click.menu_id = it.id;
        std::string name = "extmenu" + std::to_string(counter++);
        GSimpleAction *action = g_simple_action_new(name.c_str(), nullptr);
        g_signal_connect_data(action, "activate", G_CALLBACK(on_ext_menu_activate), d, +[](gpointer p, GClosure *) { delete static_cast<MenuClickData *>(p); }, GConnectFlags(0));
        g_simple_action_set_enabled(action, it.enabled);
        WebKitContextMenuItem *item = webkit_context_menu_item_new_from_gaction(G_ACTION(action), label.c_str(), nullptr);
        g_object_set_data_full(G_OBJECT(into), ("reed-act-" + prefix + name).c_str(), action, g_object_unref);
        return item;
    };
    // Group each extension's entries: top-level items first, children under their parent as a submenu.
    std::vector<std::string> order;
    for (auto &it : items) if (std::find(order.begin(), order.end(), it.uuid) == order.end()) order.push_back(it.uuid);
    for (auto &uuid : order) {
        std::vector<ExtensionManager::MenuItem> mine;
        for (auto &it : items) if (it.uuid == uuid) mine.push_back(it);
        std::vector<ExtensionManager::MenuItem> top;
        for (auto &it : mine) { bool has_parent = false; for (auto &o : mine) if (o.id == it.parent) has_parent = true; if (!has_parent) top.push_back(it); }
        std::function<WebKitContextMenuItem *(const ExtensionManager::MenuItem &, WebKitContextMenu *)> build;
        build = [&](const ExtensionManager::MenuItem &it, WebKitContextMenu *into) -> WebKitContextMenuItem * {
            std::vector<ExtensionManager::MenuItem> kids;
            for (auto &k : mine) if (k.parent == it.id) kids.push_back(k);
            if (kids.empty()) return make_item(it, into, uuid);
            WebKitContextMenu *sub = webkit_context_menu_new();
            for (auto &k : kids) webkit_context_menu_append(sub, build(k, sub));
            return webkit_context_menu_item_new_with_submenu((it.title.empty() ? it.id : it.title).c_str(), sub);
        };
        if (top.size() == 1) {
            webkit_context_menu_append(menu, build(top[0], menu));
        } else {
            WebKitContextMenu *sub = webkit_context_menu_new();
            for (auto &it : top) webkit_context_menu_append(sub, build(it, sub));
            webkit_context_menu_append(menu, webkit_context_menu_item_new_with_submenu(mine[0].ext_name.c_str(), sub));
        }
    }
    return FALSE;
}

static void load_home(Tab *tab) {
    tab->needs_load = false;
    tab->home_nav = true;  // on_decide_policy only lets this navigation through when we asked for it
    webkit_web_view_load_uri(tab->view, kHomeUri);
}
// Serves reed://newtab/. Other reed:// addresses are actions, which on_decide_policy handles before any load.
static void on_reed_scheme(WebKitURISchemeRequest *req, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    WebKitWebView *view = webkit_uri_scheme_request_get_web_view(req);
    for (auto &t : b->tabs) {
        if (t->view != view || !is_home_uri(webkit_uri_scheme_request_get_uri(req))) continue;
        std::string html = homepage_html(b, t->private_mode);
        GBytes *bytes = g_bytes_new(html.data(), html.size());
        GInputStream *in = g_memory_input_stream_new_from_bytes(bytes);
        webkit_uri_scheme_request_finish(req, in, static_cast<gint64>(html.size()), "text/html");
        g_object_unref(in);
        g_bytes_unref(bytes);
        return;
    }
    GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No such page");
    webkit_uri_scheme_request_finish_error(req, e);
    g_error_free(e);
}
// A page of our own (errors, warnings). Its origin is reed://error, so no website can read or script it.
static std::string message_page(Browser *b, const std::string &title, const std::string &body_html) {
    std::string scheme = b->theme == "dark" ? "dark" : b->theme == "light" ? "light" : "light dark";
    return "<!doctype html><meta charset=utf-8><meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline'\"><title>" +
        html_escape(title) + "</title><style>:root{color-scheme:" + scheme + "}"
        "body{font:15px/1.55 system-ui,sans-serif;max-width:600px;margin:14vh auto;padding:0 24px;color:light-dark(#20242b,#e7e9ed);background:light-dark(#f5f6f8,#14161b)}"
        "h1{font-size:25px;line-height:1.25;margin:0 0 12px}code{overflow-wrap:anywhere;background:light-dark(#e6e9ee,#242832);padding:2px 6px;border-radius:6px}"
        ".muted{color:light-dark(#5d6570,#9ba3b0)}a.btn{display:inline-block;margin:20px 12px 0 0;padding:9px 16px;border-radius:10px;text-decoration:none;color:inherit;border:1px solid light-dark(#ccd1d9,#3a404c)}"
        "a.main{background:" + b->accent + ";border-color:transparent;color:#fff}</style><h1>" + html_escape(title) + "</h1>" + body_html;
}
static std::string page_button(Browser *b, const char *action, const char *label, bool main) {
    return std::string("<a class='btn") + (main ? " main" : "") + "' href='reed://" + action + "?t=" + b->home_token + "'>" + label + "</a>";
}
static void show_message_page(Tab *tab, const std::string &html, const std::string &for_uri) {
    tab->error_pending = true;
    webkit_web_view_load_alternate_html(tab->view, html.c_str(), for_uri.c_str(), kErrorBase);
}

static void update_tab_label(Tab *tab) {
    if (!tab || !tab->title_label) return;
    const std::string title = tab->title.empty() ? "New tab" : tab->title;
    gtk_label_set_text(GTK_LABEL(tab->title_label), ((tab->private_mode ? "◉ " : "") + title).c_str());  // the label shortens itself
    const bool show_uri = !tab->uri.empty() && !is_home_uri(tab->uri.c_str()) && tab->uri != title && tab->source_of.empty();
    gtk_widget_set_tooltip_text(tab->tab_label, ((tab->private_mode ? "Private: " : "") + title + (show_uri ? "\n" + tab->uri.substr(0, 300) : "")).c_str());
}

static void update_chrome(Browser *b, Tab *tab) {
    if (!tab) return;
    const char *uri = webkit_web_view_get_uri(tab->view);
    std::string shown = !tab->source_of.empty() ? "view-source:" + tab->source_of : tab->needs_load ? tab->uri : uri ? uri : "";
    if (shown == "about:blank" || is_home_uri(shown.c_str())) shown.clear();
    if (!b->address_dirty && shown != gtk_editable_get_text(GTK_EDITABLE(b->address))) {
        b->suggest_lock = true;
        gtk_editable_set_text(GTK_EDITABLE(b->address), shown.c_str());
        b->suggest_lock = false;
        // Setting the text drops the selection. After Ctrl+L the user is about to replace the address; without
        // this, what they type would be added to the end of the new one.
        if (b->address_focused) gtk_editable_select_region(GTK_EDITABLE(b->address), 0, -1);
    }
    {   // padlock: verified HTTPS, warning for HTTPS with errors (user accepted) or plain HTTP
        const char *icon = nullptr, *tip = nullptr;
        GTlsCertificate *cert = nullptr; GTlsCertificateFlags errs = GTlsCertificateFlags(0);
        if (uri && starts_with(uri, "https://")) {
            if (webkit_web_view_get_tls_info(tab->view, &cert, &errs) && errs == 0) { icon = "channel-secure-symbolic"; tip = "Connection is secure (verified HTTPS)"; }
            else { icon = "channel-insecure-symbolic"; tip = "Certificate problems were accepted for this site"; }
        } else if (uri && starts_with(uri, "http://")) { icon = "channel-insecure-symbolic"; tip = "Connection is not secure (HTTP)"; }
        gtk_entry_set_icon_from_icon_name(GTK_ENTRY(b->address), GTK_ENTRY_ICON_PRIMARY, icon);
        if (tip) gtk_entry_set_icon_tooltip_text(GTK_ENTRY(b->address), GTK_ENTRY_ICON_PRIMARY, tip);
    }
    const char *title = webkit_web_view_get_title(tab->view);
    std::string window_title = title && *title ? title : "ReedBrowser";
    if (tab->private_mode) window_title += " — Private";
    if (tab->private_mode) gtk_widget_add_css_class(b->toolbar, "private-ui"); else gtk_widget_remove_css_class(b->toolbar, "private-ui");
    gtk_window_set_title(GTK_WINDOW(b->window), window_title.c_str());
    if (b->bookmark_btn) {
        bool marked = !tab->private_mode && uri && g_str_has_prefix(uri, "http") && b->store.is_bookmarked(uri);
        if (marked) gtk_widget_add_css_class(b->bookmark_btn, "bookmarked"); else gtk_widget_remove_css_class(b->bookmark_btn, "bookmarked");
    }
    gtk_widget_set_sensitive(GTK_WIDGET(g_object_get_data(G_OBJECT(b->toolbar), "back")),
                             webkit_web_view_can_go_back(tab->view));
    gtk_widget_set_sensitive(GTK_WIDGET(g_object_get_data(G_OBJECT(b->toolbar), "forward")),
                             webkit_web_view_can_go_forward(tab->view));
}

static void save_session(Browser *b) {
    if (!b || !b->notebook || b->shutting_down) return;
    if (b->session_timer) { g_source_remove(b->session_timer); b->session_timer = 0; }
    std::vector<SessionTab> session;
    int active = 0;
    int current = gtk_notebook_get_current_page(GTK_NOTEBOOK(b->notebook));
    for (int i = 0; i < gtk_notebook_get_n_pages(GTK_NOTEBOOK(b->notebook)); ++i) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(b->notebook), i);
        for (auto &tab : b->tabs) {
            if (GTK_WIDGET(tab->view) == page && !tab->private_mode) {
                const char *uri = webkit_web_view_get_uri(tab->view);
                std::string value = !tab->needs_load && uri && *uri ? uri : tab->uri;
                if (!tab->source_of.empty()) break;  // nothing to load again
                if (starts_with(value, "about:") || starts_with(value, "reed:")) value.clear();
                session.push_back({value, value.empty() ? "" : tab->title});
                if (i == current) active = static_cast<int>(session.size()) - 1;
                break;
            }
        }
    }
    std::string key = std::to_string(active);
    for (auto &t : session) key += "\n" + t.uri + "\t" + t.title;
    if (key != b->saved_session && b->store.save_session(session, active)) b->saved_session = key;
}
// Save soon. Called whenever tabs change, so a crash, a power cut or logging out (X11 just drops the
// connection) costs at most the last second instead of everything since a tab was last closed.
static void schedule_save_session(Browser *b) {
    if (b->session_timer || b->shutting_down) return;
    b->session_timer = g_timeout_add(1000, +[](gpointer p) -> gboolean {
        auto *br = static_cast<Browser *>(p);
        br->session_timer = 0;
        save_session(br);
        return G_SOURCE_REMOVE;
    }, b);
}

static std::string safe_filename(const char *name) {
    char *valid = g_utf8_make_valid(name && *name ? name : "download", -1);
    std::string out = valid;
    g_free(valid);
    for (char &c : out) if (c == '/' || c == '\\' || static_cast<unsigned char>(c) < 0x20) c = '_';
    if (out == "." || out == "..") out = "download";
    if (out.size() > 200) {  // file systems allow 255 bytes; keep the extension and never cut inside a character
        const size_t dot = out.find_last_of('.');
        const std::string ext = dot != std::string::npos && out.size() - dot <= 16 ? out.substr(dot) : "";
        size_t cut = 200 - ext.size();
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out = out.substr(0, cut) + ext;
    }
    return out;
}
static void downloads_changed(Browser *b);

static gboolean on_download_destination(WebKitDownload *download, const char *suggested, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    const char *ext_name = static_cast<const char *>(g_object_get_data(G_OBJECT(download), "reed-suggested-name"));
    std::string filename = safe_filename(ext_name && *ext_name ? ext_name : suggested);
    std::string path = b->download_dir + "/" + filename;
    auto taken = [b](const std::string &p) {  // on disk, or promised to a download that has not written anything yet
        return g_file_test(p.c_str(), G_FILE_TEST_EXISTS) || std::any_of(b->downloads.begin(), b->downloads.end(), [&](const auto &d) { return d.second == p; });
    };
    for (int n = 1; taken(path); ++n) {
        size_t dot = filename.find_last_of('.');
        std::string stem = dot == std::string::npos ? filename : filename.substr(0, dot);
        std::string ext = dot == std::string::npos ? "" : filename.substr(dot);
        path = b->download_dir + "/" + stem + " (" + std::to_string(n) + ")" + ext;
    }
    webkit_download_set_destination(download, path.c_str());
    b->downloads[download] = path;
    set_status(b, "Downloading " + filename);
    downloads_changed(b);
    return TRUE;
}

static void on_download_finished(WebKitDownload *download, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    auto it = b->downloads.find(download);
    if (it != b->downloads.end()) {
        set_status(b, "Download complete: " + it->second);
        gchar *base = g_path_get_basename(it->second.c_str());
        if (!GPOINTER_TO_INT(g_object_get_data(G_OBJECT(download), "reedbrowser-private")))
            b->store.add_download(base ? base : "download", it->second, "complete");
        g_free(base);
        b->downloads.erase(it);
        downloads_changed(b);
    }
}

static void on_download_failed(WebKitDownload *download, GError *error, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    std::string message = error ? error->message : "unknown error";
    const bool cancelled = g_error_matches(error, WEBKIT_DOWNLOAD_ERROR, WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER);
    set_status(b, cancelled ? "Download cancelled." : "Download failed: " + message);
    auto it = b->downloads.find(download);
    if (it != b->downloads.end()) {
        gchar *base = g_path_get_basename(it->second.c_str());
        if (!GPOINTER_TO_INT(g_object_get_data(G_OBJECT(download), "reedbrowser-private")))
            b->store.add_download(base ? base : "download", it->second, cancelled ? "cancelled" : "failed");
        g_free(base);
        b->downloads.erase(it);
        downloads_changed(b);
    }
}

static void connect_download_session(Browser *b, WebKitNetworkSession *session, bool private_mode) {
    g_signal_connect(session, "download-started", G_CALLBACK(+[](WebKitNetworkSession *session, WebKitDownload *download, gpointer data) {
        Browser *browser = static_cast<Browser *>(data);
        g_object_set_data(G_OBJECT(download), "reedbrowser-private", g_object_get_data(G_OBJECT(session), "reedbrowser-private-session"));
        g_signal_connect(download, "decide-destination", G_CALLBACK(on_download_destination), browser);
        g_signal_connect(download, "finished", G_CALLBACK(on_download_finished), browser);
        g_signal_connect(download, "failed", G_CALLBACK(on_download_failed), browser);
    }), b);
    g_object_set_data(G_OBJECT(session), "reedbrowser-private-session", GINT_TO_POINTER(private_mode));
}

static const char *default_filter_rules = R"JSON([
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?doubleclick\\.net/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?googlesyndication\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?google-analytics\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?googletagmanager\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?googletagservices\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?adservice\\.google\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?facebook\\.net/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://connect\\.facebook\\.net/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?scorecardresearch\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?hotjar\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?segment\\.io/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?mixpanel\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?amplitude\\.com/","url-filter-is-case-sensitive":false},"action":{"type":"block"}},
 {"trigger":{"url-filter":"^https?://([^/]+\\.)?clarity\\.ms/","url-filter-is-case-sensitive":false},"action":{"type":"block"}}
])JSON";

static void on_filter_compiled(GObject *source, GAsyncResult *result, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    GError *error = nullptr;
    b->content_filter = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(source), result, &error);
    if (!b->content_filter) {
        g_warning("ReedBrowser content filter could not be compiled: %s", error ? error->message : "unknown error");
        if (error) g_error_free(error);
        return;
    }
    for (auto &tab : b->tabs)
        webkit_user_content_manager_add_filter(tab->content_manager, b->content_filter);
}

static void start_content_filter(Browser *b) {
    std::string filter_dir = b->data_dir + "/content-filters";
    g_mkdir_with_parents(filter_dir.c_str(), 0700);
    // WebKit writes a compiled list to "ContentRuleList-XXXXXX" and renames it when complete. Quitting in the middle
    // leaves that file (tens of MB) behind for good. This runs before anything is compiled, so all of them are leftovers.
    std::error_code ec;
    for (auto &f : std::filesystem::directory_iterator(filter_dir, ec)) {
        const std::string name = f.path().filename().string();
        std::error_code ignored;
        if (name.size() == 22 && starts_with(name, "ContentRuleList-")) std::filesystem::remove(f.path(), ignored);
    }
    b->filter_store = webkit_user_content_filter_store_new(filter_dir.c_str());
    GBytes *source = g_bytes_new_static(default_filter_rules, strlen(default_filter_rules));
    webkit_user_content_filter_store_save(b->filter_store, "reedbrowser-default", source, nullptr,
                                          on_filter_compiled, b);
    g_bytes_unref(source);
}

static void release_held_loads(Browser *b) {
    b->lists_ready = true;
    if (b->lists_hold_timer) { g_source_remove(b->lists_hold_timer); b->lists_hold_timer = 0; }
    auto held = std::move(b->held_loads);
    b->held_loads.clear();
    for (auto &h : held)
        for (auto &t : b->tabs)
            if (t->id == h.first) { webkit_web_view_load_uri(t->view, h.second.c_str()); break; }
}

static void start_filter_lists(Browser *b) {
    Browser *bp = b;
    b->filters = std::make_unique<FilterManager>(b->data_dir,
        [bp](const std::string &k) { return bp->store.meta(k); },
        [bp](const std::string &k, const std::string &v) { bp->store.set_meta(k, v); });
    b->filters->on_status = [bp](const std::string &m) { set_status(bp, m); };
    b->filters->on_changed = [bp]() {
        for (auto &tab : bp->tabs) {
            const char *u = webkit_web_view_get_uri(tab->view);
            apply_lists(bp, tab.get(), host_of(u ? u : ""));
        }
        if (!bp->lists_ready) release_held_loads(bp);
    };
    // never hold pages for long: no lists enabled, a slow disk or a failed compile
    b->lists_hold_timer = g_timeout_add(4000, +[](gpointer p) -> gboolean {
        auto *br = static_cast<Browser *>(p);
        br->lists_hold_timer = 0;
        release_held_loads(br);
        return G_SOURCE_REMOVE;
    }, b);
    b->filters->start();
}

// Progress line and Reload/Stop always describe the tab on screen, never one loading in the background.
static void update_load_ui(Browser *b) {
    Tab *tab = active_tab(b);
    if (!tab || !b->progress || !b->reload_btn) return;
    const bool loading = webkit_web_view_is_loading(tab->view);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(b->progress), std::clamp(webkit_web_view_get_estimated_load_progress(tab->view), 0.05, 1.0));
    gtk_widget_set_visible(b->progress, loading);
    gtk_button_set_icon_name(GTK_BUTTON(b->reload_btn), loading ? "process-stop-symbolic" : "view-refresh-symbolic");
    gtk_widget_set_tooltip_text(b->reload_btn, loading ? "Stop loading (Esc)" : "Reload (Ctrl+R)");
}
// Site icon, or a still "loading" icon: an animated spinner redraws all the time, which costs too much without a GPU.
static void update_tab_icon(Tab *tab) {
    GdkTexture *icon = webkit_web_view_get_favicon(tab->view);
    if (webkit_web_view_is_loading(tab->view)) gtk_image_set_from_icon_name(GTK_IMAGE(tab->favicon), "content-loading-symbolic");
    else if (icon && !tab->error_page) gtk_image_set_from_paintable(GTK_IMAGE(tab->favicon), GDK_PAINTABLE(icon));
    else gtk_image_set_from_icon_name(GTK_IMAGE(tab->favicon), tab->error_page ? "dialog-warning-symbolic" : tab->private_mode ? "security-high-symbolic" : "web-browser-symbolic");
}

static void on_title_changed(GObject *object, GParamSpec *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    const char *title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(object));
    tab->title = title && *title ? title : "New tab";
    update_tab_label(tab);
    if (!tab->private_mode && !tab->error_page && title && *title && starts_with(tab->uri, "http")) tab->browser->store.update_visit_title(tab->uri, title);
    schedule_save_session(tab->browser);
    if (active_tab(tab->browser) == tab) update_chrome(tab->browser, tab);
    if (tab->browser->ext && !tab->private_mode) tab->browser->ext->tab_updated(tab->id, "", "", tab->title);
}

static void on_uri_changed(GObject *object, GParamSpec *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    if (active_tab(tab->browser) == tab) update_chrome(tab->browser, tab);
    const char *uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(object));
    tab->uri = uri ? uri : "";
    schedule_save_session(tab->browser);
}

static void on_load_changed(WebKitWebView *view, WebKitLoadEvent event, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    if (event == WEBKIT_LOAD_STARTED) {
        tab->committed = false;
        if (b->ext && !tab->private_mode) b->ext->tab_updated(tab->id, "loading", "", "");
    } else if (event == WEBKIT_LOAD_COMMITTED) {
        tab->committed = true;
        tab->error_page = tab->error_pending;
        tab->error_pending = false;
        const char *uri = webkit_web_view_get_uri(view);
        tab->uri = uri ? uri : "";
        if (b->perm_request && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b->perm_bar), "tab-id")) == tab->id &&
            origin_of(tab->uri) != b->perm_origin) perm_finish(b, false, false);  // the site that asked is gone
        if (b->ext && !tab->private_mode && uri) b->ext->tab_committed(tab->id, public_uri(uri));
        if (uri && (starts_with(uri, "http://") || starts_with(uri, "https://"))) {
            double z = tab->private_mode ? 1.0 : b->store.zoom_for(host_of(uri));  // remembered per site
            if (std::abs(webkit_web_view_get_zoom_level(view) - z) > 0.001) webkit_web_view_set_zoom_level(view, z);
        }
        if (active_tab(b) == tab) update_chrome(b, tab);
    } else if (event == WEBKIT_LOAD_FINISHED) {
        const char *uri = webkit_web_view_get_uri(view);
        const char *title = webkit_web_view_get_title(view);
        if (tab->committed && !tab->private_mode && !tab->error_page && uri && (starts_with(uri, "http://") || starts_with(uri, "https://")))
            b->store.record_visit(title ? title : uri, uri);
        tab->uri = uri ? uri : "";
        update_tab_label(tab);
        if (b->ext && !tab->private_mode) b->ext->tab_updated(tab->id, "complete", public_uri(uri), "");
        if (active_tab(b) == tab) update_chrome(b, tab);
    }
}

static void on_progress(GObject *, GParamSpec *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    if (active_tab(tab->browser) == tab) update_load_ui(tab->browser);
}
static void on_is_loading(GObject *, GParamSpec *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    update_tab_icon(tab);
    if (active_tab(tab->browser) == tab) update_load_ui(tab->browser);
}

// ---- site permissions: an info bar asks; answers are remembered per origin (not in private tabs) ----
struct PermKind { std::string kind, wants; };
static PermKind classify_permission(WebKitPermissionRequest *r) {
    if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(r)) return {"geolocation", "know your location"};
    if (WEBKIT_IS_NOTIFICATION_PERMISSION_REQUEST(r)) return {"notifications", "show desktop notifications"};
    if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(r)) {
        auto *m = WEBKIT_USER_MEDIA_PERMISSION_REQUEST(r);
        if (webkit_user_media_permission_is_for_display_device(m)) return {"screen", "share your screen"};
        bool cam = webkit_user_media_permission_is_for_video_device(m), mic = webkit_user_media_permission_is_for_audio_device(m);
        if (cam && mic) return {"camera+microphone", "use your camera and microphone"};
        if (cam) return {"camera", "use your camera"};
        return {"microphone", "use your microphone"};
    }
    if (WEBKIT_IS_CLIPBOARD_PERMISSION_REQUEST(r)) return {"clipboard", "read your clipboard"};
    if (WEBKIT_IS_WEBSITE_DATA_ACCESS_PERMISSION_REQUEST(r)) {
        auto *w = WEBKIT_WEBSITE_DATA_ACCESS_PERMISSION_REQUEST(r);
        return {"storage-access", std::string("use its cookies and data while you are on ") + webkit_website_data_access_permission_request_get_current_domain(w)};
    }
    if (WEBKIT_IS_DEVICE_INFO_PERMISSION_REQUEST(r)) return {"device-info", ""};
    if (WEBKIT_IS_POINTER_LOCK_PERMISSION_REQUEST(r)) return {"pointer-lock", ""};
    if (WEBKIT_IS_MEDIA_KEY_SYSTEM_PERMISSION_REQUEST(r)) return {"media-keys", ""};
    return {"other", ""};
}
static void perm_finish(Browser *b, bool allow, bool remember) {
    if (!b->perm_request) return;
    if (allow) webkit_permission_request_allow(b->perm_request); else webkit_permission_request_deny(b->perm_request);
    g_object_unref(b->perm_request);
    b->perm_request = nullptr;
    if (remember && !b->perm_origin.empty()) {
        b->store.set_site_permission(b->perm_origin, b->perm_kind, allow ? 1 : 0);
        if (b->perm_kind == "camera+microphone") { b->store.set_site_permission(b->perm_origin, "camera", allow); b->store.set_site_permission(b->perm_origin, "microphone", allow); }
    }
    if (b->perm_bar) gtk_revealer_set_reveal_child(GTK_REVEALER(b->perm_bar), FALSE);
    set_status(b, std::string(allow ? "Allowed " : "Blocked ") + b->perm_kind + " for " + b->perm_origin);
}
static int stored_permission(Browser *b, const std::string &origin, const std::string &kind) {
    if (kind == "camera+microphone") {
        int c = b->store.site_permission(origin, "camera"), m = b->store.site_permission(origin, "microphone");
        if (c == 1 && m == 1) return 1;
        if (c == 0 || m == 0) return 0;
        return b->store.site_permission(origin, kind);
    }
    return b->store.site_permission(origin, kind);
}
static gboolean on_permission(WebKitWebView *view, WebKitPermissionRequest *request, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    const char *u = webkit_web_view_get_uri(view);
    std::string origin = origin_of(u ? u : "");
    PermKind k = classify_permission(request);
    // Granted without asking, like Firefox: pointer lock (games) and the DRM key system once a CDM is installed.
    if (k.kind == "pointer-lock" || k.kind == "media-keys") { webkit_permission_request_allow(request); return TRUE; }
    if (k.kind == "other" || origin.empty()) { webkit_permission_request_deny(request); return TRUE; }
    if (k.kind == "device-info") {  // enumerateDevices(): allowed once the site may use the camera or microphone
        bool ok = !tab->private_mode && (b->store.site_permission(origin, "camera") == 1 || b->store.site_permission(origin, "microphone") == 1);
        if (ok) webkit_permission_request_allow(request); else webkit_permission_request_deny(request);
        return TRUE;
    }
    if (!tab->private_mode) {
        int v = stored_permission(b, origin, k.kind);
        if (v == 1) { webkit_permission_request_allow(request); return TRUE; }
        if (v == 0) { webkit_permission_request_deny(request); return TRUE; }
    }
    if (!b->perm_bar) { webkit_permission_request_deny(request); return TRUE; }
    perm_finish(b, false, false);  // one question at a time: an older unanswered one is declined
    b->perm_request = WEBKIT_PERMISSION_REQUEST(g_object_ref(request));
    b->perm_origin = origin;
    b->perm_kind = k.kind;
    g_object_set_data(G_OBJECT(b->perm_bar), "tab-id", GINT_TO_POINTER(tab->id));
    std::string text = host_of(u) + " wants to " + k.wants + ".";
    gtk_label_set_text(GTK_LABEL(b->perm_label), text.c_str());
    gtk_widget_set_visible(b->perm_remember, !tab->private_mode);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(b->perm_remember), TRUE);
    sync_permission_bar(b);
    return TRUE;
}
// navigator.permissions.query(): report what we would do without asking.
static gboolean on_query_permission(WebKitWebView *view, WebKitPermissionStateQuery *q, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    const char *name = webkit_permission_state_query_get_name(q);
    std::string kind = name ? name : "";
    if (kind == "notifications" || kind == "geolocation" || kind == "camera" || kind == "microphone" || kind == "clipboard-read") {
        if (kind == "clipboard-read") kind = "clipboard";
        const char *u = webkit_web_view_get_uri(view);
        int v = tab->private_mode ? -1 : tab->browser->store.site_permission(origin_of(u ? u : ""), kind);
        webkit_permission_state_query_finish(q, v == 1 ? WEBKIT_PERMISSION_STATE_GRANTED : v == 0 ? WEBKIT_PERMISSION_STATE_DENIED : WEBKIT_PERMISSION_STATE_PROMPT);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_load_failed(WebKitWebView *, WebKitLoadEvent, const char *failing_uri, GError *error, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    // Not failures: stopped by the user, turned into a download, or handed to the media player.
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) ||
        g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE) ||
        g_error_matches(error, WEBKIT_MEDIA_ERROR, WEBKIT_MEDIA_ERROR_WILL_HANDLE_LOAD)) return TRUE;
    const std::string uri = failing_uri ? failing_uri : "", host = host_of(uri);
    std::string advice = "Check the address and your internet connection, then try again.";
    if (error && error->domain == G_RESOLVER_ERROR) advice = "No server with this name was found. Check the address for typing mistakes, and check that you are online.";
    else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED)) advice = "The server is there, but does not accept connections right now. It may be down for a moment.";
    else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) advice = "The server took too long to answer. It may be busy; try again in a moment.";
    show_message_page(tab, message_page(b, "This page could not be opened",
        "<p><code>" + html_escape(host.empty() ? uri.substr(0, 300) : host) + "</code></p><p>" + advice + "</p><p class=muted>" +
        html_escape(error ? error->message : "Unknown error") + "</p>" + page_button(b, "retry", "Try again", true) + page_button(b, "back", "Go back", false)), uri);
    tab->uri = uri;
    return TRUE;
}

static void on_process_terminated(WebKitWebView *, WebKitWebProcessTerminationReason reason, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    if (reason == WEBKIT_WEB_PROCESS_TERMINATED_BY_API) return;
    if (active_tab(b) != tab) {  // costs no memory until the user looks at it; then it loads again
        if (!tab->uri.empty() && !is_home_uri(tab->uri.c_str())) tab->needs_load = true;
        return;
    }
    const std::string uri = tab->uri;
    show_message_page(tab, message_page(b, "This page stopped working", std::string("<p>") +
        (reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT ? "It used more memory than one page may use, so it was closed to keep the computer responsive."
                                                            : "The process that shows this page crashed.") +
        " Your other tabs are not affected.</p>" + page_button(b, "retry", "Load it again", true) + page_button(b, "back", "Go back", false)), uri);
}

// window.open() / target=_blank: WebKit needs a view *related* to the opener (same web process,
// window.opener works) that is returned unloaded; WebKit then navigates it itself.
static WebKitWebView *on_create_view(WebKitWebView *view, WebKitNavigationAction *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    return create_tab(tab->browser, tab->private_mode, "", false, view);
}

// After a tab change the keyboard belongs to the page, or to the address bar on an empty tab. Done when idle:
// GtkNotebook moves the focus to the tab itself after "switch-page".
static void focus_content(Browser *b, bool address) {
    b->want_address = b->want_address || address;
    if (b->focus_idle) return;
    b->focus_idle = g_idle_add(+[](gpointer d) -> gboolean {
        auto *br = static_cast<Browser *>(d);
        br->focus_idle = 0;
        const bool want = br->want_address;
        br->want_address = false;
        Tab *t = active_tab(br);
        if (!t || !br->window || gtk_revealer_get_reveal_child(GTK_REVEALER(br->find_revealer))) return G_SOURCE_REMOVE;
        if (want || t->home_nav || shows_home(t)) { if (!br->address_focused) gtk_widget_grab_focus(br->address); }
        else gtk_widget_grab_focus(GTK_WIDGET(t->view));
        return G_SOURCE_REMOVE;
    }, b);
}
static void open_new_tab(Browser *b, bool private_mode) {
    create_tab(b, private_mode, "", false);
    focus_content(b, true);
    if (private_mode) set_status(b, "Private tab: history and site data are not saved.");
}
// The question belongs to one tab; showing it over another site would be misleading.
static void sync_permission_bar(Browser *b) {
    Tab *t = active_tab(b);
    if (b->perm_bar) gtk_revealer_set_reveal_child(GTK_REVEALER(b->perm_bar), b->perm_request && t && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b->perm_bar), "tab-id")) == t->id);
}

static void on_switch_page(GtkNotebook *, GtkWidget *, guint, gpointer data) {
    // Like Firefox, an extension popup closes when the user (or the extension, e.g. "Sign in" opening a tab) changes tab.
    if (Browser *bb = static_cast<Browser *>(data); bb->ext_box)
        for (GtkWidget *c = gtk_widget_get_first_child(bb->ext_box); c; c = gtk_widget_get_next_sibling(c)) {
            GtkWidget *btn = GTK_IS_OVERLAY(c) ? gtk_overlay_get_child(GTK_OVERLAY(c)) : c;  // buttons sit in a badge overlay
            if (btn && GTK_IS_MENU_BUTTON(btn)) gtk_menu_button_popdown(GTK_MENU_BUTTON(btn));
        }
    Browser *b = static_cast<Browser *>(data);
    b->address_dirty = false;
    Tab *tab = active_tab(b);
    if (tab) {
        if (tab->needs_load) {
            tab->needs_load = false;
            std::string pending = tab->uri;
            if (!pending.empty()) webkit_web_view_load_uri(tab->view, pending.c_str());
        }
        update_chrome(b, tab);
        update_load_ui(b);
        sync_permission_bar(b);
        focus_content(b, false);
        if (b->ext && !tab->private_mode) b->ext->tab_activated(tab->id);
    }
}

static void close_tab(Browser *b, Tab *tab) {
    if (!b || !tab) return;
    int page = gtk_notebook_page_num(GTK_NOTEBOOK(b->notebook), GTK_WIDGET(tab->view));
    if (page < 0) return;
    if (!tab->private_mode && !b->shutting_down) {
        const std::string &cu = tab->uri;  // also set for restored tabs that were never shown
        if (starts_with(cu, "http://") || starts_with(cu, "https://")) { b->closed_uris.push_back(cu); if (b->closed_uris.size() > 25) b->closed_uris.erase(b->closed_uris.begin()); }
    }
    if (b->perm_request && b->perm_bar && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b->perm_bar), "tab-id")) == tab->id) perm_finish(b, false, false);
    g_signal_handlers_disconnect_by_data(tab->view, tab);
    if (b->ext) { b->ext->detach_view(tab->view); if (!tab->private_mode) b->ext->tab_removed(tab->id); }
    gtk_notebook_remove_page(GTK_NOTEBOOK(b->notebook), page);
    auto it = std::find_if(b->tabs.begin(), b->tabs.end(), [tab](const auto &p) { return p.get() == tab; });
    if (it != b->tabs.end()) {
        if (tab->session) g_object_unref(tab->session);
        if (tab->tls_cert) g_object_unref(tab->tls_cert);
        b->tabs.erase(it);
    }
    bool any_private = false;
    for (const auto &other : b->tabs) any_private |= other->private_mode;
    if (!any_private && b->private_session) { g_object_unref(b->private_session); b->private_session = nullptr; b->private_blocking_off.clear(); }
    if (b->tabs.empty() && !b->shutting_down) create_tab(b, false, "", false);
    save_session(b);
    update_chrome(b, active_tab(b));
}

static void on_close_tab(GtkButton *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    close_tab(tab->browser, tab);
}

// ---- right-click menu of a tab
struct TabAction { Browser *b; int id; int what; };
enum { kTabReload, kTabMute, kTabClose, kTabCloseOthers, kTabReopen };
static gboolean run_tab_action(gpointer p) {
    std::unique_ptr<TabAction> a(static_cast<TabAction *>(p));
    Browser *b = a->b;
    auto find = [&]() -> Tab * { for (auto &t : b->tabs) if (t->id == a->id) return t.get(); return nullptr; };  // it may be gone by now
    if (a->what == kTabReopen) { reopen_closed_tab(b); return G_SOURCE_REMOVE; }
    Tab *tab = find();
    if (!tab) return G_SOURCE_REMOVE;
    if (a->what == kTabReload) { if (!tab->needs_load) { if (tab->error_page && !tab->uri.empty()) webkit_web_view_load_uri(tab->view, tab->uri.c_str()); else webkit_web_view_reload(tab->view); } }
    else if (a->what == kTabMute) webkit_web_view_set_is_muted(tab->view, !webkit_web_view_get_is_muted(tab->view));
    else if (a->what == kTabClose) close_tab(b, tab);
    else if (a->what == kTabCloseOthers) {
        std::vector<int> others;
        for (auto &t : b->tabs) if (t->id != a->id) others.push_back(t->id);
        gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), gtk_notebook_page_num(GTK_NOTEBOOK(b->notebook), GTK_WIDGET(tab->view)));
        for (int id : others) for (auto &t : b->tabs) if (t->id == id) { close_tab(b, t.get()); break; }
    }
    return G_SOURCE_REMOVE;
}
static void show_tab_menu(Tab *tab, double x, double y) {
    GtkWidget *pop = gtk_popover_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_popover_set_child(GTK_POPOVER(pop), box);
    gtk_widget_set_halign(pop, GTK_ALIGN_START);
    auto add = [&](const char *text, int what, bool enabled) {
        GtkWidget *item = gtk_button_new_with_label(text);
        gtk_widget_add_css_class(item, "flat");
        gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(item))), 0);
        gtk_widget_set_sensitive(item, enabled);
        g_object_set_data_full(G_OBJECT(item), "action", new TabAction{tab->browser, tab->id, what}, +[](gpointer p) { delete static_cast<TabAction *>(p); });
        g_signal_connect(item, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer) {
            auto *copy = new TabAction(*static_cast<TabAction *>(g_object_get_data(G_OBJECT(bt), "action")));
            gtk_popover_popdown(GTK_POPOVER(gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_POPOVER)));
            g_idle_add(run_tab_action, copy);  // after the menu is gone: the action may destroy the tab it hangs on
        }), nullptr);
        gtk_box_append(GTK_BOX(box), item);
    };
    add("Reload tab", kTabReload, !tab->needs_load);
    add(webkit_web_view_get_is_muted(tab->view) ? "Unmute tab" : "Mute tab", kTabMute, true);
    add("Close tab", kTabClose, true);
    add("Close other tabs", kTabCloseOthers, tab->browser->tabs.size() > 1);
    add("Reopen closed tab", kTabReopen, !tab->browser->closed_uris.empty());
    GtkWidget *notebook = tab->browser->notebook;  // not the tab: its buttons are dimmed, and the menu may close it
    graphene_point_t from = GRAPHENE_POINT_INIT(static_cast<float>(x), static_cast<float>(y)), to = from;
    if (!gtk_widget_compute_point(tab->tab_label, notebook, &from, &to)) { g_object_ref_sink(pop); g_object_unref(pop); return; }
    gtk_widget_set_parent(pop, notebook);
    g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover *p, gpointer) {
        g_idle_add_full(G_PRIORITY_HIGH_IDLE, +[](gpointer w) -> gboolean { if (gtk_widget_get_parent(GTK_WIDGET(w))) gtk_widget_unparent(GTK_WIDGET(w)); return G_SOURCE_REMOVE; }, g_object_ref(p), g_object_unref);
    }), nullptr);
    GdkRectangle at{static_cast<int>(to.x), static_cast<int>(to.y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &at);
    gtk_popover_popup(GTK_POPOVER(pop));
}

static GtkWidget *make_tab_label(Tab *tab) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    tab->favicon = gtk_image_new_from_icon_name(tab->private_mode ? "security-high-symbolic" : "web-browser-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(tab->favicon), 16);
    gtk_box_append(GTK_BOX(box), tab->favicon);
    tab->title_label = gtk_label_new(tab->private_mode ? "◉ New tab" : "New tab");
    gtk_label_set_ellipsize(GTK_LABEL(tab->title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(tab->title_label), 0);
    gtk_widget_set_hexpand(tab->title_label, TRUE);
    gtk_widget_set_size_request(tab->title_label, 96, -1);
    tab->audio_btn = gtk_button_new_from_icon_name("audio-volume-high-symbolic");
    gtk_widget_add_css_class(tab->audio_btn, "flat"); gtk_widget_add_css_class(tab->audio_btn, "circular");
    gtk_widget_set_focusable(tab->audio_btn, FALSE); gtk_widget_set_visible(tab->audio_btn, FALSE);
    gtk_widget_set_tooltip_text(tab->audio_btn, "Mute tab");
    g_signal_connect(tab->audio_btn, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
        Tab *t = static_cast<Tab *>(d);
        webkit_web_view_set_is_muted(t->view, !webkit_web_view_get_is_muted(t->view));
    }), tab);
    gtk_widget_set_size_request(box, 176, 28);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(close, "flat");
    gtk_widget_add_css_class(close, "circular");
    gtk_widget_set_tooltip_text(close, "Close tab");
    gtk_widget_set_focusable(close, FALSE);
    gtk_box_append(GTK_BOX(box), tab->title_label);
    gtk_box_append(GTK_BOX(box), tab->audio_btn);
    gtk_box_append(GTK_BOX(box), close);
    g_signal_connect(close, "clicked", G_CALLBACK(on_close_tab), tab);
    tab->tab_label = box;
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);  // any button; the left one stays with GtkNotebook
    g_signal_connect(click, "pressed", G_CALLBACK(+[](GtkGestureClick *g, int, double x, double y, gpointer d) {
        if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g)) != GDK_BUTTON_SECONDARY) return;
        gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
        show_tab_menu(static_cast<Tab *>(d), x, y);
    }), tab);
    g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick *g, int, double, double, gpointer d) {
        if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g)) != GDK_BUTTON_MIDDLE) return;
        auto *t = static_cast<Tab *>(d);
        g_idle_add(run_tab_action, new TabAction{t->browser, t->id, kTabClose});
    }), tab);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(click));
    return box;
}

static void on_favicon(GObject *, GParamSpec *, gpointer data) { update_tab_icon(static_cast<Tab *>(data)); }
static void on_audio(GObject *object, GParamSpec *, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    WebKitWebView *v = WEBKIT_WEB_VIEW(object);
    bool muted = webkit_web_view_get_is_muted(v), playing = webkit_web_view_is_playing_audio(v);
    gtk_widget_set_visible(tab->audio_btn, playing || muted);
    gtk_button_set_icon_name(GTK_BUTTON(tab->audio_btn), muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic");
    gtk_widget_set_tooltip_text(tab->audio_btn, muted ? "Unmute tab" : "Mute tab");
}
static void on_mouse_target(WebKitWebView *, WebKitHitTestResult *hit, guint, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    const char *link = webkit_hit_test_result_context_is_link(hit) ? webkit_hit_test_result_get_link_uri(hit) : nullptr;
    if (link && *link) { b->hover_link = link; set_status(b, link, true); }
    else if (!b->hover_link.empty()) { b->hover_link.clear(); set_status(b, ""); }
}
// The page asked for full screen (video, games): hide the browser chrome until it leaves.
static void set_web_fullscreen(Browser *b, bool on) {
    b->web_fullscreen = on;
    if (b->toolbar) gtk_widget_set_visible(b->toolbar, !on);
    if (on) set_status(b, "");
    if (b->bookmark_bar) gtk_widget_set_visible(b->bookmark_bar, !on && b->store.meta("bookmark_bar") == "1");
    if (b->notebook) gtk_notebook_set_show_tabs(GTK_NOTEBOOK(b->notebook), !on);
}
static gboolean on_enter_fullscreen(WebKitWebView *, gpointer data) { set_web_fullscreen(static_cast<Tab *>(data)->browser, true); return FALSE; }
static gboolean on_leave_fullscreen(WebKitWebView *, gpointer data) { set_web_fullscreen(static_cast<Tab *>(data)->browser, false); return FALSE; }

// Certificate problems: show our own page with an explicit "accept the risk" link instead of WebKit's generic error.
static std::string tls_errors_text(GTlsCertificateFlags f) {
    std::string out;
    auto add = [&](GTlsCertificateFlags bit, const char *t) { if (f & bit) out += std::string("<li>") + t + "</li>"; };
    add(G_TLS_CERTIFICATE_UNKNOWN_CA, "The certificate is not issued by a trusted authority.");
    add(G_TLS_CERTIFICATE_BAD_IDENTITY, "The certificate belongs to a different site.");
    add(G_TLS_CERTIFICATE_NOT_ACTIVATED, "The certificate is not valid yet.");
    add(G_TLS_CERTIFICATE_EXPIRED, "The certificate has expired.");
    add(G_TLS_CERTIFICATE_REVOKED, "The certificate has been revoked.");
    add(G_TLS_CERTIFICATE_INSECURE, "The certificate uses an insecure algorithm.");
    if (out.empty()) out = "<li>The certificate could not be verified.</li>";
    return out;
}
static gboolean on_tls_error(WebKitWebView *view, const char *failing_uri, GTlsCertificate *cert, GTlsCertificateFlags errors, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    if (tab->tls_cert) g_object_unref(tab->tls_cert);
    tab->tls_cert = G_TLS_CERTIFICATE(g_object_ref(cert));
    tab->tls_host = host_of(failing_uri ? failing_uri : "");
    tab->tls_uri = failing_uri ? failing_uri : "";
    std::string html = message_page(b, "Warning: potential security risk",
        "<p>ReedBrowser stopped loading <code>" + html_escape(tab->tls_host) + "</code> because its secure connection could not be verified. "
        "Someone could be trying to impersonate the site or read what you send.</p><ul>" + tls_errors_text(errors) + "</ul>" +
        page_button(b, "back", "Go back (recommended)", true) + page_button(b, "tls-accept", "Accept the risk and continue", false));
    show_message_page(tab, html, tab->tls_uri);
    set_status(b, "Secure connection failed for " + tab->tls_host);
    return TRUE;
}

static WebKitWebView *create_tab(Browser *b, bool private_mode, const std::string &uri, bool background, WebKitWebView *related) {
    auto holder = std::make_unique<Tab>();
    Tab *tab = holder.get();
    tab->browser = b;
    tab->id = b->next_tab_id++;
    tab->private_mode = private_mode;
    if (private_mode) {
        if (!b->private_session) {
            b->private_session = webkit_network_session_new_ephemeral();
            webkit_network_session_set_itp_enabled(b->private_session, TRUE);
            webkit_website_data_manager_set_favicons_enabled(webkit_network_session_get_website_data_manager(b->private_session), TRUE);
            connect_download_session(b, b->private_session, true);
        }
        tab->session = WEBKIT_NETWORK_SESSION(g_object_ref(b->private_session));
    } else {
        tab->session = WEBKIT_NETWORK_SESSION(g_object_ref(b->normal_session));
    }

    WebKitSettings *settings = webkit_settings_new();
    webkit_settings_set_enable_javascript(settings, TRUE);
    webkit_settings_set_enable_webgl(settings, TRUE);
    webkit_settings_set_enable_developer_extras(settings, TRUE);  // Inspect Element / F12
    webkit_settings_set_enable_media_stream(settings, TRUE);      // getUserMedia; still gated by the permission prompt
    webkit_settings_set_enable_webrtc(settings, TRUE);
    webkit_settings_set_enable_encrypted_media(settings, TRUE);   // EME, where a CDM is installed
    webkit_settings_set_enable_mediasource(settings, TRUE);
    webkit_settings_set_enable_smooth_scrolling(settings, TRUE);
    webkit_settings_set_enable_back_forward_navigation_gestures(settings, TRUE);
    webkit_settings_set_javascript_can_open_windows_automatically(settings, FALSE);  // popup blocker: only on user gestures
    tab->content_manager = webkit_user_content_manager_new();
    if (b->content_filter) webkit_user_content_manager_add_filter(tab->content_manager, b->content_filter);
    apply_lists(b, tab, "");
    if (related) {
        // Session and web process come from the opener; passing network-session too is not allowed.
        tab->view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "related-view", related, "settings", settings,
                                                 "user-content-manager", tab->content_manager, nullptr));
    } else {
        tab->view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "network-session", tab->session,
            "settings", settings,
            "user-content-manager", tab->content_manager,
            nullptr));
    }
    g_object_unref(settings);
    if (b->ext) b->ext->attach_view(tab->view, tab->content_manager, tab->id, private_mode);
    g_signal_connect(tab->view, "context-menu", G_CALLBACK(on_tab_context_menu), tab);
    if (!private_mode) attach_amo_support(b, tab->view, tab->content_manager);
    g_object_unref(tab->content_manager);
    gtk_widget_set_hexpand(GTK_WIDGET(tab->view), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(tab->view), TRUE);

    g_signal_connect(tab->view, "notify::title", G_CALLBACK(on_title_changed), tab);
    g_signal_connect(tab->view, "notify::uri", G_CALLBACK(on_uri_changed), tab);
    g_signal_connect(tab->view, "notify::estimated-load-progress", G_CALLBACK(on_progress), tab);
    g_signal_connect(tab->view, "notify::is-loading", G_CALLBACK(on_is_loading), tab);
    g_signal_connect(tab->view, "notify::favicon", G_CALLBACK(on_favicon), tab);
    g_signal_connect(tab->view, "notify::is-playing-audio", G_CALLBACK(on_audio), tab);
    g_signal_connect(tab->view, "notify::is-muted", G_CALLBACK(on_audio), tab);
    g_signal_connect(tab->view, "load-changed", G_CALLBACK(on_load_changed), tab);
    g_signal_connect(tab->view, "load-failed", G_CALLBACK(on_load_failed), tab);
    g_signal_connect(tab->view, "load-failed-with-tls-errors", G_CALLBACK(on_tls_error), tab);
    g_signal_connect(tab->view, "permission-request", G_CALLBACK(on_permission), tab);
    g_signal_connect(tab->view, "query-permission-state", G_CALLBACK(on_query_permission), tab);
    g_signal_connect(tab->view, "web-process-terminated", G_CALLBACK(on_process_terminated), tab);
    g_signal_connect(tab->view, "create", G_CALLBACK(on_create_view), tab);
    g_signal_connect(tab->view, "decide-policy", G_CALLBACK(on_decide_policy), tab);
    g_signal_connect(tab->view, "mouse-target-changed", G_CALLBACK(on_mouse_target), tab);
    g_signal_connect(tab->view, "enter-fullscreen", G_CALLBACK(on_enter_fullscreen), tab);
    g_signal_connect(tab->view, "leave-fullscreen", G_CALLBACK(on_leave_fullscreen), tab);
    g_signal_connect(tab->view, "close", G_CALLBACK(+[](WebKitWebView *, gpointer d) {  // window.close()
        Tab *t = static_cast<Tab *>(d);
        g_idle_add(+[](gpointer p) -> gboolean {
            auto *pair = static_cast<std::pair<Browser *, int> *>(p);
            for (auto &x : pair->first->tabs) if (x->id == pair->second) { close_tab(pair->first, x.get()); break; }
            delete pair;
            return G_SOURCE_REMOVE;
        }, new std::pair<Browser *, int>(t->browser, t->id));
    }), tab);

    GtkWidget *label = make_tab_label(tab);
    // New tabs open next to the current one (Firefox behaviour); restored/session tabs append.
    int position = -1;
    if (related || (!background && !b->tabs.empty())) {
        int cur = gtk_notebook_get_current_page(GTK_NOTEBOOK(b->notebook));
        if (cur >= 0 && related) position = cur + 1;
    }
    int page = gtk_notebook_insert_page(GTK_NOTEBOOK(b->notebook), GTK_WIDGET(tab->view), label, position);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(b->notebook), GTK_WIDGET(tab->view), TRUE);
    b->tabs.push_back(std::move(holder));
    if (!background) gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), page);
    if (b->ext && !private_mode) b->ext->tab_created(tab->id);

    if (related) return tab->view;  // WebKit loads the popup's URL itself
    if (uri == kNoLoad) return tab->view;
    schedule_save_session(b);
    if (!uri.empty() && background) {
        tab->uri = uri;
        tab->needs_load = true;
        tab->title = uri;
        update_tab_label(tab);
    } else if (!uri.empty()) webkit_web_view_load_uri(tab->view, uri.c_str());
    else load_home(tab);
    return tab->view;
}

static void navigate(Browser *b) {
    Tab *tab = active_tab(b);
    if (!tab) return;
    std::string uri = normalize_input(gtk_editable_get_text(GTK_EDITABLE(b->address)));
    if (uri.empty()) return;
    b->address_dirty = false;
    gtk_widget_grab_focus(GTK_WIDGET(tab->view));
    webkit_web_view_load_uri(tab->view, uri.c_str());
}

static void on_address_activate(GtkEntry *, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    if (b->suggest_pop && gtk_widget_get_visible(b->suggest_pop)) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(b->suggest_list));
        const char *u = row ? static_cast<const char *>(g_object_get_data(G_OBJECT(row), "uri")) : nullptr;
        gtk_popover_popdown(GTK_POPOVER(b->suggest_pop));
        if (u) { b->suggest_lock = true; gtk_editable_set_text(GTK_EDITABLE(b->address), u); b->suggest_lock = false; }
    }
    navigate(b);
}

// ---- address bar suggestions: bookmarks and history matches under the entry ----
static void suggest_add_row(Browser *b, const std::string &title, const std::string &uri, const char *icon) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(box, 6); gtk_widget_set_margin_end(box, 6); gtk_widget_set_margin_top(box, 3); gtk_widget_set_margin_bottom(box, 3);
    gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
    GtkWidget *t = gtk_label_new(title.c_str()); gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END); gtk_label_set_xalign(GTK_LABEL(t), 0); gtk_label_set_max_width_chars(GTK_LABEL(t), 50);
    GtkWidget *u = gtk_label_new(uri.c_str()); gtk_label_set_ellipsize(GTK_LABEL(u), PANGO_ELLIPSIZE_MIDDLE); gtk_label_set_xalign(GTK_LABEL(u), 0); gtk_widget_add_css_class(u, "dim-label"); gtk_widget_set_hexpand(u, TRUE);
    gtk_box_append(GTK_BOX(box), t); gtk_box_append(GTK_BOX(box), u);
    GtkWidget *row = gtk_list_box_row_new(); gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    g_object_set_data_full(G_OBJECT(row), "uri", g_strdup(uri.c_str()), g_free);
    gtk_list_box_append(GTK_LIST_BOX(b->suggest_list), row);
}
static void update_suggestions(Browser *b) {
    if (!b->suggest_pop || b->suggest_lock) return;
    b->address_dirty = true;
    std::string text = gtk_editable_get_text(GTK_EDITABLE(b->address));
    while (GtkWidget *c = gtk_widget_get_first_child(b->suggest_list)) gtk_list_box_remove(GTK_LIST_BOX(b->suggest_list), c);
    auto trimmed = text.substr(0, text.find_last_not_of(" \t") + 1);
    if (trimmed.empty()) { gtk_popover_popdown(GTK_POPOVER(b->suggest_pop)); return; }
    Tab *tab = active_tab(b);
    std::string target = normalize_input(trimmed);
    bool is_search = target == urlutil::search_url(b->search_engine, trimmed);
    suggest_add_row(b, is_search ? std::string("Search ") + urlutil::engine(b->search_engine).name + " for “" + trimmed + "”" : "Go to " + target,
                    target, is_search ? "system-search-symbolic" : "go-jump-symbolic");
    if (!(tab && tab->private_mode))
        for (auto &r : b->store.suggest(trimmed, 7)) if (r.uri != target) suggest_add_row(b, r.title.empty() ? r.uri : r.title, r.uri, b->store.is_bookmarked(r.uri) ? "starred-symbolic" : "document-open-recent-symbolic");
    gtk_list_box_select_row(GTK_LIST_BOX(b->suggest_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(b->suggest_list), 0));
    gtk_widget_set_size_request(b->suggest_pop, std::max(320, gtk_widget_get_width(b->address)), -1);
    gtk_popover_popup(GTK_POPOVER(b->suggest_pop));
}
static void setup_suggestions(Browser *b) {
    b->suggest_pop = gtk_popover_new();
    gtk_popover_set_autohide(GTK_POPOVER(b->suggest_pop), FALSE);
    gtk_popover_set_has_arrow(GTK_POPOVER(b->suggest_pop), FALSE);
    gtk_popover_set_position(GTK_POPOVER(b->suggest_pop), GTK_POS_BOTTOM);
    gtk_widget_set_halign(b->suggest_pop, GTK_ALIGN_START);
    gtk_widget_set_parent(b->suggest_pop, b->address);
    g_signal_connect(b->address, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer d) {  // a popover set by hand must be removed by hand
        auto *br = static_cast<Browser *>(d);
        if (br->suggest_pop) gtk_widget_unparent(br->suggest_pop);
        br->suggest_pop = br->suggest_list = nullptr;
    }), b);
    b->suggest_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(b->suggest_list), GTK_SELECTION_BROWSE);
    gtk_widget_set_focusable(b->suggest_list, FALSE);
    gtk_popover_set_child(GTK_POPOVER(b->suggest_pop), b->suggest_list);
    g_signal_connect(b->suggest_list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer d) {
        Browser *br = static_cast<Browser *>(d);
        gtk_list_box_select_row(GTK_LIST_BOX(br->suggest_list), row);
        on_address_activate(nullptr, br);
    }), b);
    g_signal_connect_swapped(b->address, "changed", G_CALLBACK(update_suggestions), b);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "enter", G_CALLBACK(+[](GtkEventControllerFocus *, gpointer d) { static_cast<Browser *>(d)->address_focused = true; }), b);
    g_signal_connect(focus, "leave", G_CALLBACK(+[](GtkEventControllerFocus *, gpointer d) {
        Browser *br = static_cast<Browser *>(d);
        br->address_focused = false;
        // Let a click on a suggestion land before the list goes away.
        g_timeout_add(180, +[](gpointer p) -> gboolean {
            Browser *x = static_cast<Browser *>(p);
            if (!x->address_focused && x->suggest_pop) gtk_popover_popdown(GTK_POPOVER(x->suggest_pop));
            return G_SOURCE_REMOVE;
        }, br);
    }), b);
    gtk_widget_add_controller(b->address, focus);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey *, guint keyval, guint, GdkModifierType, gpointer d) -> gboolean {
        Browser *br = static_cast<Browser *>(d);
        if (!gtk_widget_get_visible(br->suggest_pop)) return FALSE;
        if (keyval == GDK_KEY_Escape) {
            gtk_popover_popdown(GTK_POPOVER(br->suggest_pop));
            br->address_dirty = false;
            if (Tab *t = active_tab(br)) update_chrome(br, t);
            return TRUE;
        }
        if (keyval != GDK_KEY_Down && keyval != GDK_KEY_Up) return FALSE;
        GtkListBoxRow *cur = gtk_list_box_get_selected_row(GTK_LIST_BOX(br->suggest_list));
        int i = cur ? gtk_list_box_row_get_index(cur) : -1;
        GtkListBoxRow *next = gtk_list_box_get_row_at_index(GTK_LIST_BOX(br->suggest_list), keyval == GDK_KEY_Down ? i + 1 : std::max(0, i - 1));
        if (next) gtk_list_box_select_row(GTK_LIST_BOX(br->suggest_list), next);
        return TRUE;
    }), b);
    gtk_widget_add_controller(b->address, keys);
}

static void on_back(GtkButton *, gpointer data) {
    Browser *b = static_cast<Browser *>(data); if (auto *t = active_tab(b)) webkit_web_view_go_back(t->view);
}
static void on_forward(GtkButton *, gpointer data) {
    Browser *b = static_cast<Browser *>(data); if (auto *t = active_tab(b)) webkit_web_view_go_forward(t->view);
}
// A page of ours has no address to reload; the one that failed does.
static void reload_tab(Tab *t) {
    if (t->error_page && !t->uri.empty()) webkit_web_view_load_uri(t->view, t->uri.c_str()); else webkit_web_view_reload(t->view);
}
static void reload_or_stop(Tab *t) { if (webkit_web_view_is_loading(t->view)) webkit_web_view_stop_loading(t->view); else reload_tab(t); }
static void on_reload(GtkButton *, gpointer data) {
    Browser *b = static_cast<Browser *>(data); if (auto *t = active_tab(b)) reload_or_stop(t);
}
static void on_home(GtkButton *, gpointer data) {
    Browser *b = static_cast<Browser *>(data); if (auto *t = active_tab(b)) load_home(t);
}
static void on_new_tab(GtkButton *, gpointer data) { open_new_tab(static_cast<Browser *>(data), false); }

static void toggle_bookmark(Browser *b) {
    Tab *tab = active_tab(b);
    if (!tab || tab->private_mode) { set_status(b, "Bookmarks are disabled in private tabs."); return; }
    const char *uri = webkit_web_view_get_uri(tab->view);
    if (!uri || !starts_with(uri, "http")) { set_status(b, "Only website pages can be bookmarked."); return; }
    if (b->store.is_bookmarked(uri)) {
        b->store.remove_bookmark_uri(uri);
        set_status(b, "Bookmark removed.");
    } else {
        const char *title = webkit_web_view_get_title(tab->view);
        b->store.add_bookmark(title ? title : uri, uri);
        set_status(b, "Bookmark saved.");
    }
    bookmarks_changed(b);
}
static void on_bookmark(GtkButton *, gpointer data) { toggle_bookmark(static_cast<Browser *>(data)); }

static void show_find(Browser *b) {
    gtk_revealer_set_reveal_child(GTK_REVEALER(b->find_revealer), TRUE);
    gtk_widget_grab_focus(b->find_entry);
    gtk_editable_select_region(GTK_EDITABLE(b->find_entry), 0, -1);
}
static const WebKitFindOptions kFindOpts = static_cast<WebKitFindOptions>(WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE | WEBKIT_FIND_OPTIONS_WRAP_AROUND);

static void on_counted_matches(WebKitFindController *, guint count, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    std::string label = count == 0 ? "No matches" : std::to_string(count) + (count == 1 ? " match" : " matches");
    gtk_label_set_text(GTK_LABEL(b->find_count), label.c_str());
}
static void on_failed_to_find(WebKitFindController *, gpointer data) {
    gtk_label_set_text(GTK_LABEL(static_cast<Browser *>(data)->find_count), "No matches");
}
static void ensure_find_signals(Browser *b, WebKitFindController *find) {
    if (g_object_get_data(G_OBJECT(find), "reed-find-signals")) return;
    g_object_set_data(G_OBJECT(find), "reed-find-signals", GINT_TO_POINTER(1));
    g_signal_connect(find, "counted-matches", G_CALLBACK(on_counted_matches), b);
    g_signal_connect(find, "failed-to-find-text", G_CALLBACK(on_failed_to_find), b);
}
// Start a fresh search (called as the user types).
static void find_start(Browser *b) {
    Tab *tab = active_tab(b); if (!tab) return;
    WebKitFindController *find = webkit_web_view_get_find_controller(tab->view);
    ensure_find_signals(b, find);
    const char *text = gtk_editable_get_text(GTK_EDITABLE(b->find_entry));
    if (!text || !*text) {
        webkit_find_controller_search_finish(find);
        gtk_label_set_text(GTK_LABEL(b->find_count), "");
        return;
    }
    webkit_find_controller_search(find, text, kFindOpts, 1000);
    webkit_find_controller_count_matches(find, text, kFindOpts, 1000);
}
// Step to the next/previous match of the current search.
static void find_step(Browser *b, bool forward) {
    Tab *tab = active_tab(b); if (!tab) return;
    const char *text = gtk_editable_get_text(GTK_EDITABLE(b->find_entry));
    if (!text || !*text) return;
    WebKitFindController *find = webkit_web_view_get_find_controller(tab->view);
    ensure_find_signals(b, find);
    const char *current = webkit_find_controller_get_search_text(find);
    if (!current || g_strcmp0(current, text) != 0) { find_start(b); return; }
    if (forward) webkit_find_controller_search_next(find); else webkit_find_controller_search_previous(find);
}
static void close_find(Browser *b) {
    if (auto *t = active_tab(b)) {
        webkit_find_controller_search_finish(webkit_web_view_get_find_controller(t->view));
        if (gtk_revealer_get_reveal_child(GTK_REVEALER(b->find_revealer))) gtk_widget_grab_focus(GTK_WIDGET(t->view));
    }
    gtk_label_set_text(GTK_LABEL(b->find_count), "");
    gtk_revealer_set_reveal_child(GTK_REVEALER(b->find_revealer), FALSE);
}
static void on_find_changed(GtkEditable *, gpointer data) { find_start(static_cast<Browser *>(data)); }
static void on_find_activate(GtkEntry *, gpointer data) { find_step(static_cast<Browser *>(data), true); }
static void on_find_next(GtkButton *, gpointer data) { find_step(static_cast<Browser *>(data), true); }
static void on_find_prev(GtkButton *, gpointer data) { find_step(static_cast<Browser *>(data), false); }
static void on_find_close(GtkButton *, gpointer data) { close_find(static_cast<Browser *>(data)); }

static void zoom_by(Browser *b, Tab *tab, double delta) {
    if (!tab) return;
    static const double steps[] = {0.3, 0.5, 0.67, 0.8, 0.9, 1.0, 1.1, 1.2, 1.33, 1.5, 1.7, 2.0, 2.4, 3.0};
    double cur = webkit_web_view_get_zoom_level(tab->view), next = 1.0;
    if (delta == 0) next = 1.0;
    else if (delta > 0) { next = 3.0; for (double st : steps) if (st > cur + 0.001) { next = st; break; } }
    else { next = 0.3; for (double st : steps) if (st < cur - 0.001) next = st; }
    webkit_web_view_set_zoom_level(tab->view, next);
    const char *u = webkit_web_view_get_uri(tab->view);
    if (!tab->private_mode && u && starts_with(u, "http")) b->store.set_zoom(host_of(u), next);
    set_status(b, "Zoom " + std::to_string(static_cast<int>(std::lround(next * 100))) + "%");
}
static void show_devtools(Browser *b) {
    if (Tab *t = active_tab(b)) webkit_web_inspector_show(webkit_web_view_get_inspector(t->view));
}
static void select_tab_index(Browser *b, int n) {  // Ctrl+1..8, Ctrl+9 = last
    int count = gtk_notebook_get_n_pages(GTK_NOTEBOOK(b->notebook));
    if (count <= 0) return;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), n == 9 ? count - 1 : std::min(n - 1, count - 1));
}

static bool is_reserved_key(guint keyval, GdkModifierType state) {
    const guint k = gdk_keyval_to_lower(keyval);
    return (state & GDK_CONTROL_MASK) && !(state & GDK_ALT_MASK) &&
           (k == GDK_KEY_t || k == GDK_KEY_w || k == GDK_KEY_l || k == GDK_KEY_n || k == GDK_KEY_q ||
            keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab || keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_Page_Down);
}
static gboolean on_key_pressed(GtkEventControllerKey *, guint keyval, guint, GdkModifierType state, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    const bool ctrl = (state & GDK_CONTROL_MASK) != 0;
    const bool shift = (state & GDK_SHIFT_MASK) != 0;
    const bool alt = (state & GDK_ALT_MASK) != 0;
    Tab *tab = active_tab(b);
    const guint k = gdk_keyval_to_lower(keyval);
    // Extension shortcuts (manifest "commands") win over built-in ones, like Firefox, except a reserved few.
    if (!is_reserved_key(keyval, state) && b->ext && tab && !tab->private_mode && b->ext->handle_key(keyval, state, tab->id)) return TRUE;
    if (ctrl && (k == GDK_KEY_l) && !shift) { gtk_widget_grab_focus(b->address); gtk_editable_select_region(GTK_EDITABLE(b->address), 0, -1); return TRUE; }
    if (alt && keyval == GDK_KEY_d) { gtk_widget_grab_focus(b->address); gtk_editable_select_region(GTK_EDITABLE(b->address), 0, -1); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_t) { reopen_closed_tab(b); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_b) { toggle_bookmark_bar(b); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_i) { show_devtools(b); return TRUE; }
    if (keyval == GDK_KEY_F12) { show_devtools(b); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_r) { if (tab) webkit_web_view_reload_bypass_cache(tab->view); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_n) { open_new_tab(b, true); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_o) { show_bookmark_manager(b); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_y) { show_downloads(b); return TRUE; }
    if (ctrl && shift && k == GDK_KEY_a) { show_extension_manager(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_h) { show_history(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_p) { print_page(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_u) { view_source(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_m && tab) { webkit_web_view_set_is_muted(tab->view, !webkit_web_view_get_is_muted(tab->view)); return TRUE; }
    if (keyval == GDK_KEY_F11) { toggle_fullscreen(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_j) { show_downloads(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_t) { open_new_tab(b, false); return TRUE; }
    if (ctrl && !shift && (k == GDK_KEY_w || keyval == GDK_KEY_F4)) { if (tab) close_tab(b, tab); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_r) { if (tab) reload_tab(tab); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_q) { gtk_window_close(GTK_WINDOW(b->window)); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_d) { toggle_bookmark(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_f) { show_find(b); return TRUE; }
    if (ctrl && !shift && k == GDK_KEY_comma) { show_settings(b); return TRUE; }
    if (ctrl && shift && (keyval == GDK_KEY_ISO_Left_Tab || keyval == GDK_KEY_Tab || keyval == GDK_KEY_Page_Up)) {
        int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(b->notebook));
        if (n > 1) { int c = gtk_notebook_get_current_page(GTK_NOTEBOOK(b->notebook)); gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), c == 0 ? n - 1 : c - 1); }
        return TRUE;
    }
    if (ctrl && (keyval == GDK_KEY_Tab || keyval == GDK_KEY_Page_Down)) {
        int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(b->notebook));
        if (n > 1) { int c = gtk_notebook_get_current_page(GTK_NOTEBOOK(b->notebook)); gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), (c + 1) % n); }
        return TRUE;
    }
    if (ctrl && !shift && keyval >= GDK_KEY_1 && keyval <= GDK_KEY_9) { select_tab_index(b, static_cast<int>(keyval - GDK_KEY_0)); return TRUE; }
    if (alt && !ctrl && keyval >= GDK_KEY_1 && keyval <= GDK_KEY_9) { select_tab_index(b, static_cast<int>(keyval - GDK_KEY_0)); return TRUE; }
    if (alt && keyval == GDK_KEY_Left) { if (tab && webkit_web_view_can_go_back(tab->view)) webkit_web_view_go_back(tab->view); return TRUE; }
    if (alt && keyval == GDK_KEY_Right) { if (tab && webkit_web_view_can_go_forward(tab->view)) webkit_web_view_go_forward(tab->view); return TRUE; }
    if (alt && keyval == GDK_KEY_Home) { if (tab) load_home(tab); return TRUE; }
    if (keyval == GDK_KEY_F5) { if (tab) { if (ctrl) webkit_web_view_reload_bypass_cache(tab->view); else reload_tab(tab); } return TRUE; }
    if (keyval == GDK_KEY_Escape) {
        // Only take Escape when we have a use for it; pages need it for their own dialogs and players.
        bool used = false;
        if (gtk_revealer_get_reveal_child(GTK_REVEALER(b->find_revealer))) { close_find(b); used = true; }
        if (tab && webkit_web_view_is_loading(tab->view)) { webkit_web_view_stop_loading(tab->view); used = true; }
        return used;
    }
    if (ctrl && k == GDK_KEY_g) { find_step(b, !shift); return TRUE; }
    if (keyval == GDK_KEY_F3) { find_step(b, !shift); return TRUE; }
    if (ctrl && (keyval == GDK_KEY_plus || keyval == GDK_KEY_equal || keyval == GDK_KEY_KP_Add)) { zoom_by(b, tab, +1); return TRUE; }
    if (ctrl && (keyval == GDK_KEY_minus || keyval == GDK_KEY_underscore || keyval == GDK_KEY_KP_Subtract)) { zoom_by(b, tab, -1); return TRUE; }
    if (ctrl && (keyval == GDK_KEY_0 || keyval == GDK_KEY_KP_0)) { zoom_by(b, tab, 0); return TRUE; }
    return FALSE;
}


static void save_preferences(Browser *b) {
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_string(kf, "appearance", "theme", b->theme.c_str());
    g_key_file_set_string(kf, "appearance", "accent", b->accent.c_str());
    g_key_file_set_string(kf, "appearance", "density", b->density.c_str());
    g_key_file_set_integer(kf, "appearance", "ui-font-size", b->ui_font_size);
    g_key_file_set_string(kf, "tabs", "position", b->tab_position.c_str());
    g_key_file_set_boolean(kf, "tabs", "restore-session", b->restore_session);
    g_key_file_set_string(kf, "search", "engine", b->search_engine.c_str());
    gsize len = 0; gchar *data = g_key_file_to_data(kf, &len, nullptr);
    std::string path = b->data_dir + "/preferences.ini";
    g_file_set_contents(path.c_str(), data, static_cast<gssize>(len), nullptr);
    g_free(data); g_key_file_unref(kf);
}
static bool valid_hex_color(const std::string &v) {
    if (v.size() != 7 || v[0] != '#') return false;
    return std::all_of(v.begin() + 1, v.end(), [](unsigned char c){ return std::isxdigit(c) != 0; });
}
static void apply_css(bool dark);
static void apply_custom_css(Browser *b) {
    if (!gdk_display_get_default()) return;
    char *css = g_strdup_printf(
        "button.suggested-action, button:checked { background:%s; color:white; }"
        ".toolbar button:hover { border-color:%s; } .notebook > header tab:checked { box-shadow:inset 3px 0 %s; } .load-progress progress { background:%s; }"
        ".address-entry:focus-within { border-color:%s; box-shadow:0 0 0 2px alpha(%s,.22); }"
        ".toolbar { font-size:%d%%; }",
        b->accent.c_str(), b->accent.c_str(), b->accent.c_str(), b->accent.c_str(), b->accent.c_str(), b->accent.c_str(), b->ui_font_size);
    // One provider, reloaded in place. Adding a new provider per change piled up dozens of them
    // (every tick of the text-size slider) and kept every old accent rule alive.
    static GtkCssProvider *provider = nullptr;
    if (!provider) {
        provider = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    }
    gtk_css_provider_load_from_string(provider, css);
    g_free(css);
}
static void set_theme(Browser *b, const std::string &theme) {
    b->theme = theme == "dark" || theme == "light" ? theme : "system";
    apply_css(b->theme == "dark");
    GtkSettings *settings = gtk_settings_get_default();
    if (settings && g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-application-prefer-dark-theme"))
        g_object_set(settings, "gtk-application-prefer-dark-theme", b->theme == "dark", nullptr);
    refresh_home_tabs(b);
    save_preferences(b);
    set_status(b, b->theme == "dark" ? "Dark mode enabled." : b->theme == "light" ? "Light mode enabled." : "Following system appearance.");
}
static void load_theme(Browser *b) {
    GKeyFile *kf = g_key_file_new();
    std::string path = b->data_dir + "/preferences.ini";
    if (g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        gchar *v = g_key_file_get_string(kf, "appearance", "theme", nullptr); if (v) { b->theme = v; g_free(v); }
        v = g_key_file_get_string(kf, "appearance", "accent", nullptr); if (v) { if (valid_hex_color(v)) b->accent = v; g_free(v); }
        v = g_key_file_get_string(kf, "appearance", "density", nullptr); if (v) { b->density = v; g_free(v); }
        v = g_key_file_get_string(kf, "tabs", "position", nullptr); if (v) { b->tab_position = v; g_free(v); }
        v = g_key_file_get_string(kf, "search", "engine", nullptr); if (v) { b->search_engine = urlutil::engine(v).id; g_free(v); }
        if (g_key_file_has_key(kf, "tabs", "restore-session", nullptr)) b->restore_session = g_key_file_get_boolean(kf, "tabs", "restore-session", nullptr);
        GError *err = nullptr; int size = g_key_file_get_integer(kf, "appearance", "ui-font-size", &err); if (!err && size >= 80 && size <= 140) b->ui_font_size = size; if (err) g_error_free(err);
    }
    g_key_file_unref(kf);
    if (b->theme != "dark" && b->theme != "light") b->theme = "system";
    g_engine = b->search_engine;
    if (b->density != "compact" && b->density != "comfortable" && b->density != "spacious") b->density = "comfortable";
    if (b->tab_position != "top" && b->tab_position != "bottom" && b->tab_position != "left" && b->tab_position != "right") b->tab_position = "left";
    GtkSettings *settings = gtk_settings_get_default();
    if (settings && g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-application-prefer-dark-theme"))
        g_object_set(settings, "gtk-application-prefer-dark-theme", b->theme == "dark", nullptr);
}
static void apply_appearance(Browser *b) {
    apply_css(b->theme == "dark");
    apply_custom_css(b);
    if (b->notebook) {
        GtkPositionType pos = b->tab_position == "top" ? GTK_POS_TOP : b->tab_position == "bottom" ? GTK_POS_BOTTOM : b->tab_position == "right" ? GTK_POS_RIGHT : GTK_POS_LEFT;
        gtk_notebook_set_tab_pos(GTK_NOTEBOOK(b->notebook), pos);
    }
    if (b->toolbar) {
        const char *klass = b->density == "compact" ? "compact-ui" : b->density == "spacious" ? "spacious-ui" : "comfortable-ui";
        gtk_widget_remove_css_class(b->toolbar, "compact-ui"); gtk_widget_remove_css_class(b->toolbar, "spacious-ui"); gtk_widget_remove_css_class(b->toolbar, "comfortable-ui");
        gtk_widget_add_css_class(b->toolbar, klass);
    }
    save_preferences(b);
}
static void extension_message(Browser *b, const std::string &title, const std::string &message) {
    GtkWidget *win = gtk_window_new();
    gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE); gtk_window_set_title(GTK_WINDOW(win), title.c_str()); gtk_window_set_default_size(GTK_WINDOW(win), 420, 150);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 18); gtk_widget_set_margin_end(box, 18); gtk_widget_set_margin_top(box, 18); gtk_widget_set_margin_bottom(box, 18);
    GtkWidget *label = gtk_label_new(message.c_str()); gtk_label_set_wrap(GTK_LABEL(label), TRUE); gtk_box_append(GTK_BOX(box), label);
    GtkWidget *button = gtk_button_new_with_label("Close"); gtk_widget_set_halign(button, GTK_ALIGN_END); gtk_box_append(GTK_BOX(box), button);
    g_signal_connect_swapped(button, "clicked", G_CALLBACK(gtk_window_destroy), win);
    gtk_window_set_child(GTK_WINDOW(win), box); gtk_window_present(GTK_WINDOW(win));
}
struct ExtAction { Browser *browser; GtkWidget *entry; };
static void start_extension_install(Browser *b, WebKitWebView *origin, const std::string &source, int install_id);
static void install_extension_clicked(GtkButton *, gpointer data) {
    auto *a = static_cast<ExtAction *>(data); const char *v = gtk_editable_get_text(GTK_EDITABLE(a->entry));
    if (!v || !*v) { extension_message(a->browser, "Install extension", "Paste an addons.mozilla.org URL or a local XPI/ZIP path."); return; }
    start_extension_install(a->browser, nullptr, v, -1);  // same background download + consent dialog as "Add to Firefox"
}
static void remove_extension_clicked(GtkButton *, gpointer data) {
    auto *a = static_cast<ExtAction *>(data); const char *v = gtk_editable_get_text(GTK_EDITABLE(a->entry));
    if (!v || !*v) { extension_message(a->browser, "Remove extension", "Enter the extension name or ID shown in the installed list."); return; }
    std::string msg; bool ok = a->browser->ext && a->browser->ext->remove(v, &msg);
    extension_message(a->browser, ok ? "Extension removed" : "Removal failed", msg);
}
static GtkWidget *settings_section(const char *title, const char *description, GtkWidget *parent);
// Add-ons verified to work in ReedBrowser (see docs/EXTENSIONS.md "Tested add-ons"). Installed from
// addons.mozilla.org, so users get the official, Mozilla-signed builds and the normal consent dialog.
struct RecommendedAddon { const char *gecko_id, *amo_slug, *name, *blurb; };
static const RecommendedAddon kRecommendedAddons[] = {
    {"uBlock0@raymondhill.net", "ublock-origin", "uBlock Origin", "Blocks ads, trackers and malware sites. Full blocking engine, not the Lite version."},
    {"78272b6fa58f4a1abaac99321d503a20@proton.me", "proton-pass", "Proton Pass", "End-to-end encrypted password manager with email aliases."},
    {"{446900e4-71c2-419f-a6a7-df9c091e268b}", "bitwarden-password-manager", "Bitwarden", "Open-source password manager."},
    {"addon@darkreader.org", "darkreader", "Dark Reader", "Dark mode for every website."},
};
static void add_recommended_addons(Browser *b, GtkWidget *parent) {
    GtkWidget *sec = settings_section("Recommended add-ons", "Tested in ReedBrowser. Installed from addons.mozilla.org.", parent);
    std::set<std::string> have;
    if (b->ext) for (auto &x : b->ext->list()) have.insert(x.id);
    for (const auto &a : kRecommendedAddons) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2); gtk_widget_set_hexpand(text, TRUE);
        GtkWidget *n = gtk_label_new(a.name); gtk_widget_add_css_class(n, "heading"); gtk_widget_set_halign(n, GTK_ALIGN_START);
        GtkWidget *d = gtk_label_new(a.blurb); gtk_label_set_wrap(GTK_LABEL(d), TRUE); gtk_widget_add_css_class(d, "dim-label"); gtk_widget_set_halign(d, GTK_ALIGN_START); gtk_label_set_xalign(GTK_LABEL(d), 0);
        gtk_box_append(GTK_BOX(text), n); gtk_box_append(GTK_BOX(text), d);
        bool installed = have.count(a.gecko_id) > 0;
        GtkWidget *btn = gtk_button_new_with_label(installed ? "Installed" : "Install");
        gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
        gtk_widget_set_sensitive(btn, !installed);
        if (!installed) gtk_widget_add_css_class(btn, "suggested-action");
        g_object_set_data(G_OBJECT(btn), "amo-source", const_cast<char *>(a.amo_slug));
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer data) {
            std::string src = std::string("amo:") + static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "amo-source"));
            gtk_widget_set_sensitive(GTK_WIDGET(bt), FALSE);
            gtk_button_set_label(bt, "Installing…");
            start_extension_install(static_cast<Browser *>(data), nullptr, src, -1);
        }), b);
        gtk_box_append(GTK_BOX(row), text); gtk_box_append(GTK_BOX(row), btn);
        gtk_box_append(GTK_BOX(sec), row);
    }
}
static GtkWidget *settings_section(const char *title, const char *description, GtkWidget *parent) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    GtkWidget *label = gtk_label_new(title); gtk_widget_add_css_class(label, "title-3"); gtk_widget_set_halign(label, GTK_ALIGN_START); gtk_box_append(GTK_BOX(box), label);
    GtkWidget *desc = gtk_label_new(description); gtk_label_set_wrap(GTK_LABEL(desc), TRUE); gtk_widget_add_css_class(desc, "dim-label"); gtk_widget_set_halign(desc, GTK_ALIGN_START); gtk_box_append(GTK_BOX(box), desc);
    gtk_box_append(GTK_BOX(parent), box); return box;
}
struct AccentApplyData { Browser *browser; GtkWidget *entry; };
static void show_settings(Browser *b) {
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window)); gtk_window_set_title(GTK_WINDOW(win), "ReedBrowser Settings"); gtk_window_set_default_size(GTK_WINDOW(win), 860, 650);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10); gtk_widget_set_margin_start(header, 20); gtk_widget_set_margin_end(header, 20); gtk_widget_set_margin_top(header, 16); gtk_widget_set_margin_bottom(header, 14);
    GtkWidget *title = gtk_label_new("Settings"); gtk_widget_add_css_class(title, "title-1"); gtk_widget_set_hexpand(title, TRUE); gtk_widget_set_halign(title, GTK_ALIGN_START);
    GtkWidget *close = gtk_button_new_with_label("Done"); gtk_box_append(GTK_BOX(header), title); gtk_box_append(GTK_BOX(header), close); gtk_box_append(GTK_BOX(root), header); g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), win);
    GtkWidget *search = gtk_search_entry_new(); gtk_widget_set_margin_start(search, 20); gtk_widget_set_margin_end(search, 20); gtk_widget_set_margin_bottom(search, 12); gtk_box_append(GTK_BOX(root), search);
    GtkWidget *pages = gtk_notebook_new(); gtk_notebook_set_tab_pos(GTK_NOTEBOOK(pages), GTK_POS_LEFT); gtk_widget_set_vexpand(pages, TRUE); gtk_box_append(GTK_BOX(root), pages);
    auto page = [&](const char *name) { GtkWidget *sc = gtk_scrolled_window_new(); GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18); gtk_widget_set_margin_start(box, 24); gtk_widget_set_margin_end(box, 24); gtk_widget_set_margin_top(box, 22); gtk_widget_set_margin_bottom(box, 22); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), box); gtk_notebook_append_page(GTK_NOTEBOOK(pages), sc, gtk_label_new(name)); return box; };
    GtkWidget *general = page("General");
    settings_section("Search engine", "Used for searches typed in the address bar and on the new-tab page.", general);
    {
        std::vector<const char *> names;
        guint selected = 0, i = 0;
        for (const auto &e : urlutil::engines()) { names.push_back(e.name); if (b->search_engine == e.id) selected = i; ++i; }
        names.push_back(nullptr);
        GtkWidget *eng = gtk_drop_down_new_from_strings(names.data());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(eng), selected); gtk_widget_set_halign(eng, GTK_ALIGN_START); gtk_widget_set_size_request(eng, 240, -1);
        g_signal_connect(eng, "notify::selected", G_CALLBACK(+[](GObject *o, GParamSpec *, gpointer d) {
            Browser *br = static_cast<Browser *>(d);
            guint v = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
            if (v < urlutil::engines().size()) { br->search_engine = urlutil::engines()[v].id; g_engine = br->search_engine; save_preferences(br); refresh_home_tabs(br); }
        }), b);
        gtk_box_append(GTK_BOX(general), eng);
    }
    settings_section("Startup", "What ReedBrowser shows when it starts.", general);
    {
        GtkWidget *restore = gtk_check_button_new_with_label("Reopen the tabs from last time");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(restore), b->restore_session);
        g_signal_connect(restore, "toggled", G_CALLBACK(+[](GtkCheckButton *c, gpointer d) {
            Browser *br = static_cast<Browser *>(d); br->restore_session = gtk_check_button_get_active(c); save_preferences(br);
        }), b);
        gtk_box_append(GTK_BOX(general), restore);
    }
    settings_section("Downloads", ("Files are saved to " + b->download_dir).c_str(), general);
    settings_section("Keyboard shortcuts", "Ctrl+T new tab · Ctrl+Shift+T reopen · Ctrl+L address · Ctrl+1…9 switch tab · Ctrl+D bookmark · Ctrl+F find · Ctrl+H history · Ctrl+J downloads · Ctrl+Shift+A extensions · Ctrl+M mute · F12 developer tools · Ctrl+Shift+R hard reload · Ctrl+, settings", general);
    GtkWidget *appearance = page("Appearance");
    settings_section("Color theme", "Choose a browser theme independently of your desktop.", appearance);
    const char *theme_options[] = {"System default", "Light", "Dark", nullptr};
    GtkWidget *theme = gtk_drop_down_new_from_strings(theme_options);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(theme), b->theme == "dark" ? 2 : b->theme == "light" ? 1 : 0); gtk_widget_set_halign(theme, GTK_ALIGN_START); gtk_widget_set_size_request(theme, 240, -1); gtk_box_append(GTK_BOX(appearance), theme);
    g_signal_connect(theme, "notify::selected", G_CALLBACK(+[](GObject *o, GParamSpec*, gpointer d){ guint v=gtk_drop_down_get_selected(GTK_DROP_DOWN(o)); set_theme(static_cast<Browser*>(d), v==2?"dark":v==1?"light":"system"); }), b);
    settings_section("Bookmarks bar", "Show your bookmarks in a row under the toolbar. You can also press Ctrl+Shift+B.", appearance);
    GtkWidget *bar_check = gtk_check_button_new_with_label("Show bookmarks bar");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(bar_check), gtk_widget_get_visible(b->bookmark_bar));
    g_signal_connect(bar_check, "toggled", G_CALLBACK(+[](GtkCheckButton *c, gpointer d) {
        Browser *br = static_cast<Browser *>(d);
        if (gtk_check_button_get_active(c) != gtk_widget_get_visible(br->bookmark_bar)) toggle_bookmark_bar(br);
    }), b);
    gtk_box_append(GTK_BOX(appearance), bar_check);
    settings_section("Accent color", "Choose a preset or enter any HEX color such as #8b5cf6.", appearance);
    GtkWidget *presets = gtk_flow_box_new(); gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(presets), GTK_SELECTION_NONE); gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(presets), 8); gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(presets), 8); gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(presets), 8);
    const char *colors[] = {"#3584e4","#e66100","#26a269","#9141ac","#c01c28","#1c71d8","#986a44","#5e5c64","#d33682","#00a6a6"};
    {
        static bool swatch_css = false;
        if (!swatch_css) {
            swatch_css = true;
            std::string css;
            int i = 0;
            for (const char *color : colors) css += std::string("button.swatch-") + std::to_string(i++) + "{color:" + color + ";font-size:22px;border:2px solid " + color + ";}";
            GtkCssProvider *cp = gtk_css_provider_new();
            gtk_css_provider_load_from_string(cp, css.c_str());
            gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(cp), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
            g_object_unref(cp);
        }
    }
    int swatch_index = 0;
    for (const char *color : colors) { GtkWidget *swatch=gtk_button_new_with_label("●"); gtk_widget_set_size_request(swatch,42,38); gtk_widget_add_css_class(swatch, ("swatch-" + std::to_string(swatch_index++)).c_str()); g_object_set_data_full(G_OBJECT(swatch),"accent",g_strdup(color),g_free); g_signal_connect(swatch,"clicked",G_CALLBACK(+[](GtkButton *bt,gpointer d){Browser *br=static_cast<Browser*>(d); br->accent=static_cast<const char*>(g_object_get_data(G_OBJECT(bt),"accent")); apply_appearance(br);}),b); gtk_flow_box_append(GTK_FLOW_BOX(presets),swatch); }
    gtk_box_append(GTK_BOX(appearance), presets);
    GtkWidget *custom_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8); GtkWidget *hex=gtk_entry_new(); gtk_entry_set_placeholder_text(GTK_ENTRY(hex),b->accent.c_str()); gtk_editable_set_text(GTK_EDITABLE(hex),b->accent.c_str()); gtk_widget_set_hexpand(hex,TRUE); GtkWidget *apply=gtk_button_new_with_label("Apply custom color"); gtk_box_append(GTK_BOX(custom_row),hex); gtk_box_append(GTK_BOX(custom_row),apply); gtk_box_append(GTK_BOX(appearance),custom_row);
    auto *hexdata=new AccentApplyData{b,hex}; g_signal_connect_data(apply,"clicked",G_CALLBACK(+[](GtkButton*,gpointer p){auto *v=static_cast<AccentApplyData*>(p); const char *c=gtk_editable_get_text(GTK_EDITABLE(v->entry)); std::string color=c?c:""; if (!valid_hex_color(color)){extension_message(v->browser,"Invalid accent color","Enter a six-digit HEX color, for example #3584e4.");return;} v->browser->accent=color; apply_appearance(v->browser);}),hexdata,+[](gpointer p,GClosure*){delete static_cast<AccentApplyData*>(p);},GConnectFlags(0));
    settings_section("Interface density", "Adjust spacing throughout the browser toolbar.", appearance);
    const char *density_options[] = {"Compact","Comfortable","Spacious",nullptr}; GtkWidget *density=gtk_drop_down_new_from_strings(density_options); gtk_drop_down_set_selected(GTK_DROP_DOWN(density),b->density=="compact"?0:b->density=="spacious"?2:1); gtk_widget_set_halign(density,GTK_ALIGN_START); gtk_widget_set_size_request(density,240,-1); gtk_box_append(GTK_BOX(appearance),density);
    g_signal_connect(density,"notify::selected",G_CALLBACK(+[](GObject*o,GParamSpec*,gpointer d){Browser*br=static_cast<Browser*>(d);guint v=gtk_drop_down_get_selected(GTK_DROP_DOWN(o));br->density=v==0?"compact":v==2?"spacious":"comfortable";apply_appearance(br);}),b);
    settings_section("UI text size", "Scale labels and controls in the browser interface.", appearance);
    GtkWidget *font_scale=gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,80,140,5); gtk_range_set_value(GTK_RANGE(font_scale),b->ui_font_size); gtk_scale_set_draw_value(GTK_SCALE(font_scale),TRUE); gtk_widget_set_size_request(font_scale,300,-1); gtk_widget_set_halign(font_scale,GTK_ALIGN_START); gtk_box_append(GTK_BOX(appearance),font_scale);
    g_signal_connect(font_scale,"value-changed",G_CALLBACK(+[](GtkRange*r,gpointer d){Browser*br=static_cast<Browser*>(d);br->ui_font_size=static_cast<int>(gtk_range_get_value(r));apply_appearance(br);}),b);
    settings_section("Tab placement", "Choose where your tabs appear.", appearance);
    const char *tab_options[] = {"Left","Top","Right","Bottom",nullptr}; GtkWidget *tabs=gtk_drop_down_new_from_strings(tab_options); gtk_drop_down_set_selected(GTK_DROP_DOWN(tabs),b->tab_position=="top"?1:b->tab_position=="right"?2:b->tab_position=="bottom"?3:0); gtk_widget_set_halign(tabs,GTK_ALIGN_START); gtk_widget_set_size_request(tabs,240,-1); gtk_box_append(GTK_BOX(appearance),tabs);
    g_signal_connect(tabs,"notify::selected",G_CALLBACK(+[](GObject*o,GParamSpec*,gpointer d){Browser*br=static_cast<Browser*>(d);guint v=gtk_drop_down_get_selected(GTK_DROP_DOWN(o));br->tab_position=v==1?"top":v==2?"right":v==3?"bottom":"left";apply_appearance(br);}),b);
    GtkWidget *exts = page("Extensions");
    add_recommended_addons(b, exts);
    GtkWidget *et = gtk_label_new("Installed extensions"); gtk_widget_add_css_class(et,"title-2"); gtk_widget_set_halign(et,GTK_ALIGN_START); gtk_box_append(GTK_BOX(exts),et);
    GtkWidget *scroll=gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll,TRUE); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll),170); GtkWidget *text=gtk_text_view_new(); gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE); gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(text),FALSE); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR); std::string list=b->ext?b->ext->describe():"Extension manager unavailable."; gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),list.c_str(),-1); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll),text); gtk_box_append(GTK_BOX(exts),scroll);
    GtkWidget *il=gtk_label_new("Install from Firefox Add-ons or a local package"); gtk_widget_set_halign(il,GTK_ALIGN_START); gtk_box_append(GTK_BOX(exts),il); GtkWidget *ir=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8); GtkWidget *ie=gtk_entry_new(); gtk_widget_set_hexpand(ie,TRUE); gtk_entry_set_placeholder_text(GTK_ENTRY(ie),"AMO URL or local .xpi/.zip path"); GtkWidget *ib=gtk_button_new_with_label("Install"); auto *ia=new ExtAction{b,ie}; g_signal_connect_data(ib,"clicked",G_CALLBACK(install_extension_clicked),ia,+[](gpointer p,GClosure*){delete static_cast<ExtAction*>(p);},GConnectFlags(0)); gtk_box_append(GTK_BOX(ir),ie);gtk_box_append(GTK_BOX(ir),ib);gtk_box_append(GTK_BOX(exts),ir);
    GtkWidget *rr=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8); GtkWidget *re=gtk_entry_new(); gtk_widget_set_hexpand(re,TRUE); gtk_entry_set_placeholder_text(GTK_ENTRY(re),"Extension name or ID to remove"); GtkWidget *rb=gtk_button_new_with_label("Remove"); auto *ra=new ExtAction{b,re};g_signal_connect_data(rb,"clicked",G_CALLBACK(remove_extension_clicked),ra,+[](gpointer p,GClosure*){delete static_cast<ExtAction*>(p);},GConnectFlags(0));gtk_box_append(GTK_BOX(rr),re);gtk_box_append(GTK_BOX(rr),rb);gtk_box_append(GTK_BOX(exts),rr);
    GtkWidget *warning=gtk_label_new("Extensions run right after install; reload open tabs to apply content scripts. Firefox API compatibility is still evolving.");gtk_label_set_wrap(GTK_LABEL(warning),TRUE);gtk_widget_add_css_class(warning,"dim-label");gtk_widget_set_halign(warning,GTK_ALIGN_START);gtk_box_append(GTK_BOX(exts),warning);
    GtkWidget *privacy=page("Privacy"); settings_section("Privacy & security", "Tracking prevention (WebKit ITP) is always on. Private tabs keep no history or site data.",privacy);
    if (b->filters) {
        settings_section("Ad & tracker blocking", "Filter lists are downloaded automatically and compiled into WebKit's native content blocker (the same engine Safari uses). Cosmetic filtering and network blocking both work; scripting-based filters (scriptlets) do not yet.", privacy);
        for (auto &l : FilterManager::catalog()) {
            GtkWidget *cb = gtk_check_button_new_with_label((l.name + " - " + l.description).c_str());
            gtk_check_button_set_active(GTK_CHECK_BUTTON(cb), b->filters->enabled(l.id));
            g_object_set_data_full(G_OBJECT(cb), "list-id", g_strdup(l.id.c_str()), g_free);
            g_signal_connect(cb, "toggled", G_CALLBACK(+[](GtkCheckButton *c, gpointer d) {
                static_cast<Browser *>(d)->filters->set_enabled(static_cast<const char *>(g_object_get_data(G_OBJECT(c), "list-id")), gtk_check_button_get_active(c));
            }), b);
            gtk_box_append(GTK_BOX(privacy), cb);
        }
        GtkWidget *upd = gtk_button_new_with_label("Update filter lists now"); gtk_widget_set_halign(upd, GTK_ALIGN_START);
        g_signal_connect(upd, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { static_cast<Browser *>(d)->filters->refresh(true); }), b);
        gtk_box_append(GTK_BOX(privacy), upd);
        GtkWidget *mylbl = gtk_label_new("My filters (Adblock Plus / uBlock syntax, one per line, e.g.  ||ads.example.com^  or  example.com##.banner)"); gtk_widget_set_halign(mylbl, GTK_ALIGN_START); gtk_label_set_wrap(GTK_LABEL(mylbl), TRUE);
        gtk_box_append(GTK_BOX(privacy), mylbl);
        GtkWidget *tv = gtk_text_view_new(); gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), b->filters->user_filters().c_str(), -1);
        GtkWidget *tsc = gtk_scrolled_window_new(); gtk_widget_set_size_request(tsc, -1, 120); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tsc), tv);
        gtk_box_append(GTK_BOX(privacy), tsc);
        GtkWidget *save = gtk_button_new_with_label("Save my filters"); gtk_widget_set_halign(save, GTK_ALIGN_START);
        g_object_set_data(G_OBJECT(save), "tv", tv);
        g_signal_connect(save, "clicked", G_CALLBACK(+[](GtkButton *btn, gpointer d) {
            GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_object_get_data(G_OBJECT(btn), "tv")));
            GtkTextIter a; GtkTextIter e2; gtk_text_buffer_get_bounds(buf, &a, &e2);
            char *t = gtk_text_buffer_get_text(buf, &a, &e2, FALSE);
            static_cast<Browser *>(d)->filters->set_user_filters(t); g_free(t);
        }), b);
        gtk_box_append(GTK_BOX(privacy), save);
        GtkWidget *tip = gtk_label_new("Tip: use the main menu item \"Turn ad blocking on/off for this site\" if a page breaks."); gtk_widget_set_halign(tip, GTK_ALIGN_START); gtk_widget_add_css_class(tip, "dim-label");
        gtk_box_append(GTK_BOX(privacy), tip);
    }
    {
        settings_section("Site permissions", "Answers you gave to sites asking for your location, camera, microphone, notifications or clipboard. Remove one to be asked again.", privacy);
        GtkWidget *plist = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_box_append(GTK_BOX(privacy), plist);
        auto fill = std::make_shared<std::function<void()>>();
        *fill = [b, plist, fill]() {
            while (GtkWidget *c = gtk_widget_get_first_child(plist)) gtk_box_remove(GTK_BOX(plist), c);
            auto rows = b->store.site_permissions();
            if (rows.empty()) { GtkWidget *l = gtk_label_new("No saved site permissions."); gtk_widget_add_css_class(l, "dim-label"); gtk_widget_set_halign(l, GTK_ALIGN_START); gtk_box_append(GTK_BOX(plist), l); }
            for (auto &r : rows) {
                GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
                GtkWidget *l = gtk_label_new((r.origin + "  ·  " + r.kind + "  ·  " + (r.allow ? "Allowed" : "Blocked")).c_str());
                gtk_widget_set_hexpand(l, TRUE); gtk_widget_set_halign(l, GTK_ALIGN_START); gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
                GtkWidget *rm = gtk_button_new_with_label("Remove");
                g_object_set_data_full(G_OBJECT(rm), "origin", g_strdup(r.origin.c_str()), g_free);
                g_object_set_data_full(G_OBJECT(rm), "kind", g_strdup(r.kind.c_str()), g_free);
                auto *holder = new std::shared_ptr<std::function<void()>>(fill);
                g_signal_connect_data(rm, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer d) {
                    auto *f = static_cast<std::shared_ptr<std::function<void()>> *>(d);
                    Browser *br = static_cast<Browser *>(g_object_get_data(G_OBJECT(bt), "browser"));
                    br->store.set_site_permission(static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "origin")), static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "kind")), -1);
                    auto keep = *f;  // the button (and this closure) is destroyed by the refill
                    g_idle_add(+[](gpointer p) -> gboolean { auto *ff = static_cast<std::shared_ptr<std::function<void()>> *>(p); (**ff)(); delete ff; return G_SOURCE_REMOVE; }, new std::shared_ptr<std::function<void()>>(keep));
                }), holder, +[](gpointer p, GClosure *) { delete static_cast<std::shared_ptr<std::function<void()>> *>(p); }, GConnectFlags(0));
                g_object_set_data(G_OBJECT(rm), "browser", b);
                gtk_box_append(GTK_BOX(row), l); gtk_box_append(GTK_BOX(row), rm);
                gtk_box_append(GTK_BOX(plist), row);
            }
        };
        (*fill)();
        settings_section("Clear browsing data", "Remove history, cookies and cached files. Bookmarks, passwords saved by extensions and settings are kept.", privacy);
        GtkWidget *clear = gtk_button_new_with_label("Clear history, cookies and cache…"); gtk_widget_set_halign(clear, GTK_ALIGN_START);
        g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
            Browser *br = static_cast<Browser *>(d);
            ask_user(br, "Clear browsing data?", "This removes the history, cookies and cached files, and signs you out of websites. It cannot be undone.", [br](bool yes) {
                if (!yes) return;
                br->store.clear_history();
                WebKitWebsiteDataManager *dm = webkit_network_session_get_website_data_manager(br->normal_session);
                webkit_website_data_manager_clear(dm, WEBKIT_WEBSITE_DATA_ALL, 0, nullptr, nullptr, nullptr);
                refresh_home_tabs(br);
                set_status(br, "Browsing data cleared.");
            }, "Clear data", "Cancel");
        }), b);
        gtk_box_append(GTK_BOX(privacy), clear);
    }
    GtkWidget *about=page("About"); GtkWidget *abt=gtk_label_new("ReedBrowser");gtk_widget_add_css_class(abt,"title-1");gtk_widget_set_halign(abt,GTK_ALIGN_START);gtk_box_append(GTK_BOX(about),abt);GtkWidget *desc=gtk_label_new(("Version " REEDBROWSER_VERSION " · GTK " + std::to_string(gtk_get_major_version()) + "." + std::to_string(gtk_get_minor_version()) + " · WebKitGTK " + std::to_string(webkit_get_major_version()) + "." + std::to_string(webkit_get_minor_version()) + "." + std::to_string(webkit_get_micro_version()) + "\nA native GTK4 + WebKitGTK browser with Firefox add-on support. AGPL-3.0.").c_str());gtk_widget_set_halign(desc,GTK_ALIGN_START);gtk_box_append(GTK_BOX(about),desc);
    // Settings search filters navigation pages by their visible page names.
    g_signal_connect(search,"search-changed",G_CALLBACK(+[](GtkSearchEntry *entry,gpointer d){GtkNotebook *nb=GTK_NOTEBOOK(d);const char*q=gtk_editable_get_text(GTK_EDITABLE(entry));std::string query=q?q:"";std::transform(query.begin(),query.end(),query.begin(),[](unsigned char c){return std::tolower(c);});if(query.empty())return;for(int i=0;i<gtk_notebook_get_n_pages(nb);++i){GtkWidget *tab=gtk_notebook_get_tab_label(nb,gtk_notebook_get_nth_page(nb,i));const char*t=GTK_IS_LABEL(tab)?gtk_label_get_text(GTK_LABEL(tab)):"";std::string name=t?t:"";std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return std::tolower(c);});if(name.find(query)!=std::string::npos){gtk_notebook_set_current_page(nb,i);break;}}}),pages);
    gtk_window_set_child(GTK_WINDOW(win),root); gtk_window_present(GTK_WINDOW(win));
}
// ======================================================================= bookmarks UI
static void refresh_home_tabs(Browser *b) {
    // Only tabs that really show the new-tab page. A restored tab that has not been opened yet has no
    // address in WebKit either; treating "no address" as "new tab" used to replace (and lose) those tabs.
    for (auto &tab : b->tabs) if (shows_home(tab.get())) webkit_web_view_reload(tab->view);
}

struct ManagerCtx { Browser *browser; GtkWidget *list; GtkWidget *search; GtkWidget *count; };
struct RowCtx { Browser *browser; long long id; };
struct EditCtx { Browser *browser; long long id; GtkWidget *win, *title, *uri, *folder, *error; };

static void manager_populate(Browser *b) {
    if (!b->manager_win) return;
    auto *ctx = static_cast<ManagerCtx *>(g_object_get_data(G_OBJECT(b->manager_win), "ctx"));
    if (!ctx) return;
    while (GtkWidget *c = gtk_widget_get_first_child(ctx->list)) gtk_list_box_remove(GTK_LIST_BOX(ctx->list), c);
    const char *q = gtk_editable_get_text(GTK_EDITABLE(ctx->search));
    auto rows = b->store.bookmarks_full(q ? q : "");
    std::string current = "\x01";
    for (const auto &r : rows) {
        if (r.folder != current) {
            current = r.folder;
            GtkWidget *h = gtk_label_new((current.empty() ? "Bookmarks" : current).c_str());
            gtk_widget_add_css_class(h, "heading"); gtk_widget_set_halign(h, GTK_ALIGN_START);
            gtk_widget_set_margin_top(h, 10); gtk_widget_set_margin_start(h, 6);
            GtkWidget *hr = gtk_list_box_row_new(); gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(hr), h);
            gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(hr), FALSE); gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(hr), FALSE);
            gtk_list_box_append(GTK_LIST_BOX(ctx->list), hr);
        }
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_margin_start(row, 8); gtk_widget_set_margin_end(row, 8); gtk_widget_set_margin_top(row, 4); gtk_widget_set_margin_bottom(row, 4);
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1); gtk_widget_set_hexpand(col, TRUE);
        GtkWidget *t = gtk_label_new((r.title.empty() ? r.uri : r.title).c_str()); gtk_widget_set_halign(t, GTK_ALIGN_START); gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END); gtk_label_set_xalign(GTK_LABEL(t), 0);
        GtkWidget *u = gtk_label_new(r.uri.c_str()); gtk_widget_set_halign(u, GTK_ALIGN_START); gtk_widget_add_css_class(u, "dim-label"); gtk_label_set_ellipsize(GTK_LABEL(u), PANGO_ELLIPSIZE_END); gtk_label_set_xalign(GTK_LABEL(u), 0);
        gtk_box_append(GTK_BOX(col), t); gtk_box_append(GTK_BOX(col), u);
        GtkWidget *open = gtk_button_new_from_icon_name("go-next-symbolic"); gtk_widget_set_tooltip_text(open, "Open");
        GtkWidget *edit = gtk_button_new_with_label("Edit"); gtk_widget_set_tooltip_text(edit, "Edit");
        GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic"); gtk_widget_set_tooltip_text(del, "Remove");
        for (GtkWidget *w : {open, edit, del}) { gtk_widget_add_css_class(w, "flat"); gtk_widget_set_valign(w, GTK_ALIGN_CENTER); }
        g_object_set_data_full(G_OBJECT(open), "uri", g_strdup(r.uri.c_str()), g_free);
        g_object_set_data(G_OBJECT(open), "browser", b);
        g_signal_connect(open, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer) {
            auto *br = static_cast<Browser *>(g_object_get_data(G_OBJECT(bt), "browser"));
            create_tab(br, false, static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "uri")), false);
        }), nullptr);
        g_signal_connect_data(edit, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
            auto *rc = static_cast<RowCtx *>(d); show_bookmark_editor(rc->browser, rc->id);
        }), new RowCtx{b, r.id}, +[](gpointer p, GClosure *) { delete static_cast<RowCtx *>(p); }, GConnectFlags(0));
        g_signal_connect_data(del, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
            auto *rc = static_cast<RowCtx *>(d); rc->browser->store.delete_bookmark(rc->id);
            set_status(rc->browser, "Bookmark removed."); bookmarks_changed(rc->browser);
        }), new RowCtx{b, r.id}, +[](gpointer p, GClosure *) { delete static_cast<RowCtx *>(p); }, GConnectFlags(0));
        gtk_box_append(GTK_BOX(row), col); gtk_box_append(GTK_BOX(row), open); gtk_box_append(GTK_BOX(row), edit); gtk_box_append(GTK_BOX(row), del);
        gtk_list_box_append(GTK_LIST_BOX(ctx->list), row);
    }
    int total = b->store.count_bookmarks();
    std::string msg = rows.empty() ? (total ? "No bookmarks match your search." : "No bookmarks yet. Press Ctrl+D on a page, or import them.")
                                   : std::to_string(rows.size()) + " of " + std::to_string(total) + " bookmarks";
    gtk_label_set_text(GTK_LABEL(ctx->count), msg.c_str());
}

static void bookmarks_changed(Browser *b) { refresh_home_tabs(b); manager_populate(b); rebuild_bookmark_bar(b); update_chrome(b, active_tab(b)); }

static void show_bookmark_manager(Browser *b) {
    if (b->manager_win) { gtk_window_present(GTK_WINDOW(b->manager_win)); manager_populate(b); return; }
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_title(GTK_WINDOW(win), "Bookmarks"); gtk_window_set_default_size(GTK_WINDOW(win), 640, 560);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(root, 12); gtk_widget_set_margin_end(root, 12); gtk_widget_set_margin_top(root, 12); gtk_widget_set_margin_bottom(root, 12);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *search = gtk_search_entry_new(); gtk_widget_set_hexpand(search, TRUE); gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search title, address or folder");
    GtkWidget *imp = gtk_button_new_with_label("Import…");
    gtk_box_append(GTK_BOX(top), search); gtk_box_append(GTK_BOX(top), imp); gtk_box_append(GTK_BOX(root), top);
    GtkWidget *list = gtk_list_box_new(); gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    gtk_box_append(GTK_BOX(root), scroll);
    GtkWidget *count = gtk_label_new(""); gtk_widget_set_halign(count, GTK_ALIGN_START); gtk_widget_add_css_class(count, "dim-label"); gtk_box_append(GTK_BOX(root), count);
    gtk_window_set_child(GTK_WINDOW(win), root);
    g_object_set_data_full(G_OBJECT(win), "ctx", new ManagerCtx{b, list, search, count}, +[](gpointer p) { delete static_cast<ManagerCtx *>(p); });
    b->manager_win = win;
    g_signal_connect(win, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer d) { static_cast<Browser *>(d)->manager_win = nullptr; }), b);
    g_signal_connect(search, "search-changed", G_CALLBACK(+[](GtkSearchEntry *, gpointer d) { manager_populate(static_cast<Browser *>(d)); }), b);
    g_signal_connect(imp, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { show_import_wizard(static_cast<Browser *>(d)); }), b);
    manager_populate(b);
    gtk_window_present(GTK_WINDOW(win));
}

static void show_bookmark_editor(Browser *b, long long id) {
    Bookmark bm;
    if (!b->store.get_bookmark(id, &bm)) return;
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->manager_win ? b->manager_win : b->window));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE); gtk_window_set_title(GTK_WINDOW(win), "Edit bookmark"); gtk_window_set_default_size(GTK_WINDOW(win), 460, 230);
    GtkWidget *grid = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(grid), 8); gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_widget_set_margin_start(grid, 16); gtk_widget_set_margin_end(grid, 16); gtk_widget_set_margin_top(grid, 16); gtk_widget_set_margin_bottom(grid, 16);
    const char *labels[] = {"Name", "Address", "Folder"};
    GtkWidget *entries[3];
    const std::string vals[3] = {bm.title, bm.uri, bm.folder};
    for (int i = 0; i < 3; ++i) {
        GtkWidget *l = gtk_label_new(labels[i]); gtk_widget_set_halign(l, GTK_ALIGN_END);
        entries[i] = gtk_entry_new(); gtk_widget_set_hexpand(entries[i], TRUE); gtk_editable_set_text(GTK_EDITABLE(entries[i]), vals[i].c_str());
        gtk_grid_attach(GTK_GRID(grid), l, 0, i, 1, 1); gtk_grid_attach(GTK_GRID(grid), entries[i], 1, i, 1, 1);
    }
    gtk_entry_set_placeholder_text(GTK_ENTRY(entries[2]), "None. Use Parent / Child for subfolders");
    GtkWidget *err = gtk_label_new(""); gtk_widget_set_halign(err, GTK_ALIGN_START); gtk_widget_add_css_class(err, "error");
    gtk_grid_attach(GTK_GRID(grid), err, 1, 3, 1, 1);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8); gtk_widget_set_halign(row, GTK_ALIGN_END);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel"); GtkWidget *save = gtk_button_new_with_label("Save"); gtk_widget_add_css_class(save, "suggested-action");
    gtk_box_append(GTK_BOX(row), cancel); gtk_box_append(GTK_BOX(row), save); gtk_grid_attach(GTK_GRID(grid), row, 0, 4, 2, 1);
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), win);
    g_signal_connect_data(save, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
        auto *c = static_cast<EditCtx *>(d);
        std::string title = gtk_editable_get_text(GTK_EDITABLE(c->title));
        std::string uri = normalize_input(gtk_editable_get_text(GTK_EDITABLE(c->uri)));
        std::string folder = gtk_editable_get_text(GTK_EDITABLE(c->folder));
        auto trim = [](std::string &v) { auto f = v.find_first_not_of(" \t"); auto l = v.find_last_not_of(" \t"); v = f == std::string::npos ? "" : v.substr(f, l - f + 1); };
        trim(title); trim(folder);
        if (uri.empty()) { gtk_label_set_text(GTK_LABEL(c->error), "Enter an address."); return; }
        if (!c->browser->store.update_bookmark(c->id, title, uri, folder)) { gtk_label_set_text(GTK_LABEL(c->error), "Another bookmark already uses that address."); return; }
        set_status(c->browser, "Bookmark saved.");
        Browser *br = c->browser; GtkWidget *w = c->win;
        gtk_window_destroy(GTK_WINDOW(w)); bookmarks_changed(br);
    }), new EditCtx{b, id, win, entries[0], entries[1], entries[2], err}, +[](gpointer p, GClosure *) { delete static_cast<EditCtx *>(p); }, GConnectFlags(0));
    gtk_window_set_child(GTK_WINDOW(win), grid); gtk_window_present(GTK_WINDOW(win));
}

// ----------------------------------------------------------------- import wizard
struct ImportCtx {
    Browser *browser; GtkWidget *win, *list, *status;
    std::vector<importer::Source> sources;
    std::vector<GtkWidget *> checks;
};
static void import_add_source(ImportCtx *c, const importer::Source &s, bool checked) {
    GtkWidget *chk = gtk_check_button_new_with_label(s.label.c_str());
    gtk_check_button_set_active(GTK_CHECK_BUTTON(chk), checked);
    gtk_widget_set_tooltip_text(chk, s.path.c_str());
    gtk_box_append(GTK_BOX(c->list), chk);
    c->sources.push_back(s); c->checks.push_back(chk);
}
static void import_run(GtkButton *, gpointer d) {
    auto *c = static_cast<ImportCtx *>(d);
    std::vector<Bookmark> all; std::string errors; int picked = 0;
    for (size_t i = 0; i < c->sources.size(); ++i) {
        if (!gtk_check_button_get_active(GTK_CHECK_BUTTON(c->checks[i]))) continue;
        ++picked;
        std::string err; auto items = importer::load(c->sources[i], &err);
        if (items.empty() && !err.empty()) errors += c->sources[i].label + ": " + err + "\n";
        all.insert(all.end(), items.begin(), items.end());
    }
    if (!picked) { gtk_label_set_text(GTK_LABEL(c->status), "Tick at least one source, or choose a file."); return; }
    int added = c->browser->store.import_bookmarks(all);
    std::string msg = "Imported " + std::to_string(added) + " new bookmark" + (added == 1 ? "" : "s");
    if ((int)all.size() > added) msg += " (" + std::to_string(all.size() - added) + " already saved)";
    msg += ".";
    if (!errors.empty()) msg += "\n" + errors;
    gtk_label_set_text(GTK_LABEL(c->status), msg.c_str());
    set_status(c->browser, msg.substr(0, msg.find('\n')));
    bookmarks_changed(c->browser);
}
static void import_choose(GtkButton *, gpointer d) {
    auto *c = static_cast<ImportCtx *>(d);
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Choose a bookmarks file (HTML export, Chrome 'Bookmarks', or Firefox places.sqlite)");
    // The wizard may be closed while the file chooser is open: hold a reference and check it is still alive.
    gtk_file_dialog_open(dlg, GTK_WINDOW(c->win), nullptr, +[](GObject *src, GAsyncResult *res, gpointer ud) {
        GtkWidget *win = GTK_WIDGET(ud);
        GFile *f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, nullptr);
        auto *ctx = static_cast<ImportCtx *>(g_object_get_data(G_OBJECT(win), "ctx"));
        bool alive = ctx && !g_object_get_data(G_OBJECT(win), "reed-closed");
        if (f && alive) {
            char *path = g_file_get_path(f);
            if (path) { auto s = importer::classify(path); char *base = g_path_get_basename(path); s.label = std::string("File — ") + base; g_free(base); import_add_source(ctx, s, true); }
            g_free(path);
        }
        if (f) g_object_unref(f);
        g_object_unref(win);
    }, g_object_ref(c->win));
    g_object_unref(dlg);
}
static void show_import_wizard(Browser *b) {
    auto *c = new ImportCtx{b, nullptr, nullptr, nullptr, {}, {}};
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_title(GTK_WINDOW(win), "Import bookmarks"); gtk_window_set_default_size(GTK_WINDOW(win), 520, 380);
    g_object_set_data_full(G_OBJECT(win), "ctx", c, +[](gpointer p) { delete static_cast<ImportCtx *>(p); });
    g_signal_connect(win, "destroy", G_CALLBACK(+[](GtkWidget *w, gpointer) { g_object_set_data(G_OBJECT(w), "reed-closed", GINT_TO_POINTER(1)); }), nullptr);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(root, 18); gtk_widget_set_margin_end(root, 18); gtk_widget_set_margin_top(root, 18); gtk_widget_set_margin_bottom(root, 18);
    GtkWidget *h = gtk_label_new("Bring your bookmarks along"); gtk_widget_add_css_class(h, "title-2"); gtk_widget_set_halign(h, GTK_ALIGN_START);
    GtkWidget *d = gtk_label_new("Import from other browsers on this computer, or choose an exported bookmarks file. Bookmarks you already have are kept, and nothing is deleted.");
    gtk_label_set_wrap(GTK_LABEL(d), TRUE); gtk_widget_set_halign(d, GTK_ALIGN_START); gtk_label_set_xalign(GTK_LABEL(d), 0);
    GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    GtkWidget *status = gtk_label_new(""); gtk_label_set_wrap(GTK_LABEL(status), TRUE); gtk_widget_set_halign(status, GTK_ALIGN_START); gtk_label_set_xalign(GTK_LABEL(status), 0);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *file = gtk_button_new_with_label("Choose file…"); GtkWidget *go = gtk_button_new_with_label("Import selected"); GtkWidget *close = gtk_button_new_with_label("Done");
    gtk_widget_add_css_class(go, "suggested-action"); gtk_widget_set_hexpand(file, FALSE);
    GtkWidget *spacer = gtk_label_new(""); gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(row), file); gtk_box_append(GTK_BOX(row), spacer); gtk_box_append(GTK_BOX(row), go); gtk_box_append(GTK_BOX(row), close);
    for (GtkWidget *w : {h, d, scroll, status, row}) gtk_box_append(GTK_BOX(root), w);
    c->win = win; c->list = list; c->status = status;
    auto found = importer::detect_sources();
    if (found.empty()) { GtkWidget *none = gtk_label_new("No other browsers were detected. Use “Choose file…” to import a bookmarks export (HTML)."); gtk_label_set_wrap(GTK_LABEL(none), TRUE); gtk_widget_set_halign(none, GTK_ALIGN_START); gtk_box_append(GTK_BOX(list), none); }
    for (const auto &s : found) import_add_source(c, s, true);
    g_signal_connect(go, "clicked", G_CALLBACK(import_run), c);
    g_signal_connect(file, "clicked", G_CALLBACK(import_choose), c);
    g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), win);
    gtk_window_set_child(GTK_WINDOW(win), root); gtk_window_present(GTK_WINDOW(win));
}

// ======================================================================= extension install from the web
static bool host_is(const std::string &uri, const char *host) {
    GUri *u = g_uri_parse(uri.c_str(), G_URI_FLAGS_PARSE_RELAXED, nullptr);
    bool ok = false;
    if (u) { const char *h = g_uri_get_host(u); ok = h && g_ascii_strcasecmp(h, host) == 0 && g_strcmp0(g_uri_get_scheme(u), "https") == 0; g_uri_unref(u); }
    return ok;
}
static bool is_trusted_install_host(const std::string &uri) {
    GUri *u = g_uri_parse(uri.c_str(), G_URI_FLAGS_PARSE_RELAXED, nullptr);
    bool ok = false;
    if (u) {
        std::string h = g_uri_get_host(u) ? g_uri_get_host(u) : "";
        for (auto &ch : h) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        auto ends = [&](const char *suf) { std::string s2 = suf; return h == s2.substr(1) || (h.size() > s2.size() && h.compare(h.size() - s2.size(), s2.size(), s2) == 0); };
        ok = g_strcmp0(g_uri_get_scheme(u), "https") == 0 && (ends(".mozilla.org") || ends(".mozilla.net") || ends(".mozaws.net"));
        g_uri_unref(u);
    }
    return ok;
}
static bool looks_like_xpi(const std::string &uri) {
    std::string path = uri.substr(0, uri.find_first_of("?#"));
    return path.size() > 4 && g_ascii_strcasecmp(path.c_str() + path.size() - 4, ".xpi") == 0;
}

// Tell the AMO page what happened, so its button shows the right state.
static void amo_event(WebKitWebView *view, int install_id, const char *event) {
    if (!view || install_id < 0) return;
    char *js = g_strdup_printf("window.__reedAmoEvent && window.__reedAmoEvent(%d,'%s');", install_id, event);
    webkit_web_view_evaluate_javascript(view, js, -1, nullptr, nullptr, nullptr, nullptr, nullptr);
    g_free(js);
}

struct InstallJob {
    Browser *browser; GObject *view_ref; std::string source; int install_id; std::string temp; bool ok{false}; std::string error; bool local{false};
};
static void install_job_free(InstallJob *j) { if (j->view_ref) g_object_unref(j->view_ref); delete j; }

static void install_download_thread(GTask *task, gpointer, gpointer data, GCancellable *) {
    auto *j = static_cast<InstallJob *>(data);
    j->ok = ExtensionManager::fetch_package(j->source, j->temp, &j->error);
    g_task_return_boolean(task, TRUE);
}
static void install_download_done(GObject *, GAsyncResult *, gpointer data) {
    auto *j = static_cast<InstallJob *>(data);
    Browser *b = j->browser;
    WebKitWebView *view = j->view_ref ? WEBKIT_WEB_VIEW(j->view_ref) : nullptr;
    if (!j->ok) {
        amo_event(view, j->install_id, "onDownloadFailed");
        set_status(b, "Download failed.");
        extension_message(b, "Could not download extension", j->error);
        install_job_free(j); return;
    }
    amo_event(view, j->install_id, "onDownloadEnded");
    std::string perm_summary, perm_err;
    if (!b->ext || !b->ext->inspect(j->temp, &perm_summary, &perm_err)) {
        extension_message(b, "Not a valid extension", perm_err.empty() ? "The package could not be read." : perm_err);
        if (!j->local) { std::error_code ec; std::filesystem::remove(j->temp, ec); }
        install_job_free(j); return;
    }
    // Consent dialog: show what it asks for before installing.
    std::string summary;
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window)); gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_title(GTK_WINDOW(win), "Add extension to ReedBrowser?"); gtk_window_set_default_size(GTK_WINDOW(win), 540, 440);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 18); gtk_widget_set_margin_end(box, 18); gtk_widget_set_margin_top(box, 18); gtk_widget_set_margin_bottom(box, 18);
    std::string text = "Source: " + j->source + "\n\nThis extension asks for:\n\n" + perm_summary + "\nOnly add extensions you trust.";
    GtkWidget *label = gtk_label_new(text.c_str()); gtk_label_set_wrap(GTK_LABEL(label), TRUE); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8); gtk_widget_set_halign(row, GTK_ALIGN_END);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel"); GtkWidget *add = gtk_button_new_with_label("Add extension"); gtk_widget_add_css_class(add, "suggested-action");
    GtkWidget *sc = gtk_scrolled_window_new(); gtk_widget_set_vexpand(sc, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), label);
    gtk_box_append(GTK_BOX(row), cancel); gtk_box_append(GTK_BOX(row), add); gtk_box_append(GTK_BOX(box), sc); gtk_box_append(GTK_BOX(box), row);
    g_object_set_data(G_OBJECT(add), "win", win); g_object_set_data(G_OBJECT(cancel), "win", win);
    g_signal_connect_data(add, "clicked", G_CALLBACK(+[](GtkButton *, gpointer p) {
        auto *job = static_cast<InstallJob *>(p);
        WebKitWebView *v = job->view_ref ? WEBKIT_WEB_VIEW(job->view_ref) : nullptr;
        amo_event(v, job->install_id, "onInstallStarted");
        std::string msg; bool ok = job->browser->ext && job->browser->ext->install(job->temp, true, &msg);
        if (ok) job->browser->ext->start_new();
        amo_event(v, job->install_id, ok ? "onInstallEnded" : "onInstallFailed");
        set_status(job->browser, ok ? "Extension installed." : "Extension install failed.");
        extension_message(job->browser, ok ? "Extension added" : "Installation failed", ok ? msg + "\n\nReload open tabs so the extension can run on them." : msg);
    }), j, nullptr, GConnectFlags(0));
    // Whatever button is pressed, the dialog closes and the job (and temp file) is released when it is destroyed.
    g_signal_connect_swapped(add, "clicked", G_CALLBACK(gtk_window_destroy), win);
    g_signal_connect_data(cancel, "clicked", G_CALLBACK(+[](GtkButton *, gpointer p) {
        auto *job = static_cast<InstallJob *>(p);
        amo_event(job->view_ref ? WEBKIT_WEB_VIEW(job->view_ref) : nullptr, job->install_id, "onInstallCancelled");
        set_status(job->browser, "Extension install cancelled.");
    }), j, nullptr, GConnectFlags(0));
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), win);
    g_signal_connect_data(win, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer p) {
        auto *job = static_cast<InstallJob *>(p);
        if (!job->local) { std::error_code ec; std::filesystem::remove(job->temp, ec); }
        install_job_free(job);
    }), j, nullptr, GConnectFlags(0));
    gtk_window_set_child(GTK_WINDOW(win), box); gtk_window_present(GTK_WINDOW(win));
    amo_event(view, j->install_id, "onInstallStarted");
}

static void start_extension_install(Browser *b, WebKitWebView *origin, const std::string &source, int install_id) {
    if (!b->ext) { extension_message(b, "Extensions unavailable", "The extension runtime is not running."); return; }
    auto *j = new InstallJob{b, origin ? G_OBJECT(g_object_ref(origin)) : nullptr, source, install_id, "", false, "", false};
    if (std::filesystem::exists(source)) {  // a local XPI/ZIP/folder: nothing to download
        j->temp = source; j->local = true; j->ok = true;
        install_download_done(nullptr, nullptr, j);
        return;
    }
    j->temp = b->data_dir + "/web-install-" + std::to_string(g_get_monotonic_time()) + ".xpi";
    set_status(b, "Downloading extension…");
    amo_event(origin, install_id, "onDownloadStarted");
    GTask *task = g_task_new(nullptr, nullptr, install_download_done, j);
    g_task_set_task_data(task, j, nullptr);
    g_task_run_in_thread(task, install_download_thread);
    g_object_unref(task);
}

// JS injected on addons.mozilla.org: presents the page with the Firefox install API
// (navigator.mozAddonManager) and adds an "Install in ReedBrowser" button as a fallback.
static const char *amo_shim_js = R"JS((function(){
if (window.__reedAmoShim) return; window.__reedAmoShim = true;
function post(m){ try { window.webkit.messageHandlers.reedAmo.postMessage(JSON.stringify(m)); } catch(e){} }
var installs = {}, nextId = 1, mgrListeners = {};
function Install(opts){ this.id = nextId++; this.url = opts.url; this.state = 'STATE_AVAILABLE'; this.error = null; this.maxProgress = -1; this.progress = 0; this._l = {}; installs[this.id] = this; }
Install.prototype.addEventListener = function(t, f){ (this._l[t] = this._l[t] || []).push(f); };
Install.prototype.removeEventListener = function(t, f){ var a = this._l[t] || []; var i = a.indexOf(f); if (i >= 0) a.splice(i, 1); };
Install.prototype.install = function(){ var self = this; return new Promise(function(res, rej){ self._done = {res: res, rej: rej}; post({type: 'install', id: self.id, url: self.url}); }); };
Install.prototype.cancel = function(){ return Promise.resolve(); };
window.__reedAmoEvent = function(id, name){
  var i = installs[id]; if (!i) return;
  if (name === 'onDownloadStarted') i.state = 'STATE_DOWNLOADING';
  else if (name === 'onDownloadEnded') i.state = 'STATE_DOWNLOADED';
  else if (name === 'onInstallStarted') i.state = 'STATE_INSTALLING';
  else if (name === 'onInstallEnded') i.state = 'STATE_INSTALLED';
  else if (name === 'onInstallCancelled') i.state = 'STATE_CANCELLED';
  else { i.state = 'STATE_FAILED'; i.error = name; }
  var ev = {type: name, id: id, state: i.state, error: i.error};
  (i._l[name] || []).slice().forEach(function(f){ try { f.call(i, ev); } catch(e){} });
  if (i._done) {
    if (name === 'onInstallEnded') i._done.res(); else if (name === 'onInstallCancelled' || /Failed/.test(name)) i._done.rej(new Error(name));
  }
};
var mgr = {
  permissionPromptsEnabled: true, abuseReportPanelEnabled: false,
  createInstall: function(opts){ return Promise.resolve(new Install(opts || {})); },
  getAddonByID: function(){ return Promise.resolve(null); },
  addEventListener: function(t, f){ (mgrListeners[t] = mgrListeners[t] || []).push(f); },
  removeEventListener: function(){}
};
try { Object.defineProperty(navigator, 'mozAddonManager', {value: mgr, configurable: true}); } catch(e){}
// Fallback button on add-on pages, in case the site still shows "Download Firefox".
function slug(){ var m = location.pathname.match(/\/addon\/([^\/]+)/); return m ? decodeURIComponent(m[1]) : null; }
function ensureButton(){
  var s = slug(); var b = document.getElementById('reedbrowser-install');
  if (!s) { if (b) b.remove(); return; }
  if (b) { b.dataset.slug = s; return; }
  if (!document.body) return;
  b = document.createElement('button'); b.id = 'reedbrowser-install'; b.dataset.slug = s; b.textContent = 'Install in ReedBrowser';
  b.setAttribute('style', 'position:fixed;right:18px;bottom:18px;z-index:2147483647;padding:12px 18px;border:0;border-radius:10px;background:#0060df;color:#fff;font:600 15px system-ui,sans-serif;box-shadow:0 4px 14px rgba(0,0,0,.35);cursor:pointer');
  b.onclick = function(){ post({type: 'slug', slug: b.dataset.slug}); };
  document.body.appendChild(b);
}
setInterval(ensureButton, 700);
})();)JS";

static void on_amo_message(WebKitUserContentManager *, JSCValue *value, gpointer data) {
    auto *view = WEBKIT_WEB_VIEW(data);
    Browser *b = static_cast<Browser *>(g_object_get_data(G_OBJECT(view), "reed-browser"));
    const char *page = webkit_web_view_get_uri(view);
    if (!b || !page || !host_is(page, "addons.mozilla.org") || !jsc_value_is_string(value)) return;  // only the real AMO site may ask
    char *raw = jsc_value_to_string(value);
    JsonParser *p = json_parser_new();
    if (raw && json_parser_load_from_data(p, raw, -1, nullptr)) {
        JsonObject *o = json_node_get_object(json_parser_get_root(p));
        std::string type = json_object_get_string_member_with_default(o, "type", "");
        if (type == "install") {
            std::string url = json_object_get_string_member_with_default(o, "url", "");
            int id = static_cast<int>(json_object_get_int_member_with_default(o, "id", -1));
            if (is_trusted_install_host(url)) start_extension_install(b, view, url, id);
            else amo_event(view, id, "onInstallFailed");
        } else if (type == "slug") {
            std::string slug = json_object_get_string_member_with_default(o, "slug", "");
            if (!slug.empty() && slug.size() < 200) start_extension_install(b, view, "amo:" + slug, -1);
        }
    }
    g_object_unref(p); g_free(raw);
}

static void attach_amo_support(Browser *b, WebKitWebView *view, WebKitUserContentManager *ucm) {
    g_object_set_data(G_OBJECT(view), "reed-browser", b);
    if (!webkit_user_content_manager_register_script_message_handler(ucm, "reedAmo", nullptr)) return;
    g_signal_connect(ucm, "script-message-received::reedAmo", G_CALLBACK(on_amo_message), view);
    const char *allow[] = {"https://addons.mozilla.org/*", nullptr};
    WebKitUserScript *us = webkit_user_script_new(amo_shim_js, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, allow, nullptr);
    webkit_user_content_manager_add_script(ucm, us);
    webkit_user_script_unref(us);
}

struct ReedAction { Browser *browser; int tab_id; std::string action; long long id; std::string xpi; };
static gboolean run_reed_action(gpointer data) {
    std::unique_ptr<ReedAction> a(static_cast<ReedAction *>(data));
    Browser *b = a->browser;
    if (b->shutting_down) return G_SOURCE_REMOVE;
    if (a->action == "remove") { b->store.delete_bookmark(a->id); set_status(b, "Bookmark removed."); bookmarks_changed(b); }
    else if (a->action == "edit") show_bookmark_editor(b, a->id);
    else if (a->action == "manage") show_bookmark_manager(b);
    else if (a->action == "import") show_import_wizard(b);
    else if (a->action == "xpi") start_extension_install(b, nullptr, a->xpi, -1);
    return G_SOURCE_REMOVE;
}
static void queue_reed_action(Browser *b, const std::string &action, long long id, const std::string &xpi = "") {
    g_idle_add(run_reed_action, new ReedAction{b, 0, action, id, xpi});
}

// reed://<action>[/<id>]?t=<token> from the new-tab page.
static void handle_reed_uri(Browser *b, WebKitWebView *view, const std::string &uri) {
    if (uri == "reed://tls-accept?t=" + b->home_token) {  // from our certificate warning page
        for (auto &t : b->tabs) if (t->view == view && t->tls_cert && !t->tls_host.empty()) {
            webkit_network_session_allow_tls_certificate_for_host(t->session, t->tls_cert, t->tls_host.c_str());
            std::string target = t->tls_uri;
            g_object_unref(t->tls_cert); t->tls_cert = nullptr;
            webkit_web_view_load_uri(view, target.c_str());
        }
        return;
    }
    Tab *tab = nullptr;
    for (auto &t : b->tabs) if (t->view == view) tab = t.get();
    if (!tab) return;
    if (tab->error_page) {  // buttons on our error pages
        if (uri == "reed://retry?t=" + b->home_token) webkit_web_view_load_uri(view, tab->uri.c_str());
        else if (uri == "reed://back?t=" + b->home_token) { if (webkit_web_view_can_go_back(view)) webkit_web_view_go_back(view); else load_home(tab); }
        return;
    }
    if (!shows_home(tab)) return;  // only our own local page
    if (starts_with(uri, "reed://search?")) {  // the search box: same rules as the address bar, so addresses open directly
        GHashTable *form = g_uri_parse_params(uri.c_str() + strlen("reed://search?"), -1, "&", G_URI_PARAMS_WWW_FORM, nullptr);
        const char *token = form ? static_cast<const char *>(g_hash_table_lookup(form, "t")) : nullptr;
        const char *text = form ? static_cast<const char *>(g_hash_table_lookup(form, "q")) : nullptr;
        const std::string target = token && text && b->home_token == token ? normalize_input(text) : "";
        if (form) g_hash_table_unref(form);
        if (!target.empty()) webkit_web_view_load_uri(view, target.c_str());
        return;
    }
    auto q = uri.find("?t=");
    if (q == std::string::npos || uri.substr(q + 3) != b->home_token) return;
    std::string path = uri.substr(7, q - 7), action = path.substr(0, path.find('/'));
    long long id = 0;
    if (path.find('/') != std::string::npos) id = std::atoll(path.c_str() + path.find('/') + 1);
    if ((action == "remove" || action == "edit") && id <= 0) return;
    if (action == "remove" || action == "edit" || action == "manage" || action == "import") queue_reed_action(b, action, id);
}

static void set_site_user_agent(WebKitWebView *view, const std::string &uri) {
    // addons.mozilla.org only shows "Add to Firefox" to browsers that identify as Firefox.
    const char *ff = urlutil::firefox_user_agent();
    WebKitSettings *st = webkit_web_view_get_settings(view);
    bool amo = host_is(uri, "addons.mozilla.org");
    const char *current = webkit_settings_get_user_agent(st);
    bool has = current && g_strcmp0(current, ff) == 0;
    if (amo && !has) webkit_settings_set_user_agent(st, ff);
    else if (!amo && has && !uri.empty() && uri.rfind("http", 0) == 0) webkit_settings_set_user_agent(st, nullptr);
}

// mailto:, tel:, magnet: ... belong to other programs. Ask first: such a link starts a program with text chosen by the site.
static bool open_external(Browser *b, const std::string &uri, bool user_gesture) {
    static const std::set<std::string> ours = {"http", "https", "file", "about", "data", "blob", "javascript", "moz-extension", "ws", "wss",
                                               "ftp", "resource", "webkit", "webkit-pdfjs-viewer", "view-source"};
    char *raw = g_uri_parse_scheme(uri.c_str());
    if (!raw) return false;
    char *low = g_ascii_strdown(raw, -1);
    const std::string scheme = low;
    g_free(raw); g_free(low);
    if (ours.count(scheme)) return false;
    if (!user_gesture) { set_status(b, "Blocked: the page tried to open another program (" + scheme + ")."); return true; }
    GAppInfo *app = g_app_info_get_default_for_uri_scheme(scheme.c_str());
    if (!app) { set_status(b, "No program is set up for “" + scheme + ":” links."); return true; }
    const std::string name = g_app_info_get_display_name(app);
    g_object_unref(app);
    char *valid = g_utf8_make_valid(uri.c_str(), -1);
    char *shown = g_utf8_strlen(valid, -1) > 200 ? g_utf8_substring(valid, 0, 200) : g_strdup(valid);
    ask_user(b, "Open another program?", "This link opens in " + name + ":\n\n" + shown, [b, uri](bool yes) {
        GError *e = nullptr;
        if (yes && !g_app_info_launch_default_for_uri(uri.c_str(), nullptr, &e)) set_status(b, std::string("Could not open the link: ") + (e ? e->message : "unknown error"));
        g_clear_error(&e);
    }, "Open", "Cancel");
    g_free(valid); g_free(shown);
    return true;
}

static gboolean on_decide_policy(WebKitWebView *view, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type, gpointer data) {
    Tab *tab = static_cast<Tab *>(data);
    Browser *b = tab->browser;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION || type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        WebKitNavigationAction *na = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        WebKitURIRequest *req = webkit_navigation_action_get_request(na);
        const char *u = req ? webkit_uri_request_get_uri(req) : nullptr;
        if (!u) return FALSE;
        std::string uri = u;
        const bool main_nav = type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && webkit_navigation_action_get_frame_name(na) == nullptr;
        if (uri.rfind("reed://", 0) == 0) {
            // The new-tab page may load when we asked for it, or on back/forward/reload. A website cannot send a tab there.
            WebKitNavigationType nt = webkit_navigation_action_get_navigation_type(na);
            if (main_nav && is_home_uri(u) && (tab->home_nav || nt == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD || nt == WEBKIT_NAVIGATION_TYPE_RELOAD)) {
                tab->home_nav = tab->error_pending = false;
                webkit_policy_decision_use(decision);
                return TRUE;
            }
            if (main_nav && uri == kSourceBase && !tab->source_of.empty() && nt == WEBKIT_NAVIGATION_TYPE_OTHER) {  // view_source()
                webkit_policy_decision_use(decision);
                return TRUE;
            }
            webkit_policy_decision_ignore(decision);
            handle_reed_uri(b, view, uri);
            return TRUE;
        }
        if (open_external(b, uri, webkit_navigation_action_is_user_gesture(na))) { webkit_policy_decision_ignore(decision); return TRUE; }
        if (main_nav) {
            tab->home_nav = tab->error_pending = false;
            // a newer choice in this tab replaces a page that is still waiting for the filter lists
            auto &held = b->held_loads;
            held.erase(std::remove_if(held.begin(), held.end(), [tab](const auto &h) { return h.first == tab->id; }), held.end());
        }
        if (!b->lists_ready && b->filters && type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION &&
            webkit_navigation_action_get_frame_name(na) == nullptr &&
            (uri.rfind("http://", 0) == 0 || uri.rfind("https://", 0) == 0) &&
            g_strcmp0(webkit_uri_request_get_http_method(req), "POST") != 0) {
            webkit_policy_decision_ignore(decision);  // replayed by release_held_loads()
            b->held_loads.emplace_back(tab->id, uri);
            return TRUE;
        }
        if (!tab->private_mode && looks_like_xpi(uri) && uri.rfind("https://", 0) == 0) {
            webkit_policy_decision_ignore(decision); queue_reed_action(b, "xpi", 0, uri); return TRUE;
        }
        // Middle-click or Ctrl+click on a link opens it in a background tab (same rule as Epiphany's
        // decide_navigation_policy in embed/ephy-web-view.c). Shift+click opens a foreground tab.
        if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION &&
            webkit_navigation_action_get_navigation_type(na) == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED) {
            guint button = webkit_navigation_action_get_mouse_button(na);
            guint mods = webkit_navigation_action_get_modifiers(na);
            bool ctrl = (mods & GDK_CONTROL_MASK) != 0, shift = (mods & GDK_SHIFT_MASK) != 0;
            if (button == 2 || (button == 1 && (ctrl || shift))) {
                webkit_policy_decision_ignore(decision);
                create_tab(b, tab->private_mode, uri, !shift || ctrl);
                return TRUE;
            }
        }
        set_site_user_agent(view, uri);
        if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && webkit_navigation_action_get_frame_name(na) == nullptr) {
            // main-frame navigation: (de)activate the lists for the destination site before it loads
            bool had = !tab->list_filters.empty(), want = b->filters && !blocking_off(b, tab, host_of(uri));
            if (had != want || (want && !had)) apply_lists(b, tab, host_of(uri));
        }
    } else if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE && !tab->private_mode) {
        WebKitResponsePolicyDecision *rd = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        WebKitURIResponse *resp = webkit_response_policy_decision_get_response(rd);
        const char *mime = webkit_uri_response_get_mime_type(resp);
        const char *u = webkit_uri_response_get_uri(resp);
        if (mime && u && g_strcmp0(mime, "application/x-xpinstall") == 0 && g_str_has_prefix(u, "https://")) {
            webkit_policy_decision_ignore(decision); queue_reed_action(b, "xpi", 0, u); return TRUE;
        }
    }
    return FALSE;
}

// ======================================================================= extension toolbar, popups, options, manager
struct ExtBtnCtx { Browser *browser; std::string uuid; };

static void ext_popover_show(GtkPopover *pop, gpointer d) {
    auto *c = static_cast<ExtBtnCtx *>(d);
    if (!c->browser->ext) return;
    WebKitWebView *v = c->browser->ext->create_popup(c->uuid);
    if (!v) return;
    // Sized to its content like Firefox (max 800x600). Start small so scrollHeight reflects the content, then
    // measure a few times while single-page popups (Proton Pass, Bitwarden, uBlock) render.
    gtk_widget_set_size_request(GTK_WIDGET(v), 320, 120);
    gtk_popover_set_child(pop, GTK_WIDGET(v));
    g_signal_connect(v, "load-changed", G_CALLBACK(+[](WebKitWebView *view, WebKitLoadEvent ev, gpointer) {
        if (ev != WEBKIT_LOAD_FINISHED) return;
        for (guint delay : {0u, 150u, 500u, 1200u, 2500u}) {
            g_timeout_add_full(G_PRIORITY_DEFAULT, delay, +[](gpointer p) -> gboolean {
                auto *wv = WEBKIT_WEB_VIEW(p);
                if (!gtk_widget_get_parent(GTK_WIDGET(wv))) return G_SOURCE_REMOVE;  // popup already closed
                static const char *kMeasure =
                    "const de = document.documentElement, b = document.body;"
                    "const old = de.style.width; de.style.width = 'max-content';"
                    "const w = Math.max(de.getBoundingClientRect().width, b ? b.scrollWidth : 0);"
                    "de.style.width = old;"
                    "const h = Math.max(de.scrollHeight, b ? b.scrollHeight : 0, b ? b.getBoundingClientRect().height : 0);"
                    "[Math.ceil(w), Math.ceil(h)].join(',')";
                webkit_web_view_evaluate_javascript(wv, kMeasure, -1, nullptr, nullptr, nullptr, +[](GObject *src, GAsyncResult *res, gpointer) {
                    JSCValue *val = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(src), res, nullptr);
                    if (!val) return;
                    char *str = jsc_value_to_string(val);
                    int w = 0, h = 0;
                    if (str && sscanf(str, "%d,%d", &w, &h) == 2 && w > 0 && h > 0) {
                        int cw = 0, ch = 0;
                        gtk_widget_get_size_request(GTK_WIDGET(src), &cw, &ch);
                        w = std::clamp(w, 200, 800); h = std::clamp(h, 60, 600);
                        if (w > cw || h > ch) gtk_widget_set_size_request(GTK_WIDGET(src), std::max(w, cw), std::max(h, ch));
                    }
                    g_free(str);
                    g_object_unref(val);
                }, nullptr);
                return G_SOURCE_REMOVE;
            }, g_object_ref(view), g_object_unref);
        }
    }), nullptr);
}
static void ext_popover_closed(GtkPopover *pop, gpointer) { gtk_popover_set_child(pop, nullptr); }  // destroys the popup page

static void refresh_extension_buttons(Browser *b) {
    if (!b->ext_box || !b->ext) return;
    auto actions = b->ext->actions();
    std::string sig;
    for (auto &a : actions) sig += a.uuid + "|" + a.icon_path + "|" + (a.popup.empty() ? "0" : "1") + ";";
    const char *old = static_cast<const char *>(g_object_get_data(G_OBJECT(b->ext_box), "sig"));
    if (!old || sig != old) {
        while (GtkWidget *c = gtk_widget_get_first_child(b->ext_box)) gtk_box_remove(GTK_BOX(b->ext_box), c);
        for (auto &a : actions) {
            GtkWidget *btn;
            GtkWidget *img = a.icon_path.empty() ? nullptr : gtk_image_new_from_file(a.icon_path.c_str());
            if (img) gtk_image_set_pixel_size(GTK_IMAGE(img), 18);
            if (!a.popup.empty()) {
                btn = gtk_menu_button_new();
                if (img) gtk_menu_button_set_child(GTK_MENU_BUTTON(btn), img); else gtk_menu_button_set_label(GTK_MENU_BUTTON(btn), a.name.substr(0, 1).c_str());
                GtkWidget *pop = gtk_popover_new();
                gtk_menu_button_set_popover(GTK_MENU_BUTTON(btn), pop);
                g_signal_connect_data(pop, "show", G_CALLBACK(ext_popover_show), new ExtBtnCtx{b, a.uuid}, +[](gpointer p, GClosure *) { delete static_cast<ExtBtnCtx *>(p); }, GConnectFlags(0));
                g_signal_connect(pop, "closed", G_CALLBACK(ext_popover_closed), nullptr);
            } else {
                btn = gtk_button_new();
                if (img) gtk_button_set_child(GTK_BUTTON(btn), img); else gtk_button_set_label(GTK_BUTTON(btn), a.name.substr(0, 1).c_str());
                g_signal_connect_data(btn, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
                    auto *c = static_cast<ExtBtnCtx *>(d);
                    Tab *t = active_tab(c->browser);
                    if (t && c->browser->ext) c->browser->ext->action_clicked(c->uuid, t->id);
                }), new ExtBtnCtx{b, a.uuid}, +[](gpointer p, GClosure *) { delete static_cast<ExtBtnCtx *>(p); }, GConnectFlags(0));
            }
            gtk_widget_add_css_class(btn, "flat");
            GtkWidget *overlay = gtk_overlay_new();
            gtk_overlay_set_child(GTK_OVERLAY(overlay), btn);
            GtkWidget *badge = gtk_label_new("");
            gtk_widget_add_css_class(badge, "ext-badge");
            gtk_widget_set_halign(badge, GTK_ALIGN_END); gtk_widget_set_valign(badge, GTK_ALIGN_END);
            gtk_widget_set_can_target(badge, FALSE); gtk_widget_set_visible(badge, FALSE);
            gtk_overlay_add_overlay(GTK_OVERLAY(overlay), badge);
            g_object_set_data_full(G_OBJECT(overlay), "uuid", g_strdup(a.uuid.c_str()), g_free);
            g_object_set_data(G_OBJECT(overlay), "badge", badge);
            g_object_set_data(G_OBJECT(overlay), "button", btn);
            gtk_box_append(GTK_BOX(b->ext_box), overlay);
        }
        g_object_set_data_full(G_OBJECT(b->ext_box), "sig", g_strdup(sig.c_str()), g_free);
    }
    // cheap in-place update: titles and badges (colours go into one shared stylesheet)
    std::string badge_css = ".ext-badge{background:#d9363e;color:white;border-radius:8px;padding:0 4px;font-size:9px;font-weight:700;}";
    for (GtkWidget *w = gtk_widget_get_first_child(b->ext_box); w; w = gtk_widget_get_next_sibling(w)) {
        const char *uuid = static_cast<const char *>(g_object_get_data(G_OBJECT(w), "uuid"));
        for (auto &a : actions) if (uuid && a.uuid == uuid) {
            auto *badge = static_cast<GtkWidget *>(g_object_get_data(G_OBJECT(w), "badge"));
            auto *btn = static_cast<GtkWidget *>(g_object_get_data(G_OBJECT(w), "button"));
            gtk_widget_set_tooltip_text(btn, a.title.c_str());
            gtk_label_set_text(GTK_LABEL(badge), a.badge.c_str());
            gtk_widget_set_visible(badge, !a.badge.empty());
            std::string color = a.badge_color;
            bool hex_ok = color.size() >= 4 && color.size() <= 9 && color[0] == '#' &&
                          std::all_of(color.begin() + 1, color.end(), [](unsigned char ch) { return std::isxdigit(ch) != 0; });
            std::string name = "extbadge-" + a.uuid;
            gtk_widget_set_name(badge, name.c_str());
            badge_css += "#" + name + "{background:" + (hex_ok ? color : std::string("#d9363e")) + ";}";
        }
    }
    static GtkCssProvider *badge_provider = nullptr;
    if (!badge_provider) {
        badge_provider = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(badge_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 3);
    }
    gtk_css_provider_load_from_string(badge_provider, badge_css.c_str());
    gtk_widget_set_visible(b->ext_box, !actions.empty());
}

static void open_extension_options(Browser *b, const std::string &uuid) {
    if (!b->ext) return;
    WebKitWebView *v = b->ext->create_options(uuid);
    if (!v) { set_status(b, "This extension has no options page."); return; }
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_title(GTK_WINDOW(win), "Extension options"); gtk_window_set_default_size(GTK_WINDOW(win), 820, 640);
    gtk_window_set_child(GTK_WINDOW(win), GTK_WIDGET(v));
    gtk_window_present(GTK_WINDOW(win));
}

struct ExtRowCtx { Browser *browser; std::string uuid; };
static void show_extension_manager(Browser *b);
static void ext_manager_populate(Browser *b, GtkWidget *list) {
    while (GtkWidget *c = gtk_widget_get_first_child(list)) gtk_box_remove(GTK_BOX(list), c);
    if (!b->ext) return;
    auto items = b->ext->list();
    if (items.empty()) {
        GtkWidget *l = gtk_label_new("No extensions installed yet. Open addons.mozilla.org and use “Add to Firefox”, or “Install in ReedBrowser”.");
        gtk_label_set_wrap(GTK_LABEL(l), TRUE); gtk_widget_set_halign(l, GTK_ALIGN_START); gtk_box_append(GTK_BOX(list), l); return;
    }
    for (auto &it : items) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *label = gtk_label_new((it.name + "  " + it.version).c_str()); gtk_widget_set_hexpand(label, TRUE); gtk_widget_set_halign(label, GTK_ALIGN_START);
        GtkWidget *sw = gtk_switch_new(); gtk_switch_set_active(GTK_SWITCH(sw), it.enabled); gtk_widget_set_valign(sw, GTK_ALIGN_CENTER); gtk_widget_set_tooltip_text(sw, "Enabled (turning it off stops the extension immediately)");
        GtkWidget *opt = gtk_button_new_with_label("Options"); gtk_widget_set_sensitive(opt, it.has_options);
        GtkWidget *rm = gtk_button_new_with_label("Remove");
        g_signal_connect_data(sw, "state-set", G_CALLBACK(+[](GtkSwitch *, gboolean st, gpointer d) -> gboolean {
            auto *c = static_cast<ExtRowCtx *>(d); c->browser->ext->set_enabled(c->uuid, st); return FALSE;
        }), new ExtRowCtx{b, it.uuid}, +[](gpointer p, GClosure *) { delete static_cast<ExtRowCtx *>(p); }, GConnectFlags(0));
        g_signal_connect_data(opt, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { auto *c = static_cast<ExtRowCtx *>(d); open_extension_options(c->browser, c->uuid); }),
            new ExtRowCtx{b, it.uuid}, +[](gpointer p, GClosure *) { delete static_cast<ExtRowCtx *>(p); }, GConnectFlags(0));
        g_object_set_data(G_OBJECT(rm), "list", list);
        g_signal_connect_data(rm, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer d) {
            auto *c = static_cast<ExtRowCtx *>(d);
            std::string msg; bool ok = c->browser->ext->remove(c->uuid, &msg);
            set_status(c->browser, ok ? "Extension removed." : "Could not remove extension.");
            ext_manager_populate(c->browser, GTK_WIDGET(g_object_get_data(G_OBJECT(bt), "list")));
            refresh_extension_buttons(c->browser);
        }), new ExtRowCtx{b, it.uuid}, +[](gpointer p, GClosure *) { delete static_cast<ExtRowCtx *>(p); }, GConnectFlags(0));
        for (GtkWidget *w : {label, sw, opt, rm}) gtk_box_append(GTK_BOX(row), w);
        gtk_box_append(GTK_BOX(list), row);
    }
}
static void show_extension_manager(Browser *b) {
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_title(GTK_WINDOW(win), "Extensions"); gtk_window_set_default_size(GTK_WINDOW(win), 560, 420);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(root, 16); gtk_widget_set_margin_end(root, 16); gtk_widget_set_margin_top(root, 16); gtk_widget_set_margin_bottom(root, 16);
    GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    GtkWidget *hint = gtk_label_new("Find extensions at addons.mozilla.org. uBlock Origin Lite (MV3) and Proton Pass are the supported targets.");
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE); gtk_widget_set_halign(hint, GTK_ALIGN_START); gtk_widget_add_css_class(hint, "dim-label");
    GtkWidget *browse = gtk_button_new_with_label("Browse Firefox Add-ons"); gtk_widget_set_halign(browse, GTK_ALIGN_START);
    g_signal_connect_data(browse, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { create_tab(static_cast<Browser *>(d), false, "https://addons.mozilla.org/", false); }), b, nullptr, GConnectFlags(0));
    gtk_box_append(GTK_BOX(root), scroll); gtk_box_append(GTK_BOX(root), hint); gtk_box_append(GTK_BOX(root), browse);
    gtk_window_set_child(GTK_WINDOW(win), root);
    ext_manager_populate(b, list);
    gtk_window_present(GTK_WINDOW(win));
}

// ======================================================================= bookmarks bar, downloads window, reopen tab
static void reopen_closed_tab(Browser *b) {
    if (b->closed_uris.empty()) { set_status(b, "No recently closed tabs."); return; }
    std::string uri = b->closed_uris.back(); b->closed_uris.pop_back();
    create_tab(b, false, uri, false);
}

static void bar_open(GtkButton *bt, gpointer d) {
    Browser *b = static_cast<Browser *>(d);
    const char *uri = static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "uri"));
    if (!uri) return;
    if (Tab *t = active_tab(b)) webkit_web_view_load_uri(t->view, uri);
}

static void rebuild_bookmark_bar(Browser *b) {
    if (!b->bookmark_bar) return;
    GtkWidget *row = static_cast<GtkWidget *>(g_object_get_data(G_OBJECT(b->bookmark_bar), "row"));
    while (GtkWidget *c = gtk_widget_get_first_child(row)) gtk_box_remove(GTK_BOX(row), c);
    auto all = b->store.bookmarks_full();
    auto in_bar = [](const std::string &f) {
        return f == "Bookmarks bar" || f == "Bookmarks Toolbar" || f.rfind("Bookmarks bar / ", 0) == 0 || f.rfind("Bookmarks Toolbar / ", 0) == 0;
    };
    std::vector<Bookmark> shown;
    for (auto &x : all) if (in_bar(x.folder)) shown.push_back(x);
    if (shown.empty()) for (auto &x : all) if (x.folder.empty()) shown.push_back(x);  // no toolbar folder: use unfiled ones
    int n = 0;
    for (auto &x : shown) {
        if (++n > 30) break;
        std::string label = x.title.empty() ? x.uri : x.title;
        GtkWidget *btn = gtk_button_new_with_label(label.c_str());
        gtk_label_set_ellipsize(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(btn))), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(btn))), 22);
        gtk_widget_add_css_class(btn, "flat"); gtk_widget_set_tooltip_text(btn, x.uri.c_str());
        g_object_set_data_full(G_OBJECT(btn), "uri", g_strdup(x.uri.c_str()), g_free);
        g_signal_connect(btn, "clicked", G_CALLBACK(bar_open), b);
        gtk_box_append(GTK_BOX(row), btn);
    }
    GtkWidget *more = gtk_button_new_with_label("All bookmarks »");
    gtk_widget_add_css_class(more, "flat");
    g_signal_connect_swapped(more, "clicked", G_CALLBACK(+[](gpointer d) { show_bookmark_manager(static_cast<Browser *>(d)); }), b);
    gtk_box_append(GTK_BOX(row), more);
    GtkWidget *hide = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(hide, "flat"); gtk_widget_set_hexpand(hide, TRUE); gtk_widget_set_halign(hide, GTK_ALIGN_END);
    gtk_widget_set_tooltip_text(hide, "Hide bookmarks bar (Ctrl+Shift+B)");
    g_signal_connect_swapped(hide, "clicked", G_CALLBACK(+[](gpointer d) { toggle_bookmark_bar(static_cast<Browser *>(d)); }), b);
    gtk_box_append(GTK_BOX(row), hide);
    std::string pref = b->store.meta("bookmark_bar");
    gtk_widget_set_visible(b->bookmark_bar, pref == "1");  // hidden unless the user turned it on
}

static void toggle_site_blocking(Browser *b) {
    Tab *tab = active_tab(b);
    if (!tab || !b->filters) return;
    const char *u = webkit_web_view_get_uri(tab->view);
    std::string host = host_of(u ? u : "");
    if (host.empty()) { set_status(b, "Open a website first."); return; }
    bool off = !blocking_off(b, tab, host);
    if (!tab->private_mode) b->filters->set_blocking_off(host, off);
    else if (off) b->private_blocking_off.insert(host);  // a private tab must not leave the site's name on disk
    else { b->private_blocking_off.erase(host); if (b->filters->blocking_off(host)) b->filters->set_blocking_off(host, false); }
    apply_lists(b, tab, host);
    webkit_web_view_reload(tab->view);
    set_status(b, off ? "Ad blocking is OFF for " + host : "Ad blocking is ON for " + host);
}

static void toggle_bookmark_bar(Browser *b) {
    bool now = gtk_widget_get_visible(b->bookmark_bar);
    b->store.set_meta("bookmark_bar", now ? "0" : "1");
    rebuild_bookmark_bar(b);
    set_status(b, now ? "Bookmarks bar hidden." : "Bookmarks bar shown.");
}

static std::string download_progress_text(WebKitDownload *d) {
    char *got = g_format_size(webkit_download_get_received_data_length(d));
    WebKitURIResponse *r = webkit_download_get_response(d);
    const guint64 total = r ? webkit_uri_response_get_content_length(r) : 0;
    char *all = total ? g_format_size(total) : nullptr;
    std::string out = all ? std::string(got) + " of " + all : got;
    g_free(got); g_free(all);
    return out;
}
static void downloads_tick(Browser *b) {
    for (GtkWidget *row = gtk_widget_get_first_child(b->downloads_list); row; row = gtk_widget_get_next_sibling(row)) {
        auto *d = static_cast<WebKitDownload *>(g_object_get_data(G_OBJECT(row), "download"));  // rows are rebuilt before it goes away
        if (!d) continue;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_object_get_data(G_OBJECT(row), "bar")), std::clamp(webkit_download_get_estimated_progress(d), 0.0, 1.0));
        gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(row), "text")), download_progress_text(d).c_str());
    }
}
static void open_path(const std::string &path) {
    char *u = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    if (u) g_app_info_launch_default_for_uri(u, nullptr, nullptr);
    g_free(u);
}
static void downloads_populate(Browser *b) {
    GtkWidget *list = b->downloads_list;
    while (GtkWidget *c = gtk_widget_get_first_child(list)) gtk_box_remove(GTK_BOX(list), c);
    auto label = [](const std::string &text, bool dim) {
        GtkWidget *l = gtk_label_new(text.c_str());
        gtk_label_set_xalign(GTK_LABEL(l), 0); gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
        if (dim) gtk_widget_add_css_class(l, "dim-label");
        return l;
    };
    auto name_of = [](const std::string &path) { char *base = g_path_get_basename(path.c_str()); std::string n = base; g_free(base); return n; };
    for (auto &[download, path] : b->downloads) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        GtkWidget *bar = gtk_progress_bar_new(), *text = label("", true), *cancel = gtk_button_new_with_label("Cancel");
        gtk_widget_set_hexpand(col, TRUE); gtk_widget_set_valign(cancel, GTK_ALIGN_CENTER);
        for (GtkWidget *w : {label(name_of(path), false), bar, text}) gtk_box_append(GTK_BOX(col), w);
        gtk_box_append(GTK_BOX(row), col); gtk_box_append(GTK_BOX(row), cancel);
        g_object_set_data(G_OBJECT(row), "download", download);
        g_object_set_data(G_OBJECT(row), "bar", bar); g_object_set_data(G_OBJECT(row), "text", text);
        // the button keeps the download alive, so a click can never reach a freed one
        g_signal_connect_data(cancel, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { webkit_download_cancel(WEBKIT_DOWNLOAD(d)); }),
                              g_object_ref(download), +[](gpointer d, GClosure *) { g_object_unref(d); }, GConnectFlags(0));
        gtk_box_append(GTK_BOX(list), row);
    }
    auto rows = b->store.recent_downloads(100);
    if (rows.empty() && b->downloads.empty()) gtk_box_append(GTK_BOX(list), label("No downloads yet.", true));
    for (auto &r : rows) {
        const bool exists = r.state == "complete" && g_file_test(r.path.c_str(), G_FILE_TEST_EXISTS);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_hexpand(col, TRUE);
        gtk_box_append(GTK_BOX(col), label(r.name, false));
        gtk_box_append(GTK_BOX(col), label(r.state == "failed" ? "Failed" : r.state == "cancelled" ? "Cancelled" : exists ? r.path : "Moved or deleted", true));
        gtk_box_append(GTK_BOX(row), col);
        GtkWidget *open = gtk_button_new_with_label("Open"), *folder = gtk_button_new_with_label("Show folder");
        for (GtkWidget *w : {open, folder}) {
            gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
            gtk_widget_set_sensitive(w, exists);
            g_object_set_data_full(G_OBJECT(w), "path", g_strdup(r.path.c_str()), g_free);
            gtk_box_append(GTK_BOX(row), w);
        }
        g_signal_connect(open, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer) { open_path(static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "path"))); }), nullptr);
        g_signal_connect(folder, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer) {
            char *dir = g_path_get_dirname(static_cast<const char *>(g_object_get_data(G_OBJECT(bt), "path")));
            open_path(dir);
            g_free(dir);
        }), nullptr);
        gtk_box_append(GTK_BOX(list), row);
    }
    downloads_tick(b);
}
static void downloads_changed(Browser *b) {
    if (b->shutting_down) return;
    if (b->downloads_btn) {
        gtk_widget_set_visible(b->downloads_btn, TRUE);
        const size_t n = b->downloads.size();
        gtk_widget_set_tooltip_text(b->downloads_btn, n ? (std::to_string(n) + (n == 1 ? " download" : " downloads") + " running (Ctrl+J)").c_str() : "Downloads (Ctrl+J)");
        if (n) gtk_widget_add_css_class(b->downloads_btn, "busy"); else gtk_widget_remove_css_class(b->downloads_btn, "busy");
    }
    if (b->downloads_win) downloads_populate(b);
}
static void show_downloads(Browser *b) {
    if (b->downloads_win) { gtk_window_present(GTK_WINDOW(b->downloads_win)); return; }
    GtkWidget *win = b->downloads_win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_title(GTK_WINDOW(win), "Downloads"); gtk_window_set_default_size(GTK_WINDOW(win), 620, 460);
    close_on_escape(win);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(root, 14); gtk_widget_set_margin_end(root, 14); gtk_widget_set_margin_top(root, 14); gtk_widget_set_margin_bottom(root, 14);
    b->downloads_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), b->downloads_list);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *clear = gtk_button_new_with_label("Clear list"); gtk_widget_set_halign(clear, GTK_ALIGN_START);
    gtk_widget_set_tooltip_text(clear, "Forgets finished downloads. The files stay where they are.");
    g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { auto *br = static_cast<Browser *>(d); br->store.clear_downloads(); downloads_populate(br); }), b);
    g_signal_connect(win, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer d) {
        auto *br = static_cast<Browser *>(d);
        br->downloads_win = br->downloads_list = nullptr;
        if (br->downloads_timer) { g_source_remove(br->downloads_timer); br->downloads_timer = 0; }
    }), b);
    gtk_box_append(GTK_BOX(root), scroll); gtk_box_append(GTK_BOX(root), clear);
    gtk_window_set_child(GTK_WINDOW(win), root);
    downloads_populate(b);
    b->downloads_timer = g_timeout_add(500, +[](gpointer d) -> gboolean { downloads_tick(static_cast<Browser *>(d)); return G_SOURCE_CONTINUE; }, b);
    gtk_window_present(GTK_WINDOW(win));
}

// ======================================================================= history window, print, view source, fullscreen
struct HistCtx { Browser *browser; GtkWidget *list, *search; };
static std::string day_name(long long when) {
    GDateTime *t = g_date_time_new_from_unix_local(when), *now = g_date_time_new_now_local(), *yesterday = g_date_time_add_days(now, -1);
    auto same = [&](GDateTime *o) { return g_date_time_get_year(t) == g_date_time_get_year(o) && g_date_time_get_day_of_year(t) == g_date_time_get_day_of_year(o); };
    char *text = same(now) ? g_strdup("Today") : same(yesterday) ? g_strdup("Yesterday") : g_date_time_format(t, "%A, %-d %B %Y");
    std::string out = text ? text : "";
    g_free(text); g_date_time_unref(t); g_date_time_unref(now); g_date_time_unref(yesterday);
    return out;
}
static void history_populate(HistCtx *c) {
    while (GtkWidget *ch = gtk_widget_get_first_child(c->list)) gtk_list_box_remove(GTK_LIST_BOX(c->list), ch);
    const char *q = gtk_editable_get_text(GTK_EDITABLE(c->search));
    for (auto &r : c->browser->store.history(q ? q : "", 300)) {
        GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_margin_start(line, 8); gtk_widget_set_margin_end(line, 4); gtk_widget_set_margin_top(line, 4); gtk_widget_set_margin_bottom(line, 4);
        gtk_widget_set_hexpand(col, TRUE);
        GDateTime *t = g_date_time_new_from_unix_local(r.visited);
        char *clock = g_date_time_format(t, "%H:%M");
        GtkWidget *when = gtk_label_new(clock); gtk_widget_add_css_class(when, "dim-label");
        g_free(clock); g_date_time_unref(t);
        for (const std::string &text : {r.title.empty() ? r.uri : r.title, r.uri}) {
            GtkWidget *l = gtk_label_new(text.c_str()); gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END); gtk_label_set_xalign(GTK_LABEL(l), 0);
            if (gtk_widget_get_first_child(col)) gtk_widget_add_css_class(l, "dim-label");
            gtk_box_append(GTK_BOX(col), l);
        }
        GtkWidget *row = gtk_list_box_row_new(), *del = gtk_button_new_from_icon_name("user-trash-symbolic");
        gtk_widget_add_css_class(del, "flat"); gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(del, "Remove this visit from the history");
        for (GtkWidget *w : {when, col, del}) gtk_box_append(GTK_BOX(line), w);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), line);
        g_object_set_data_full(G_OBJECT(row), "uri", g_strdup(r.uri.c_str()), g_free);
        g_object_set_data_full(G_OBJECT(row), "day", g_strdup(day_name(r.visited).c_str()), g_free);
        g_object_set_data_full(G_OBJECT(row), "id", g_strdup(std::to_string(r.id).c_str()), g_free);
        g_signal_connect(del, "clicked", G_CALLBACK(+[](GtkButton *bt, gpointer d) {
            auto *ctx = static_cast<HistCtx *>(d);
            GtkWidget *rw = gtk_widget_get_ancestor(GTK_WIDGET(bt), GTK_TYPE_LIST_BOX_ROW);
            ctx->browser->store.delete_history(std::atoll(static_cast<const char *>(g_object_get_data(G_OBJECT(rw), "id"))));
            gtk_list_box_remove(GTK_LIST_BOX(ctx->list), rw);  // only this row, so the list does not jump to the top
            refresh_home_tabs(ctx->browser);
        }), c);
        gtk_list_box_append(GTK_LIST_BOX(c->list), row);
    }
}
static void show_history(Browser *b) {
    if (b->history) { gtk_window_present(GTK_WINDOW(gtk_widget_get_root(b->history->list))); return; }
    GtkWidget *win = gtk_window_new(); gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_title(GTK_WINDOW(win), "History"); gtk_window_set_default_size(GTK_WINDOW(win), 700, 560);
    close_on_escape(win);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(root, 12); gtk_widget_set_margin_end(root, 12); gtk_widget_set_margin_top(root, 12); gtk_widget_set_margin_bottom(root, 12);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *search = gtk_search_entry_new(); gtk_widget_set_hexpand(search, TRUE);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search history");
    GtkWidget *clear = gtk_button_new_with_label("Clear history…");
    gtk_box_append(GTK_BOX(top), search); gtk_box_append(GTK_BOX(top), clear);
    GtkWidget *list = gtk_list_box_new();
    gtk_list_box_set_placeholder(GTK_LIST_BOX(list), gtk_label_new("No pages found."));
    gtk_list_box_set_header_func(GTK_LIST_BOX(list), +[](GtkListBoxRow *row, GtkListBoxRow *before, gpointer) {
        auto day = [](GtkListBoxRow *r) { return r ? static_cast<const char *>(g_object_get_data(G_OBJECT(r), "day")) : nullptr; };
        if (g_strcmp0(day(row), day(before)) == 0) { gtk_list_box_row_set_header(row, nullptr); return; }
        GtkWidget *h = gtk_label_new(day(row)); gtk_widget_add_css_class(h, "heading"); gtk_label_set_xalign(GTK_LABEL(h), 0);
        gtk_widget_set_margin_start(h, 8); gtk_widget_set_margin_top(h, 10); gtk_widget_set_margin_bottom(h, 4);
        gtk_list_box_row_set_header(row, h);
    }, nullptr, nullptr);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    gtk_box_append(GTK_BOX(root), top); gtk_box_append(GTK_BOX(root), scroll);
    auto *ctx = b->history = new HistCtx{b, list, search};
    g_object_set_data_full(G_OBJECT(win), "ctx", ctx, +[](gpointer p) { auto *c = static_cast<HistCtx *>(p); c->browser->history = nullptr; delete c; });
    g_signal_connect(search, "search-changed", G_CALLBACK(+[](GtkSearchEntry *, gpointer d) { history_populate(static_cast<HistCtx *>(d)); }), ctx);
    g_signal_connect_swapped(search, "stop-search", G_CALLBACK(gtk_window_close), win);
    g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) {
        ask_user(static_cast<Browser *>(d), "Clear history?", "This removes every visited page from the history. It cannot be undone. Bookmarks and logins are kept.", [d](bool yes) {
            auto *br = static_cast<Browser *>(d);
            if (!yes) return;
            br->store.clear_history();
            if (br->history) history_populate(br->history);
            refresh_home_tabs(br);
        }, "Clear history", "Cancel");
    }), b);
    g_signal_connect(list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, gpointer d) {
        auto *c = static_cast<HistCtx *>(d);
        const char *u = static_cast<const char *>(g_object_get_data(G_OBJECT(row), "uri"));
        if (u) create_tab(c->browser, false, u, false);
    }), ctx);
    history_populate(ctx);
    gtk_window_set_child(GTK_WINDOW(win), root); gtk_window_present(GTK_WINDOW(win));
}

static void print_page(Browser *b) {
    Tab *t = active_tab(b);
    if (!t) return;
    WebKitPrintOperation *op = webkit_print_operation_new(t->view);
    webkit_print_operation_run_dialog(op, GTK_WINDOW(b->window));
    g_object_unref(op);
}
static void view_source(Browser *b) {
    Tab *t = active_tab(b);
    const char *u = t ? webkit_web_view_get_uri(t->view) : nullptr;
    if (!u || !(g_str_has_prefix(u, "http://") || g_str_has_prefix(u, "https://"))) { set_status(b, "Only website pages have a source view."); return; }
    // Show the bytes this tab already received. Asking the server again could return something else, and
    // from a private tab it would repeat the visit outside the private session.
    WebKitWebResource *res = webkit_web_view_get_main_resource(t->view);
    if (!res) { set_status(b, "The page is still loading."); return; }
    struct SourceJob { Browser *b; bool private_mode; std::string uri; };
    webkit_web_resource_get_data(res, nullptr, +[](GObject *src, GAsyncResult *r, gpointer p) {
        std::unique_ptr<SourceJob> job(static_cast<SourceJob *>(p));
        gsize len = 0;
        guchar *data = webkit_web_resource_get_data_finish(WEBKIT_WEB_RESOURCE(src), r, &len, nullptr);
        if (!data) { set_status(job->b, "The page source is not available."); return; }
        char *text = g_utf8_make_valid(reinterpret_cast<const char *>(data), static_cast<gssize>(len));
        std::string html = "<!doctype html><meta charset=utf-8><meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline'\"><title>Source of " +
            html_escape(job->uri) + "</title><style>:root{color-scheme:light dark}pre{font:13px/1.5 monospace;white-space:pre-wrap;overflow-wrap:anywhere;margin:12px}</style><pre>\n" + html_escape(text) + "</pre>";
        g_free(text);
        g_free(data);
        WebKitWebView *view = create_tab(job->b, job->private_mode, kNoLoad, false);
        for (auto &tab : job->b->tabs) if (tab->view == view) tab->source_of = job->uri;
        webkit_web_view_load_html(view, html.c_str(), kSourceBase);
    }, new SourceJob{b, t->private_mode, u});
}
static void toggle_fullscreen(Browser *b) {
    if (gtk_window_is_fullscreen(GTK_WINDOW(b->window))) gtk_window_unfullscreen(GTK_WINDOW(b->window)); else gtk_window_fullscreen(GTK_WINDOW(b->window));
}

struct MenuEntry { const char *label; void (*run)(Browser *); };
static const MenuEntry kMenu[] = {
    {"New tab  (Ctrl+T)", [](Browser *b) { open_new_tab(b, false); }},
    {"New private tab  (Ctrl+Shift+N)", [](Browser *b) { open_new_tab(b, true); }},
    {"Reopen closed tab  (Ctrl+Shift+T)", reopen_closed_tab},
    {nullptr, nullptr},
    {"Bookmarks  (Ctrl+Shift+O)", show_bookmark_manager},
    {"Show/hide bookmarks bar  (Ctrl+Shift+B)", toggle_bookmark_bar},
    {"Import bookmarks…", show_import_wizard},
    {"History  (Ctrl+H)", show_history},
    {"Downloads  (Ctrl+J)", show_downloads},
    {"Extensions  (Ctrl+Shift+A)", show_extension_manager},
    {nullptr, nullptr},
    {"Find in page  (Ctrl+F)", show_find},
    {"Print…  (Ctrl+P)", print_page},
    {"View page source  (Ctrl+U)", view_source},
    {"Developer tools  (F12)", show_devtools},
    {"Mute / unmute tab  (Ctrl+M)", [](Browser *b) { if (Tab *t = active_tab(b)) webkit_web_view_set_is_muted(t->view, !webkit_web_view_get_is_muted(t->view)); }},
    {"Turn ad blocking on/off for this site", toggle_site_blocking},
    {"Full screen  (F11)", toggle_fullscreen},
    {nullptr, nullptr},
    {"Dark mode", [](Browser *b) { set_theme(b, "dark"); }},
    {"Follow system theme", [](Browser *b) { set_theme(b, "system"); }},
    {"Settings  (Ctrl+,)", show_settings},
};
static void on_menu_action(GtkButton *button, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    int action = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "action"));
    GtkWidget *p = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_POPOVER);
    if (p) gtk_popover_popdown(GTK_POPOVER(p));
    if (action >= 0 && action < static_cast<int>(G_N_ELEMENTS(kMenu)) && kMenu[action].run) kMenu[action].run(b);
}

static GtkWidget *icon_button(const char *icon, const char *tooltip, GCallback callback, Browser *b) {
    GtkWidget *button = gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(button, tooltip);
    gtk_widget_add_css_class(button, "flat");
    g_signal_connect(button, "clicked", callback, b);
    return button;
}

static void on_switch_page(GtkNotebook *, GtkWidget *, guint, gpointer data);
static gboolean on_close_request(GtkWindow *, gpointer data);
static void apply_css(bool dark);

static void activate(GtkApplication *app, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    if (b->window) { gtk_window_present(GTK_WINDOW(b->window)); return; }

    load_theme(b);
    apply_css(b->theme == "dark");
    if (b->ext) b->ext->start();
    b->window = gtk_application_window_new(app);
    void (*on_active)(GObject *, GParamSpec *, gpointer) = [](GObject *w, GParamSpec *, gpointer data) {
        auto *br = static_cast<Browser *>(data);
        if (br->ext) br->ext->window_focus(gtk_window_is_active(GTK_WINDOW(w)));
    };
    g_signal_connect(b->window, "notify::is-active", G_CALLBACK(on_active), b);
    g_signal_connect(b->window, "close-request", G_CALLBACK(on_close_request), b);
    gtk_window_set_title(GTK_WINDOW(b->window), "ReedBrowser");
    gtk_window_set_default_size(GTK_WINDOW(b->window), 1120, 760);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(b->window), root);

    b->toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_add_css_class(b->toolbar, "toolbar");
    gtk_widget_set_margin_start(b->toolbar, 8);
    gtk_widget_set_margin_end(b->toolbar, 8);
    gtk_widget_set_margin_top(b->toolbar, 6);
    gtk_widget_set_margin_bottom(b->toolbar, 6);
    gtk_box_append(GTK_BOX(root), b->toolbar);
    {
        b->bookmark_bar = gtk_scrolled_window_new(); gtk_widget_add_css_class(b->bookmark_bar, "bookmark-bar");
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(b->bookmark_bar), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(b->bookmark_bar), TRUE);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_widget_set_margin_start(row, 8); gtk_widget_set_margin_end(row, 8);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(b->bookmark_bar), row);
        g_object_set_data(G_OBJECT(b->bookmark_bar), "row", row);
        gtk_box_append(GTK_BOX(root), b->bookmark_bar);
        rebuild_bookmark_bar(b);
    }

    GtkWidget *back = icon_button("go-previous-symbolic", "Back (Alt+Left)", G_CALLBACK(on_back), b);
    GtkWidget *forward = icon_button("go-next-symbolic", "Forward (Alt+Right)", G_CALLBACK(on_forward), b);
    GtkWidget *reload = icon_button("view-refresh-symbolic", "Reload", G_CALLBACK(on_reload), b);
    GtkWidget *home = icon_button("go-home-symbolic", "New-tab page (Alt+Home)", G_CALLBACK(on_home), b);
    GtkWidget *bookmark = icon_button("starred-symbolic", "Bookmark this page (Ctrl+D)", G_CALLBACK(on_bookmark), b);
    b->bookmark_btn = bookmark;
    b->reload_btn = reload;
    b->downloads_btn = icon_button("folder-download-symbolic", "Downloads (Ctrl+J)", G_CALLBACK(+[](GtkButton *, gpointer d) { show_downloads(static_cast<Browser *>(d)); }), b);
    gtk_widget_set_visible(b->downloads_btn, FALSE);
    GtkWidget *newtab = icon_button("tab-new-symbolic", "New tab (Ctrl+T)", G_CALLBACK(on_new_tab), b);
    g_object_set_data(G_OBJECT(b->toolbar), "back", back);
    g_object_set_data(G_OBJECT(b->toolbar), "forward", forward);
    gtk_box_append(GTK_BOX(b->toolbar), back);
    gtk_box_append(GTK_BOX(b->toolbar), forward);
    gtk_box_append(GTK_BOX(b->toolbar), reload);
    gtk_box_append(GTK_BOX(b->toolbar), home);
    b->address = gtk_entry_new();
    gtk_widget_set_hexpand(b->address, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(b->address), "Search or enter address");
    gtk_widget_add_css_class(b->address, "address-entry");
    gtk_box_append(GTK_BOX(b->toolbar), b->address);
    gtk_box_append(GTK_BOX(b->toolbar), bookmark);
    gtk_box_append(GTK_BOX(b->toolbar), newtab);
    gtk_box_append(GTK_BOX(b->toolbar), b->downloads_btn);
    b->ext_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_box_append(GTK_BOX(b->toolbar), b->ext_box);
    if (b->ext) {
        b->ext->set_ui_callbacks([b]() { refresh_extension_buttons(b); }, [b](const std::string &uuid) { open_extension_options(b, uuid); });
        b->ext->set_popup_opener([b](const std::string &uuid) {  // "_execute_action" keyboard shortcut
            for (GtkWidget *w = gtk_widget_get_first_child(b->ext_box); w; w = gtk_widget_get_next_sibling(w)) {
                const char *u = static_cast<const char *>(g_object_get_data(G_OBJECT(w), "uuid"));
                auto *btn = static_cast<GtkWidget *>(g_object_get_data(G_OBJECT(w), "button"));
                if (u && uuid == u && btn && GTK_IS_MENU_BUTTON(btn)) gtk_menu_button_popup(GTK_MENU_BUTTON(btn));
            }
        });
        refresh_extension_buttons(b);
    }
    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_widget_set_tooltip_text(menu_button, "ReedBrowser menu");
    GtkWidget *popover = gtk_popover_new(); gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE); GtkWidget *menu_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_margin_start(menu_box, 8); gtk_widget_set_margin_end(menu_box, 8); gtk_widget_set_margin_top(menu_box, 8); gtk_widget_set_margin_bottom(menu_box, 8);
    // (The old fixed-size loop stopped one short, so "Turn ad blocking on/off for this site" never appeared.)
    for (int i = 0; i < static_cast<int>(G_N_ELEMENTS(kMenu)); i++) {
        if (!kMenu[i].label) { gtk_box_append(GTK_BOX(menu_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL)); continue; }
        GtkWidget *item = gtk_button_new_with_label(kMenu[i].label);
        gtk_widget_add_css_class(item, "flat");
        gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(item))), 0);
        g_object_set_data(G_OBJECT(item), "action", GINT_TO_POINTER(i));
        g_signal_connect(item, "clicked", G_CALLBACK(on_menu_action), b);
        gtk_box_append(GTK_BOX(menu_box), item);
    }
    gtk_popover_set_child(GTK_POPOVER(popover),menu_box); gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu_button),popover); gtk_box_append(GTK_BOX(b->toolbar),menu_button);
    g_signal_connect(b->address, "activate", G_CALLBACK(on_address_activate), b);

    b->progress = gtk_progress_bar_new();
    gtk_widget_set_visible(b->progress, FALSE);
    gtk_widget_set_valign(b->progress, GTK_ALIGN_START);
    gtk_widget_set_can_target(b->progress, FALSE);
    gtk_widget_add_css_class(b->progress, "load-progress");

    {   // site permission prompt (camera, location, notifications, ...)
        b->perm_bar = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(b->perm_bar), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(row, "perm-bar");
        gtk_widget_set_margin_start(row, 10); gtk_widget_set_margin_end(row, 10); gtk_widget_set_margin_top(row, 6); gtk_widget_set_margin_bottom(row, 6);
        GtkWidget *icon = gtk_image_new_from_icon_name("dialog-question-symbolic");
        b->perm_label = gtk_label_new(""); gtk_widget_set_hexpand(b->perm_label, TRUE); gtk_label_set_xalign(GTK_LABEL(b->perm_label), 0); gtk_label_set_wrap(GTK_LABEL(b->perm_label), TRUE);
        b->perm_remember = gtk_check_button_new_with_label("Remember for this site");
        GtkWidget *block = gtk_button_new_with_label("Block"), *allow = gtk_button_new_with_label("Allow");
        gtk_widget_add_css_class(allow, "suggested-action");
        g_signal_connect(block, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { Browser *br = static_cast<Browser *>(d); perm_finish(br, false, gtk_check_button_get_active(GTK_CHECK_BUTTON(br->perm_remember)) && gtk_widget_get_visible(br->perm_remember)); }), b);
        g_signal_connect(allow, "clicked", G_CALLBACK(+[](GtkButton *, gpointer d) { Browser *br = static_cast<Browser *>(d); perm_finish(br, true, gtk_check_button_get_active(GTK_CHECK_BUTTON(br->perm_remember)) && gtk_widget_get_visible(br->perm_remember)); }), b);
        for (GtkWidget *w : {icon, b->perm_label, b->perm_remember, block, allow}) gtk_box_append(GTK_BOX(row), w);
        gtk_revealer_set_child(GTK_REVEALER(b->perm_bar), row);
        gtk_box_append(GTK_BOX(root), b->perm_bar);
    }

    b->notebook = gtk_notebook_new();
    gtk_widget_add_css_class(b->notebook, "notebook");
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(b->notebook), TRUE);
    gtk_widget_set_hexpand(b->notebook, TRUE);
    gtk_widget_set_vexpand(b->notebook, TRUE);
    GtkWidget *overlay = gtk_overlay_new();  // progress line and messages lie over the page, so it never jumps
    gtk_overlay_set_child(GTK_OVERLAY(overlay), b->notebook);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), b->progress);
    gtk_box_append(GTK_BOX(root), overlay);
    // _after: GtkNotebook changes its current page in the signal's default handler. Connected the normal way we
    // ran first, still saw the *old* tab, and neither showed the new tab's address nor loaded a restored tab.
    g_signal_connect_after(b->notebook, "switch-page", G_CALLBACK(on_switch_page), b);

    b->find_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(b->find_revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    GtkWidget *find_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(find_box, 10); gtk_widget_set_margin_end(find_box, 10);
    gtk_widget_set_margin_top(find_box, 5); gtk_widget_set_margin_bottom(find_box, 5);
    b->find_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(b->find_entry), "Find in page");
    gtk_widget_set_size_request(b->find_entry, 260, -1);
    b->find_count = gtk_label_new("");
    GtkWidget *find_prev = gtk_button_new_from_icon_name("go-up-symbolic");
    gtk_widget_set_tooltip_text(find_prev, "Previous match (Ctrl+Shift+G)");
    GtkWidget *find_next = gtk_button_new_from_icon_name("go-down-symbolic");
    gtk_widget_set_tooltip_text(find_next, "Next match (Enter / Ctrl+G)");
    GtkWidget *find_close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_box_append(GTK_BOX(find_box), b->find_entry); gtk_box_append(GTK_BOX(find_box), b->find_count);
    gtk_box_append(GTK_BOX(find_box), find_prev); gtk_box_append(GTK_BOX(find_box), find_next); gtk_box_append(GTK_BOX(find_box), find_close);
    gtk_revealer_set_child(GTK_REVEALER(b->find_revealer), find_box);
    gtk_box_append(GTK_BOX(root), b->find_revealer);
    gtk_revealer_set_reveal_child(GTK_REVEALER(b->find_revealer), FALSE);
    g_signal_connect(b->find_entry, "activate", G_CALLBACK(on_find_activate), b);
    g_signal_connect(b->find_entry, "changed", G_CALLBACK(on_find_changed), b);
    g_signal_connect(find_prev, "clicked", G_CALLBACK(on_find_prev), b);
    g_signal_connect(find_next, "clicked", G_CALLBACK(on_find_next), b);
    g_signal_connect(find_close, "clicked", G_CALLBACK(on_find_close), b);

    b->status = GTK_WIDGET(g_object_new(GTK_TYPE_LABEL, "accessible-role", GTK_ACCESSIBLE_ROLE_STATUS, nullptr));
    gtk_label_set_ellipsize(GTK_LABEL(b->status), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(b->status), 110);
    gtk_widget_set_halign(b->status, GTK_ALIGN_START); gtk_widget_set_valign(b->status, GTK_ALIGN_END);
    gtk_widget_set_can_target(b->status, FALSE);  // clicks go to the page under it
    gtk_widget_set_visible(b->status, FALSE);
    gtk_widget_add_css_class(b->status, "status");
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), b->status);

    // Most shortcuts are handled after the focused widget, so a web app can use Ctrl+F or Ctrl+P itself. These few
    // are taken first: a page must not be able to block them, and GtkNotebook uses Alt+arrows/Home to move tabs.
    GtkEventController *first = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(first, GTK_PHASE_CAPTURE);
    g_signal_connect(first, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType state, gpointer d) -> gboolean {
        const bool alt_only = (state & (GDK_ALT_MASK | GDK_CONTROL_MASK | GDK_SHIFT_MASK)) == GDK_ALT_MASK;
        const bool nav = alt_only && (keyval == GDK_KEY_Left || keyval == GDK_KEY_Right || keyval == GDK_KEY_Home);
        return nav || is_reserved_key(keyval, state) ? on_key_pressed(c, keyval, code, state, d) : FALSE;
    }), b);
    gtk_widget_add_controller(b->window, first);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), b);
    gtk_widget_add_controller(b->window, keys);

    setup_suggestions(b);
    apply_appearance(b);  // needs the toolbar and tab strip, so it runs after they exist (tab position was ignored before)

    {   // desktop notifications from extensions: clicking one calls back into the extension
        GSimpleAction *act = g_simple_action_new("ext-notification", G_VARIANT_TYPE_STRING);
        g_signal_connect(act, "activate", G_CALLBACK(+[](GSimpleAction *, GVariant *param, gpointer d) {
            Browser *br = static_cast<Browser *>(d);
            std::string v = g_variant_get_string(param, nullptr);
            auto nl = v.find('\n');
            if (br->ext && nl != std::string::npos) br->ext->notification_clicked(v.substr(0, nl), v.substr(nl + 1));
            if (br->window) gtk_window_present(GTK_WINDOW(br->window));
        }), b);
        g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(act));
        g_object_unref(act);
    }
    {   // tell WebKit which sites may already show notifications (Notification.permission)
        GList *allowed = nullptr, *denied = nullptr;
        for (auto &p : b->store.site_permissions()) {
            if (p.kind != "notifications") continue;
            WebKitSecurityOrigin *o = webkit_security_origin_new_for_uri(p.origin.c_str());
            if (p.allow) allowed = g_list_prepend(allowed, o); else denied = g_list_prepend(denied, o);
        }
        webkit_web_context_initialize_notification_permissions(webkit_web_context_get_default(), allowed, denied);
        g_list_free_full(allowed, reinterpret_cast<GDestroyNotify>(webkit_security_origin_unref));
        g_list_free_full(denied, reinterpret_cast<GDestroyNotify>(webkit_security_origin_unref));
    }

    // First run: offer to import bookmarks from other browsers (once, and only if the user has none yet).
    if (b->store.meta("import_offered").empty()) {
        b->store.set_meta("import_offered", "1");
        if (b->store.count_bookmarks() == 0 && !importer::detect_sources().empty())
            g_idle_add(+[](gpointer d) -> gboolean { show_import_wizard(static_cast<Browser *>(d)); return G_SOURCE_REMOVE; }, b);
    }

    int restore_active = 0;
    auto restore = b->restore_session ? b->store.load_session(&restore_active) : std::vector<SessionTab>{};
    if (restore.empty()) create_tab(b, false, "", false);
    else {
        for (const auto &saved : restore) {
            create_tab(b, false, saved.uri, true);
            if (saved.uri.empty() || saved.title.empty()) continue;
            b->tabs.back()->title = saved.title;  // the page's name, although it is not loaded yet
            update_tab_label(b->tabs.back().get());
        }
        int count = gtk_notebook_get_n_pages(GTK_NOTEBOOK(b->notebook));
        gtk_notebook_set_current_page(GTK_NOTEBOOK(b->notebook), std::clamp(restore_active, 0, std::max(0, count - 1)));
        if (auto *restored = active_tab(b); restored && restored->needs_load) {
            restored->needs_load = false;
            std::string pending = restored->uri;
            if (!pending.empty()) webkit_web_view_load_uri(restored->view, pending.c_str());
        }
    }
    gtk_window_present(GTK_WINDOW(b->window));
    focus_content(b, false);
}

static gboolean on_close_request(GtkWindow *, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    if (!b->downloads.empty() && !b->quit_confirmed) {
        const size_t n = b->downloads.size();
        ask_user(b, "Downloads are still running", (n == 1 ? "One download is" : std::to_string(n) + " downloads are") + std::string(" not finished. Closing ReedBrowser stops ") + (n == 1 ? "it." : "them."), [b](bool yes) {
            if (!yes) return;
            b->quit_confirmed = true;
            gtk_window_close(GTK_WINDOW(b->window));
        }, "Stop and quit", "Keep downloading");
        return TRUE;
    }
    save_session(b);
    b->shutting_down = true;  // closing the window empties the tab strip; that must not be saved as the session
    return FALSE;
}

static void on_open_files(GApplication *application, GFile **files, gint count, const gchar *, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    activate(GTK_APPLICATION(application), data);
    for (gint i = 0; i < count; ++i) {
        gchar *uri = g_file_get_uri(files[i]);
        if (uri && *uri) {
            // Reuse the tab only if it is an untouched new-tab page; never replace a restored page.
            Tab *tab = active_tab(b);
            if (i == 0 && tab && !tab->private_mode && (tab->home_nav || shows_home(tab))) webkit_web_view_load_uri(tab->view, uri);
            else create_tab(b, false, uri, false);
        }
        g_free(uri);
    }
}

static void shutdown_app(GApplication *, gpointer data) {
    Browser *b = static_cast<Browser *>(data);
    b->shutting_down = true;
}

static const char *kBaseCss = R"CSS(
.bookmarked{color:#e5b800;}
.toolbar{padding:4px 0;}
.address-entry{border-radius:999px;min-height:36px;padding-left:16px;padding-right:16px;}
.notebook tab{padding:3px 8px;border-radius:9px;margin:2px 5px;min-height:28px;}
notebook > header tab{border:none;box-shadow:none;background-image:none;outline-offset:-2px;}
notebook > header tab:hover{background-color:alpha(currentColor,.06);}
notebook > header tab:checked{background-color:alpha(currentColor,.12);box-shadow:none;}
.notebook tab button{min-width:22px;min-height:22px;padding:1px;}
.load-progress > trough,.load-progress > trough > progress{margin:0;min-width:0;min-height:3px;border:none;border-radius:0;}
.load-progress > trough{background:transparent;}
.status{background-color:@theme_bg_color;color:@theme_fg_color;border:1px solid alpha(currentColor,.18);border-left:none;border-bottom:none;border-radius:0 8px 0 0;padding:3px 10px;font-size:0.9em;}
.toolbar button.busy{color:#3584e4;}
.toolbar.private-ui{box-shadow:inset 0 3px #8a5cd6;}
.notebook tab label{font-size:0.92em;}
.toolbar.compact-ui{padding-top:0;padding-bottom:0;}
.toolbar.spacious-ui{padding-top:8px;padding-bottom:8px;}
.toolbar button{border-radius:9px;min-width:34px;min-height:34px;padding:0 8px;}
popover > contents{border-radius:14px;padding:6px;}
popover button.flat{border-radius:8px;padding:2px 12px;min-height:22px;}  /* the whole menu must fit on a 768 pixel screen */
.ext-badge{border-radius:8px;}
)CSS";

// Without a compositor (plain Window Maker, for example) windows cannot be transparent: the shadow and the rounded
// corners of menus and tooltips turn into black blocks, and they fade in from black.
static const char *kNoCompositorCss = R"CSS(
popover > contents, popover.menu > contents, tooltip, tooltip.background, tooltip > box { border-radius:0; box-shadow:none; margin:0; }
popover, tooltip { transition:none; animation:none; border-radius:0; }
popover > contents { border:1px solid alpha(currentColor,.3); }
)CSS";

static const char *kDarkCss = R"CSS(
@define-color reed_bg #14161b;
@define-color reed_surface #1a1d23;
@define-color reed_raised #242832;
@define-color reed_border #2d323d;
@define-color reed_text #e6e8ec;
@define-color reed_muted #8f98a6;
window, window.background, dialog, .background { background-color:@reed_bg; color:@reed_text; }
headerbar, headerbar.default-decoration { background:@reed_surface; color:@reed_text; border-bottom:1px solid @reed_border; box-shadow:none; }
.toolbar { background:@reed_surface; border-bottom:1px solid @reed_border; color:@reed_text; }
.toolbar button, popover button.flat, .bookmark-bar button { background:transparent; color:@reed_text; border:1px solid transparent; box-shadow:none; }
.toolbar button:hover, popover button.flat:hover, .bookmark-bar button:hover { background:@reed_raised; }
.toolbar button:active { background:alpha(white,.10); }
.toolbar button.bookmarked { color:#e5b800; }
.toolbar button:disabled { opacity:.35; }
entry, entry.address-entry { background:#0f1115; color:@reed_text; border:1px solid @reed_border; box-shadow:none; caret-color:@reed_text; }
entry text { background:transparent; border:none; box-shadow:none; outline:none; }
entry:focus-within { border-color:@reed_border; }
entry selection { background:alpha(white,.22); }
.notebook, notebook { background:@reed_bg; }
notebook > header { background:#101216; border:none; }
notebook > header.left { border-right:1px solid @reed_border; }
notebook > header.right { border-left:1px solid @reed_border; }
notebook > header.top { border-bottom:1px solid @reed_border; }
notebook > header.bottom { border-top:1px solid @reed_border; }
notebook > header tab { background:transparent; color:@reed_muted; border:none; box-shadow:none; }
notebook > header tab:hover { background:alpha(white,.05); color:@reed_text; }
notebook > header tab:checked { background:@reed_raised; color:@reed_text; }
notebook > stack { background:@reed_bg; }
popover > contents, popover.menu > contents { background:@reed_raised; color:@reed_text; border:1px solid @reed_border; box-shadow:0 10px 30px alpha(black,.5); }
popover separator, separator { background:@reed_border; }
button { background:@reed_raised; color:@reed_text; border:1px solid @reed_border; box-shadow:none; background-image:none; }
button:hover { background:#2d323d; }
button.flat { background:transparent; border-color:transparent; }
button.flat:hover { background:@reed_raised; }
list, listview, row { background:transparent; color:@reed_text; }
row:hover { background:alpha(white,.05); }
row:selected { background:alpha(white,.12); }
scrolledwindow, viewport { background:transparent; }
scrollbar slider { background:alpha(white,.22); border-radius:6px; min-width:6px; min-height:6px; }
scrollbar slider:hover { background:alpha(white,.4); }
.dim-label, label.dim-label { color:@reed_muted; opacity:1; }
tooltip, tooltip.background { background:@reed_raised; color:@reed_text; border:1px solid @reed_border; border-radius:8px; }
.status, label.status { background:@reed_raised; color:@reed_text; border-color:@reed_border; }
progressbar:not(.load-progress) > trough { background:@reed_raised; min-height:3px; }
)CSS";

static GtkCssProvider *g_base_provider = nullptr, *g_dark_provider = nullptr;
static void load_provider(GtkCssProvider *p, const char *css) {
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(p, css);
#else
    gtk_css_provider_load_from_data(p, css, -1);
#endif
}
static void apply_css(bool dark) {
    GdkDisplay *d = gdk_display_get_default();
    if (!d) return;
    if (!g_base_provider) {
        g_base_provider = gtk_css_provider_new();
        load_provider(g_base_provider, kBaseCss);
        gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(g_base_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    if (!g_dark_provider) {
        g_dark_provider = gtk_css_provider_new();
        load_provider(g_dark_provider, kDarkCss);
    }
    gtk_style_context_remove_provider_for_display(d, GTK_STYLE_PROVIDER(g_dark_provider));
    if (dark) gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(g_dark_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    static GtkCssProvider *flat = nullptr;
    if (flat) return;
    flat = gtk_css_provider_new();
    load_provider(flat, kNoCompositorCss);
    auto sync = +[](GdkDisplay *display, GParamSpec *, gpointer) {  // compositors can start and stop at any time
        gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(flat));
        if (!gdk_display_is_composited(display)) gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(flat), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
    };
    g_signal_connect(d, "notify::composited", G_CALLBACK(sync), nullptr);
    sync(d, nullptr, nullptr);
}

// A small yes/no dialog that never blocks the main loop; `done` runs exactly once.
static void ask_user(Browser *b, const std::string &title, const std::string &body, std::function<void(bool)> done, const char *yes_label, const char *no_label) {
    if (!b->window) { done(false); return; }
    GtkWidget *win = gtk_window_new();
    gtk_window_set_application(GTK_WINDOW(win), b->app);
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(b->window));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_title(GTK_WINDOW(win), title.c_str());
    gtk_window_set_default_size(GTK_WINDOW(win), 460, 200);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 18); gtk_widget_set_margin_end(box, 18); gtk_widget_set_margin_top(box, 18); gtk_widget_set_margin_bottom(box, 18);
    GtkWidget *label = gtk_label_new(body.c_str()); gtk_label_set_wrap(GTK_LABEL(label), TRUE); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_widget_set_vexpand(label, TRUE);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8); gtk_widget_set_halign(row, GTK_ALIGN_END);
    GtkWidget *no = gtk_button_new_with_label(no_label), *yes = gtk_button_new_with_label(yes_label);
    gtk_widget_add_css_class(yes, "suggested-action");
    gtk_box_append(GTK_BOX(row), no); gtk_box_append(GTK_BOX(row), yes);
    gtk_box_append(GTK_BOX(box), label); gtk_box_append(GTK_BOX(box), row);
    close_on_escape(win);  // counts as "no"
    gtk_window_set_child(GTK_WINDOW(win), box);
    auto *cb = new std::function<void(bool)>(std::move(done));
    g_object_set_data_full(G_OBJECT(win), "cb", cb, +[](gpointer p) {
        auto *f = static_cast<std::function<void(bool)> *>(p);
        if (*f) (*f)(false);  // closed without an answer
        delete f;
    });
    auto answer = +[](GtkButton *bt, gpointer d) {
        GtkWidget *w = GTK_WIDGET(d);
        auto *f = static_cast<std::function<void(bool)> *>(g_object_get_data(G_OBJECT(w), "cb"));
        bool v = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(bt), "v")) != 0;
        if (f && *f) { auto fn = std::move(*f); *f = nullptr; fn(v); }
        gtk_window_destroy(GTK_WINDOW(w));
    };
    g_object_set_data(G_OBJECT(yes), "v", GINT_TO_POINTER(1));
    g_signal_connect(yes, "clicked", G_CALLBACK(answer), win);
    g_signal_connect(no, "clicked", G_CALLBACK(answer), win);
    gtk_window_present(GTK_WINDOW(win));
}

// ---- bookmarks.* / history.* / search.* for extensions, backed by the browser's SQLite store ----
// The store keeps bookmarks flat with a "folder" label; extensions see one folder node per label.
static std::string jq(const std::string &s) {
    JsonNode *n = json_node_new(JSON_NODE_VALUE); json_node_set_string(n, s.c_str());
    gchar *t = json_to_string(n, FALSE); std::string r = t; g_free(t); json_node_unref(n); return r;
}
static std::string folder_id(const std::string &f) { return f.empty() ? "unfiled_____" : "folder:" + f; }
static std::string bm_node(const Bookmark &bm) {
    return "{\"id\":" + jq(std::to_string(bm.id)) + ",\"parentId\":" + jq(folder_id(bm.folder)) + ",\"title\":" + jq(bm.title) +
           ",\"url\":" + jq(bm.uri) + ",\"type\":\"bookmark\",\"index\":0,\"dateAdded\":0}";
}
static std::string folder_node(const std::string &f, const std::vector<Bookmark> &all, bool with_children) {
    std::string out = "{\"id\":" + jq(folder_id(f)) + ",\"parentId\":\"root________\",\"title\":" + jq(f.empty() ? "Other Bookmarks" : f) + ",\"type\":\"folder\",\"index\":0";
    if (with_children) {
        out += ",\"children\":[";
        bool first = true;
        for (auto &bm : all) if (bm.folder == f) { if (!first) out += ","; first = false; out += bm_node(bm); }
        out += "]";
    }
    return out + "}";
}
static bool browser_data_api(Browser *b, const std::string &op, const std::string &args_json, std::string *out) {
    JsonParser *parser = json_parser_new();
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> keep(parser, g_object_unref);
    JsonObject *a = nullptr;
    if (json_parser_load_from_data(parser, args_json.c_str(), -1, nullptr) && JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser))) a = json_node_get_object(json_parser_get_root(parser));
    auto str = [&](JsonObject *o, const char *k) { return std::string(o ? json_object_get_string_member_with_default(o, k, "") : ""); };
    auto num = [&](JsonObject *o, const char *k, double def) {
        if (!o || !json_object_has_member(o, k)) return def;
        JsonNode *n = json_object_get_member(o, k);
        return JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) != G_TYPE_STRING ? json_node_get_double(n) : def;
    };
    auto all = b->store.bookmarks_full();
    std::vector<std::string> folders;
    for (auto &bm : all) if (std::find(folders.begin(), folders.end(), bm.folder) == folders.end()) folders.push_back(bm.folder);
    if (std::find(folders.begin(), folders.end(), std::string()) == folders.end()) folders.insert(folders.begin(), std::string());
    auto bookmark_by_id = [&](const std::string &id) -> const Bookmark * { for (auto &bm : all) if (std::to_string(bm.id) == id) return &bm; return nullptr; };
    auto list = [&](const std::vector<const Bookmark *> &v) { std::string r = "["; for (auto *bm : v) { if (r.size() > 1) r += ","; r += bm_node(*bm); } return r + "]"; };

    if (op == "bookmarks.getTree" || (op == "bookmarks.getSubTree" && str(a, "id") == "root________")) {
        std::string r = "[{\"id\":\"root________\",\"title\":\"\",\"type\":\"folder\",\"index\":0,\"children\":[";
        for (size_t i = 0; i < folders.size(); ++i) { if (i) r += ","; r += folder_node(folders[i], all, true); }
        *out = r + "]}]";
        return true;
    }
    if (op == "bookmarks.getChildren" || op == "bookmarks.getSubTree") {
        std::string id = str(a, "id");
        if (id == "root________") {
            std::string r = "[";
            for (size_t i = 0; i < folders.size(); ++i) { if (i) r += ","; r += folder_node(folders[i], all, false); }
            *out = r + "]";
            return true;
        }
        for (auto &f : folders) if (folder_id(f) == id) {
            if (op == "bookmarks.getSubTree") { *out = "[" + folder_node(f, all, true) + "]"; return true; }
            std::vector<const Bookmark *> v; for (auto &bm : all) if (bm.folder == f) v.push_back(&bm);
            *out = list(v); return true;
        }
        *out = "Can't find parent bookmark for id."; return false;
    }
    if (op == "bookmarks.get") {
        std::vector<const Bookmark *> v;
        JsonArray *ids = a && json_object_has_member(a, "ids") ? json_object_get_array_member(a, "ids") : nullptr;
        for (guint i = 0; ids && i < json_array_get_length(ids); ++i) {
            const Bookmark *bm = bookmark_by_id(json_array_get_string_element(ids, i));
            if (!bm) { *out = "Bookmark not found"; return false; }
            v.push_back(bm);
        }
        *out = list(v); return true;
    }
    if (op == "bookmarks.getRecent") {
        std::vector<const Bookmark *> v; for (auto &bm : all) v.push_back(&bm);
        std::sort(v.begin(), v.end(), [](const Bookmark *x, const Bookmark *y) { return x->id > y->id; });
        v.resize(std::min<size_t>(v.size(), static_cast<size_t>(std::max(1.0, num(a, "n", 10)))));
        *out = list(v); return true;
    }
    if (op == "bookmarks.search") {
        std::string q = str(a, "query"), url = str(a, "url"), title = str(a, "title");
        std::vector<const Bookmark *> v;
        for (auto &bm : b->store.bookmarks_full(q)) {
            if (!url.empty() && bm.uri != url) continue;
            if (!title.empty() && bm.title != title) continue;
            if (const Bookmark *p = bookmark_by_id(std::to_string(bm.id))) v.push_back(p);
        }
        *out = list(v); return true;
    }
    if (op == "bookmarks.create") {
        std::string url = str(a, "url"), title = str(a, "title"), parent = str(a, "parentId");
        std::string folder = starts_with(parent, "folder:") ? parent.substr(7) : "";
        if (url.empty()) { *out = folder_node(title, all, false); return true; }  // folders exist once they hold a bookmark
        if (!starts_with(url, "http://") && !starts_with(url, "https://") && !starts_with(url, "file:")) { *out = "Invalid bookmark URL"; return false; }
        long long id = b->store.add_bookmark_in(title, url, folder);
        if (!id) { *out = "That address is already bookmarked"; return false; }
        bookmarks_changed(b);
        Bookmark bm; b->store.get_bookmark(id, &bm);
        *out = bm_node(bm); return true;
    }
    if (op == "bookmarks.update") {
        const Bookmark *bm = bookmark_by_id(str(a, "id"));
        if (!bm) { *out = "Bookmark not found"; return false; }
        JsonObject *ch = a && json_object_has_member(a, "changes") ? json_object_get_object_member(a, "changes") : nullptr;
        std::string title = ch && json_object_has_member(ch, "title") ? str(ch, "title") : bm->title;
        std::string url = ch && json_object_has_member(ch, "url") ? str(ch, "url") : bm->uri;
        if (!b->store.update_bookmark(bm->id, title, url, bm->folder)) { *out = "That address is already bookmarked"; return false; }
        bookmarks_changed(b);
        Bookmark nb; b->store.get_bookmark(bm->id, &nb);
        *out = bm_node(nb); return true;
    }
    if (op == "bookmarks.remove") {
        const Bookmark *bm = bookmark_by_id(str(a, "id"));
        if (!bm) { *out = "Bookmark not found"; return false; }
        std::string node = bm_node(*bm);
        b->store.delete_bookmark(bm->id);
        bookmarks_changed(b);
        *out = "{\"parentId\":" + jq(folder_id(bm->folder)) + ",\"index\":0,\"node\":" + node + "}"; return true;
    }
    if (op == "history.search") {
        long long since = static_cast<long long>(num(a, "startTime", (g_get_real_time() / 1000) - 24.0 * 3600 * 1000) / 1000);
        int max = static_cast<int>(num(a, "maxResults", 100));
        std::string r = "[";
        for (auto &h : b->store.history_items(str(a, "text"), std::clamp(max, 1, 10000), since)) {
            if (r.size() > 1) r += ",";
            r += "{\"id\":" + jq(std::to_string(h.id)) + ",\"url\":" + jq(h.uri) + ",\"title\":" + jq(h.title) +
                 ",\"lastVisitTime\":" + std::to_string(h.visited * 1000) + ",\"visitCount\":" + std::to_string(h.visits) + ",\"typedCount\":0}";
        }
        *out = r + "]"; return true;
    }
    if (op == "history.getVisits") {
        std::string r = "[";
        for (long long t : b->store.visit_times(str(a, "url"))) { if (r.size() > 1) r += ","; r += "{\"visitTime\":" + std::to_string(t * 1000) + ",\"transition\":\"link\"}"; }
        *out = r + "]"; return true;
    }
    if (op == "history.addUrl") {
        std::string url = str(a, "url");
        if (!starts_with(url, "http://") && !starts_with(url, "https://")) { *out = "Invalid URL"; return false; }
        b->store.record_visit(str(a, "title"), url);
        *out = "null"; return true;
    }
    if (op == "history.deleteUrl") { b->store.delete_history_uri(str(a, "url")); refresh_home_tabs(b); *out = "null"; return true; }
    if (op == "history.deleteRange") {
        b->store.delete_history_range(static_cast<long long>(num(a, "startTime", 0) / 1000), static_cast<long long>(num(a, "endTime", 0) / 1000));
        refresh_home_tabs(b); *out = "null"; return true;
    }
    if (op == "history.deleteAll") { b->store.clear_history(); refresh_home_tabs(b); *out = "null"; return true; }
    if (op == "search.get") {
        std::string r = "[";
        for (auto &e : urlutil::engines()) { if (r.size() > 1) r += ","; r += "{\"name\":" + jq(e.name) + ",\"isDefault\":" + (b->search_engine == e.id ? "true" : "false") + "}"; }
        *out = r + "]"; return true;
    }
    if (op == "search.search") {
        std::string q = str(a, "query"), engine = b->search_engine, name = str(a, "engine");
        for (auto &e : urlutil::engines()) if (name == e.name) engine = e.id;
        if (q.empty()) { *out = "Empty search"; return false; }
        std::string disp = str(a, "disposition");
        Tab *t = active_tab(b);
        if (disp == "CURRENT_TAB" && t && !t->private_mode) webkit_web_view_load_uri(t->view, urlutil::search_url(engine, q).c_str());
        else create_tab(b, false, urlutil::search_url(engine, q), false);
        *out = "null"; return true;
    }
    *out = op + " is not supported";
    return false;
}

} // namespace

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--version" || arg == "-V") { printf("ReedBrowser %s\n", REEDBROWSER_VERSION); return 0; }
        if (arg == "--help" || arg == "-h") {
            puts("Usage: reedbrowser [URL...]\n"
                 "       reedbrowser --install-extension <AMO-URL|amo:slug|file.xpi|.zip|folder> [--yes]\n"
                 "       reedbrowser --list-extensions\n"
                 "       reedbrowser --remove-extension <id-or-name>\n"
                 "       reedbrowser --version");
            return 0;
        }
    }
    Browser browser;
    browser.data_dir = home_path(".local/share/reedbrowser");
    { gchar *tok = g_uuid_string_random(); browser.home_token = tok; g_free(tok); }
    browser.cache_dir = home_path(".cache/reedbrowser");
    g_mkdir_with_parents(browser.data_dir.c_str(), 0700);
    g_mkdir_with_parents(browser.cache_dir.c_str(), 0700);
    const char *downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    browser.download_dir = downloads && *downloads ? downloads : home_path("Downloads");
    g_mkdir_with_parents(browser.download_dir.c_str(), 0700);

    // Extension management from the command line (no window needed).
    {
        bool yes = false;
        std::string action, arg;
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--yes" || a == "-y") yes = true;
            else if ((a == "--install-extension" || a == "--remove-extension") && i + 1 < argc) { action = a; arg = argv[++i]; }
            else if (a == "--list-extensions") action = a;
        }
        if (!action.empty()) {
            ExtensionManager mgr(browser.data_dir, nullptr, {});
            std::string msg;
            if (action == "--list-extensions") { fputs(mgr.describe().c_str(), stdout); return 0; }
            bool ok = action == "--install-extension" ? mgr.install(arg, yes, &msg) : mgr.remove(arg, &msg);
            fprintf(ok ? stdout : stderr, "%s\n", msg.c_str());
            return ok ? 0 : 1;
        }
    }

    // Command-line URLs: "example.com" or "some words" would otherwise become file:// paths in the
    // current directory. Existing files stay files; anything else goes through the address-bar rules.
    load_theme(&browser);
    std::vector<std::string> fixed_args;
    std::vector<char *> fixed_argv;
    for (int i = 0; i < argc; ++i) {
        std::string a = argv[i];
        if (i > 0 && !a.empty() && a[0] != '-' && !g_file_test(a.c_str(), G_FILE_TEST_EXISTS)) a = normalize_input(a);
        fixed_args.push_back(a);
    }
    for (auto &a : fixed_args) fixed_argv.push_back(a.data());
    fixed_argv.push_back(nullptr);

    // A link clicked in another program starts a second process. Find out first whether a ReedBrowser is already
    // running and just hand the addresses over, instead of opening its database, starting a network process
    // and reading the filter lists for nothing.
    GtkApplication *app = gtk_application_new("org.reedbrowser.Browser", G_APPLICATION_HANDLES_OPEN);
    browser.app = app;
    if (g_application_register(G_APPLICATION(app), nullptr, nullptr) && g_application_get_is_remote(G_APPLICATION(app))) {
        int status = g_application_run(G_APPLICATION(app), static_cast<int>(fixed_args.size()), fixed_argv.data());
        g_object_unref(app);
        return status;
    }

    std::string db_path = browser.data_dir + "/browser.sqlite3";
    if (!browser.store.open(db_path)) g_warning("Could not open ReedBrowser database: %s", db_path.c_str());

    browser.normal_session = webkit_network_session_new(browser.data_dir.c_str(), browser.cache_dir.c_str());
    webkit_network_session_set_itp_enabled(browser.normal_session, TRUE);
    webkit_website_data_manager_set_favicons_enabled(webkit_network_session_get_website_data_manager(browser.normal_session), TRUE);
    connect_download_session(&browser, browser.normal_session, false);
    {
        WebKitWebContext *wc = webkit_web_context_get_default();
        webkit_web_context_register_uri_scheme(wc, "reed", on_reed_scheme, &browser, nullptr);
        // Web pages cannot link to, embed or redirect to reed:// at all.
        webkit_security_manager_register_uri_scheme_as_display_isolated(webkit_web_context_get_security_manager(wc), "reed");
    }
    start_content_filter(&browser);
    start_filter_lists(&browser);

    {
        Browser *bp = &browser;
        ExtensionManager::Host host;
        host.list_tabs = [bp]() {
            std::vector<ExtensionManager::TabInfo> out;
            Tab *cur = active_tab(bp);
            for (auto &t : bp->tabs) {
                if (t->private_mode) continue;
                ExtensionManager::TabInfo info{t->id, public_uri(t->uri.c_str()), t->title, t.get() == cur};
                info.index = bp->notebook ? gtk_notebook_page_num(GTK_NOTEBOOK(bp->notebook), GTK_WIDGET(t->view)) : 0;
                info.audible = webkit_web_view_is_playing_audio(t->view);
                info.muted = webkit_web_view_get_is_muted(t->view);
                info.loading = webkit_web_view_is_loading(t->view);
                out.push_back(info);
            }
            return out;
        };
        host.open_tab = [bp](const std::string &url, bool active) {
            WebKitWebView *v = create_tab(bp, false, url, !active);
            for (auto &t : bp->tabs) if (t->view == v) return t->id;
            return -1;
        };
        host.close_tab = [bp](int id) {
            for (auto &t : bp->tabs) if (t->id == id) { close_tab(bp, t.get()); return; }
        };
        host.activate_tab = [bp](int id) {
            for (auto &t : bp->tabs) if (t->id == id) {
                int page = gtk_notebook_page_num(GTK_NOTEBOOK(bp->notebook), GTK_WIDGET(t->view));
                if (page >= 0) gtk_notebook_set_current_page(GTK_NOTEBOOK(bp->notebook), page);
                return;
            }
        };
        host.move_tab = [bp](int id, int index) {
            for (auto &t : bp->tabs) if (t->id == id) { gtk_notebook_reorder_child(GTK_NOTEBOOK(bp->notebook), GTK_WIDGET(t->view), index); return; }
        };
        host.mute_tab = [bp](int id, bool muted) {
            for (auto &t : bp->tabs) if (t->id == id) { webkit_web_view_set_is_muted(t->view, muted); return; }
        };
        host.confirm = [bp](const std::string &title, const std::string &body, std::function<void(bool)> done) {
            ask_user(bp, title, body, std::move(done));
        };
        host.data_api = [bp](const std::string &op, const std::string &args, std::string *out) { return browser_data_api(bp, op, args, out); };
        browser.ext = std::make_unique<ExtensionManager>(browser.data_dir, browser.normal_session, std::move(host));
        // Blocking webRequest needs our web-process module. Prefer the one built next to this executable
        // (running from the build tree), else the installed copy.
        std::string module_dir = REEDBROWSER_WEBPROCESS_DIR;
        if (char *exe = g_file_read_link("/proc/self/exe", nullptr)) {
            char *dir = g_path_get_dirname(exe);
            std::string local = std::string(dir) + "/web-process-extensions";
            if (g_file_test((local + "/libreed-webprocess.so").c_str(), G_FILE_TEST_EXISTS)) module_dir = local;
            g_free(dir);
            g_free(exe);
        }
        browser.ext->enable_request_hooks(module_dir);
    }

    g_signal_connect(app, "activate", G_CALLBACK(activate), &browser);
    g_signal_connect(app, "open", G_CALLBACK(on_open_files), &browser);
    g_signal_connect(app, "shutdown", G_CALLBACK(shutdown_app), &browser);
    // Logging out or `kill` ends the browser with a signal: leave through the normal exit, session saved.
    for (int sig : {SIGTERM, SIGINT, SIGHUP})
        g_unix_signal_add(sig, +[](gpointer p) -> gboolean {
            Browser *b = static_cast<Browser *>(p);
            save_session(b);
            b->shutting_down = true;
            g_application_quit(G_APPLICATION(b->app));
            return G_SOURCE_REMOVE;
        }, &browser);
    int status = g_application_run(G_APPLICATION(app), static_cast<int>(fixed_args.size()), fixed_argv.data());

    for (auto &tab : browser.tabs) {
        if (tab->session) g_object_unref(tab->session);
    }
    browser.ext.reset();
    if (browser.lists_hold_timer) g_source_remove(browser.lists_hold_timer);
    browser.filters.reset();
    if (browser.content_filter) webkit_user_content_filter_unref(browser.content_filter);  // a boxed type, not a GObject
    if (browser.filter_store) g_object_unref(browser.filter_store);
    if (browser.private_session) g_object_unref(browser.private_session);
    if (browser.normal_session) g_object_unref(browser.normal_session);
    g_object_unref(app);
    return status;
}
