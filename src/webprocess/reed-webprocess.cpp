// SPDX-License-Identifier: AGPL-3.0-only
//
// ReedBrowser web-process extension: loaded by WebKit into every web process.
//
// It gives WebExtensions a real *blocking* webRequest. WebKit emits
// WebKitWebPage::send-request in the web process before each request goes to
// the network process; returning TRUE cancels the load, and changes to the
// WebKitURIRequest (URI, headers) are honoured. The listeners themselves live
// in the extensions' background pages in the UI process, so for each request
// that matches a registered blocking filter we ask the UI process over a Unix
// socket and wait (bounded) for the answer.
//
// Protocol: one JSON object per line in each direction, strictly
// request/response per web process (send-request runs on the main thread).
//   -> {"seq":N,"page":ID,"url":..,"method":..,"dest":..,"doc":..,"redirect":bool,"headers":[[n,v],..]}
//   <- {"seq":N,"cancel":bool,"redirectUrl":"..","headers":[[n,v],..]}
// Filters (the union of blocking listeners' URL patterns) arrive in the
// initialization data and are refreshed with a "reed-wr-filters" user message.

#include <webkit/webkit-web-process-extension.h>
#include <json-glib/json-glib.h>

#include <cerrno>
#include <map>
#include <cstring>
#include <string>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../matchpattern.hpp"

namespace {

std::string g_socket_path;
std::vector<std::string> g_patterns;  // empty: no blocking listeners, never round-trip
int g_fd = -1;
gint64 g_retry_after = 0;             // monotonic µs; back off after a failed connect
unsigned g_seq = 0;
std::string g_inbuf;

// Generous, because extensions legitimately hold requests while they start (uBlock Origin waits for its
// filter lists; primed listeners wait up to 8 s for the background page), but bounded so that a hung
// background page cannot hang every tab: after this the request is allowed.
constexpr int kTimeoutMs = 10000;
constexpr int kMainFrameTimeoutMs = 12000;

std::string quote(const char *s) {
    std::string o = "\"";
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s ? s : ""); *p; ++p) {
        switch (*p) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (*p < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", *p); o += b; }
            else o += static_cast<char>(*p);
        }
    }
    return o + "\"";
}

void set_filters(const char *json) {
    g_patterns.clear();
    if (!json || !*json) return;
    JsonParser *p = json_parser_new();
    if (json_parser_load_from_data(p, json, -1, nullptr)) {
        JsonNode *root = json_parser_get_root(p);
        if (root && JSON_NODE_HOLDS_ARRAY(root)) {
            JsonArray *a = json_node_get_array(root);
            for (guint i = 0; i < json_array_get_length(a); i++) {
                const char *s = json_array_get_string_element(a, i);
                if (s) g_patterns.push_back(s);
            }
        }
    }
    g_object_unref(p);
    if (g_getenv("REED_DEBUG_WEBREQUEST")) g_message("[webRequest:%d] %zu filter pattern(s)", getpid(), g_patterns.size());
}

void disconnect() {
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_inbuf.clear();
}

bool ensure_connected() {
    if (g_fd >= 0) return true;
    if (g_socket_path.empty() || g_get_monotonic_time() < g_retry_after) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (fd < 0 || g_socket_path.size() >= sizeof addr.sun_path) { if (fd >= 0) close(fd); return false; }
    memcpy(addr.sun_path, g_socket_path.c_str(), g_socket_path.size() + 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
        close(fd);
        g_retry_after = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
        return false;
    }
    g_fd = fd;
    return true;
}

bool write_all(const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = send(g_fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

// Reads lines until the one answering `seq` arrives (stale answers to timed-out requests are skipped).
bool read_reply(unsigned seq, int timeout_ms, std::string *line) {
    gint64 deadline = g_get_monotonic_time() + static_cast<gint64>(timeout_ms) * 1000;
    for (;;) {
        size_t nl;
        while ((nl = g_inbuf.find('\n')) != std::string::npos) {
            std::string l = g_inbuf.substr(0, nl);
            g_inbuf.erase(0, nl + 1);
            std::string tag = "{\"seq\":" + std::to_string(seq);
            if (l.rfind(tag, 0) == 0 && l.size() > tag.size() && (l[tag.size()] == ',' || l[tag.size()] == '}')) { *line = l; return true; }
        }
        gint64 left = (deadline - g_get_monotonic_time()) / 1000;
        if (left <= 0) return false;
        pollfd pfd{g_fd, POLLIN, 0};
        int r = poll(&pfd, 1, static_cast<int>(left));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        char buf[8192];
        ssize_t n = recv(g_fd, buf, sizeof buf, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { disconnect(); return false; }
        g_inbuf.append(buf, static_cast<size_t>(n));
    }
}

bool wanted(const char *uri) {
    if (g_patterns.empty() || !uri) return false;
    if (g_ascii_strncasecmp(uri, "http:", 5) && g_ascii_strncasecmp(uri, "https:", 6) &&
        g_ascii_strncasecmp(uri, "ws:", 3) && g_ascii_strncasecmp(uri, "wss:", 4))
        return false;
    for (auto &p : g_patterns) if (matchpattern::matches(p, uri)) return true;
    return false;
}

gboolean on_send_request(WebKitWebPage *page, WebKitURIRequest *req, WebKitURIResponse *redirected, gpointer) {
    const char *uri = webkit_uri_request_get_uri(req);
    static const bool debug = g_getenv("REED_DEBUG_WEBREQUEST") != nullptr;
    if (debug) g_message("[webRequest:%d] send-request %s wanted=%d", getpid(), uri, wanted(uri));
    if (!wanted(uri)) return FALSE;
    const char *doc = webkit_web_page_get_uri(page);
    // An extension's own pages never go through webRequest.
    if (doc && g_str_has_prefix(doc, "moz-extension:")) return FALSE;
    if (!ensure_connected()) return FALSE;

    SoupMessageHeaders *h = webkit_uri_request_get_http_headers(req);
    std::string dest, headers = "[";
    if (h) {
        SoupMessageHeadersIter it;
        const char *n, *v;
        soup_message_headers_iter_init(&it, h);
        bool first = true;
        while (soup_message_headers_iter_next(&it, &n, &v)) {
            if (!g_ascii_strcasecmp(n, "Sec-Fetch-Dest")) dest = v;
            if (!first) headers += ",";
            first = false;
            headers += "[" + quote(n) + "," + quote(v) + "]";
        }
    }
    headers += "]";
    const char *method = webkit_uri_request_get_http_method(req);
    unsigned seq = ++g_seq;
    std::string msg = "{\"seq\":" + std::to_string(seq) + ",\"page\":" + std::to_string(webkit_web_page_get_id(page)) +
                      ",\"url\":" + quote(uri) + ",\"method\":" + quote(method ? method : "GET") + ",\"dest\":" + quote(dest.c_str()) +
                      ",\"doc\":" + quote(doc) + ",\"redirect\":" + (redirected ? "true" : "false") + ",\"headers\":" + headers + "}\n";
    if (!write_all(msg)) { disconnect(); return FALSE; }

    std::string line;
    if (!read_reply(seq, dest == "document" ? kMainFrameTimeoutMs : kTimeoutMs, &line)) {
        g_message("ReedBrowser: webRequest answer for %s timed out; allowing it", uri);
        return FALSE;
    }
    JsonParser *p = json_parser_new();
    gboolean cancel = FALSE;
    if (json_parser_load_from_data(p, line.c_str(), -1, nullptr) && JSON_NODE_HOLDS_OBJECT(json_parser_get_root(p))) {
        JsonObject *o = json_node_get_object(json_parser_get_root(p));
        if (json_object_has_member(o, "cancel") && json_object_get_boolean_member(o, "cancel")) cancel = TRUE;
        const char *redirect = json_object_has_member(o, "redirectUrl") ? json_object_get_string_member(o, "redirectUrl") : nullptr;
        if (!cancel && redirect && *redirect) webkit_uri_request_set_uri(req, redirect);
        if (!cancel && h && json_object_has_member(o, "headers")) {
            JsonNode *hn = json_object_get_member(o, "headers");
            if (JSON_NODE_HOLDS_ARRAY(hn)) {
                soup_message_headers_clear(h);
                JsonArray *a = json_node_get_array(hn);
                for (guint i = 0; i < json_array_get_length(a); i++) {
                    JsonArray *pair = json_array_get_array_element(a, i);
                    if (!pair || json_array_get_length(pair) < 2) continue;
                    const char *n = json_array_get_string_element(pair, 0), *v = json_array_get_string_element(pair, 1);
                    if (n && v && *n) soup_message_headers_append(h, n, v);
                }
            }
        }
    }
    g_object_unref(p);
    return cancel;
}

gboolean on_user_message(WebKitWebProcessExtension *, WebKitUserMessage *m, gpointer) {
    if (g_strcmp0(webkit_user_message_get_name(m), "reed-wr-filters") != 0) return FALSE;
    GVariant *v = webkit_user_message_get_parameters(m);
    if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) set_filters(g_variant_get_string(v, nullptr));
    return TRUE;
}

// ---------------------------------------------------------------------------------------------
// Extension pages inside web pages (Proton Pass's autofill dropdown, Bitwarden's overlay: an
// <iframe src="moz-extension://<uuid>/..."> added by a content script). Such a frame is a full
// extension page and needs browser.*, but the tab's script-message handlers live in the page's
// worlds, where the website could reach them. So the bridge is created here, only in frames whose
// URL is moz-extension://: __reedFrameSend(json, callback) forwards a call to the UI process as a
// WebKitUserMessage stamped with the frame's URL and key, and the UI pushes events/port messages
// back with "reed-ext-push". The website cannot touch a cross-origin frame's globals.

struct FrameRec { WebKitWebPage *page; WebKitFrame *frame; std::string key, url; };
std::map<std::string, FrameRec> g_frames;  // key -> frame
unsigned g_frame_seq = 0;

struct CallCtx { JSCValue *callback; };

void on_frame_reply(GObject *src, GAsyncResult *res, gpointer ud) {
    auto *c = static_cast<CallCtx *>(ud);
    GError *err = nullptr;
    WebKitUserMessage *reply = webkit_web_page_send_message_to_view_finish(WEBKIT_WEB_PAGE(src), res, &err);
    std::string env = "{\"ok\":false,\"error\":\"extension bridge error\"}";
    if (reply) {
        GVariant *v = webkit_user_message_get_parameters(reply);
        if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) env = g_variant_get_string(v, nullptr);
        g_object_unref(reply);
    }
    if (err) g_error_free(err);
    JSCValue *r = jsc_value_function_call(c->callback, G_TYPE_STRING, env.c_str(), G_TYPE_NONE);
    if (r) g_object_unref(r);
    g_object_unref(c->callback);
    delete c;
}

void frame_gone(gpointer key, GObject *) {
    auto *k = static_cast<std::string *>(key);
    g_frames.erase(*k);
    delete k;
}

// "moz-extension://<uuid>/..." prefix match on the scheme + host of `issued`.
bool same_ext_origin(const char *now, const std::string &issued) {
    if (!now || !g_str_has_prefix(now, "moz-extension://")) return false;
    size_t slash = issued.find('/', strlen("moz-extension://"));
    std::string origin = issued.substr(0, slash == std::string::npos ? issued.size() : slash + 1);
    return g_str_has_prefix(now, origin.c_str());
}

void on_window_object_cleared(WebKitScriptWorld *world, WebKitWebPage *page, WebKitFrame *frame, gpointer) {
    const char *uri = webkit_frame_get_uri(frame);
    // A WebKitFrame outlives navigations: whatever document it held before is gone, and so is its key. Without
    // this an extension iframe navigated to a website would keep receiving the extension's events (in the
    // website's JS context).
    for (auto it = g_frames.begin(); it != g_frames.end();) it = it->second.frame == frame ? g_frames.erase(it) : std::next(it);
    // Sub-frames inside websites, and extension pages opened as a tab (tabs.create({url: runtime.getURL(...)})).
    // Popup/options views also get the function but never use it: their API talks to their own handler.
    if (!uri || !g_str_has_prefix(uri, "moz-extension://")) return;
    std::string key = std::to_string(webkit_web_page_get_id(page)) + "/" + std::to_string(++g_frame_seq);
    g_frames[key] = FrameRec{page, frame, key, uri};
    g_object_weak_ref(G_OBJECT(frame), frame_gone, new std::string(key));
    JSCContext *ctx = webkit_frame_get_js_context_for_script_world(frame, world);
    struct Bound { WebKitWebPage *page; std::string key, url; };
    auto *b = new Bound{page, key, uri};
    JSCValue *fn = jsc_value_new_function(ctx, "__reedFrameSend", G_CALLBACK(+[](const char *json, JSCValue *cb, gpointer ud) {
        auto *bd = static_cast<Bound *>(ud);
        if (!json || !jsc_value_is_function(cb)) return;
        auto *c = new CallCtx{JSC_VALUE(g_object_ref(cb))};
        webkit_web_page_send_message_to_view(bd->page,
            webkit_user_message_new("reed-ext-call", g_variant_new("(sss)", bd->key.c_str(), bd->url.c_str(), json)),
            nullptr, on_frame_reply, c);
    }), b, +[](gpointer p) { delete static_cast<Bound *>(p); }, G_TYPE_NONE, 2, G_TYPE_STRING, JSC_TYPE_VALUE);
    jsc_context_set_value(ctx, "__reedFrameSend", fn);
    g_object_unref(fn);
    g_object_unref(ctx);
}

// UI -> frame: run `async function(p){ body }` with param in the frame identified by key.
gboolean on_page_message(WebKitWebPage *page, WebKitUserMessage *m, gpointer) {
    if (g_strcmp0(webkit_user_message_get_name(m), "reed-ext-push") != 0) return FALSE;
    GVariant *v = webkit_user_message_get_parameters(m);
    if (!v || !g_variant_is_of_type(v, G_VARIANT_TYPE("(sss)"))) return TRUE;
    const char *key, *body, *param;
    g_variant_get(v, "(&s&s&s)", &key, &body, &param);
    auto it = g_frames.find(key);
    if (it == g_frames.end() || it->second.page != page) return TRUE;
    // Belt and braces: only ever evaluate in a document of the extension origin the key was issued for.
    if (!same_ext_origin(webkit_frame_get_uri(it->second.frame), it->second.url)) { g_frames.erase(it); return TRUE; }
    JSCContext *ctx = webkit_frame_get_js_context(it->second.frame);
    std::string src = std::string("(async function(p){") + body + "\n})";
    JSCValue *f = jsc_context_evaluate(ctx, src.c_str(), -1);
    if (f && jsc_value_is_function(f)) {
        JSCValue *r = jsc_value_function_call(f, G_TYPE_STRING, param, G_TYPE_NONE);
        if (r) g_object_unref(r);
    }
    if (f) g_object_unref(f);
    g_object_unref(ctx);
    return TRUE;
}

void on_page_created(WebKitWebProcessExtension *, WebKitWebPage *page, gpointer) {
    g_signal_connect(page, "send-request", G_CALLBACK(on_send_request), nullptr);
    g_signal_connect(page, "user-message-received", G_CALLBACK(on_page_message), nullptr);
}

} // namespace

extern "C" G_MODULE_EXPORT void webkit_web_process_extension_initialize_with_user_data(WebKitWebProcessExtension *ext, GVariant *data) {
    if (data && g_variant_is_of_type(data, G_VARIANT_TYPE("(ss)"))) {
        const char *sock = nullptr, *filters = nullptr;
        g_variant_get(data, "(&s&s)", &sock, &filters);
        g_socket_path = sock ? sock : "";
        set_filters(filters);
    }
    g_signal_connect(ext, "page-created", G_CALLBACK(on_page_created), nullptr);
    g_signal_connect(webkit_script_world_get_default(), "window-object-cleared", G_CALLBACK(on_window_object_cleared), nullptr);
    g_signal_connect(ext, "user-message-received", G_CALLBACK(on_user_message), nullptr);
}
