// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
//
// Address-bar input handling and search engines. Header-only and GLib-only so it can be unit tested
// (tools/test-urlutil.cpp) without a display.
#pragma once

#include <glib.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace urlutil {

struct SearchEngine {
    const char *id, *name;
    const char *query;  // "%s" is replaced by the escaped search terms
    const char *home;   // form action for the new-tab page
    const char *param;  // form field name
};

inline const std::vector<SearchEngine> &engines() {
    static const std::vector<SearchEngine> list = {
        {"duckduckgo", "DuckDuckGo", "https://duckduckgo.com/?q=%s", "https://duckduckgo.com/", "q"},
        {"startpage", "Startpage", "https://www.startpage.com/do/dsearch?query=%s", "https://www.startpage.com/do/dsearch", "query"},
        {"brave", "Brave Search", "https://search.brave.com/search?q=%s", "https://search.brave.com/search", "q"},
        {"google", "Google", "https://www.google.com/search?q=%s", "https://www.google.com/search", "q"},
        {"bing", "Bing", "https://www.bing.com/search?q=%s", "https://www.bing.com/search", "q"},
        {"ecosia", "Ecosia", "https://www.ecosia.org/search?q=%s", "https://www.ecosia.org/search", "q"},
        {"kagi", "Kagi", "https://kagi.com/search?q=%s", "https://kagi.com/search", "q"},
        {"mojeek", "Mojeek", "https://www.mojeek.com/search?q=%s", "https://www.mojeek.com/search", "q"},
    };
    return list;
}

inline const SearchEngine &engine(const std::string &id) {
    for (const auto &e : engines()) if (id == e.id) return e;
    return engines().front();
}

inline std::string uri_escape(const std::string &s) {
    gchar *escaped = g_uri_escape_string(s.c_str(), nullptr, TRUE);
    std::string out = escaped ? escaped : "";
    g_free(escaped);
    return out;
}

inline std::string search_url(const std::string &engine_id, const std::string &terms) {
    std::string t = engine(engine_id).query;
    auto pos = t.find("%s");
    return t.replace(pos, 2, uri_escape(terms));
}

inline bool starts_with(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }

inline bool is_ipv4(const std::string &host) {
    int dots = 0;
    for (char c : host) { if (c == '.') ++dots; else if (c < '0' || c > '9') return false; }
    return dots == 3;
}

inline bool is_local_host(const std::string &host) {
    if (host == "localhost" || host == "[::1]") return true;
    if (host.size() > 6 && host.compare(host.size() - 6, 6, ".local") == 0) return true;
    if (host.size() > 9 && host.compare(host.size() - 9, 9, ".internal") == 0) return true;
    if (!is_ipv4(host)) return false;  // "10.example.com" is an ordinary site, not a private address
    if (starts_with(host, "127.") || starts_with(host, "10.") || starts_with(host, "192.168.")) return true;
    if (starts_with(host, "172.")) {  // 172.16.0.0/12
        int second = std::atoi(host.c_str() + 4);
        return second >= 16 && second <= 31;
    }
    return false;
}

// Turn what the user typed into a URL: explicit URLs pass through, hosts get https:// (http:// for
// local addresses), everything else is a search with the chosen engine.
inline std::string normalize_input(const std::string &input, const std::string &engine_id = "duckduckgo") {
    std::string value = input;
    auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    auto last = value.find_last_not_of(" \t\r\n");
    value = value.substr(first, last - first + 1);
    // "localhost:8080" parses as a URI with scheme "localhost", so only accept explicit
    // "://" URLs and a short list of schemes that have no authority part.
    const bool has_space = value.find_first_of(" \t") != std::string::npos;
    if (starts_with(value, "data:")) return value;
    if (!has_space && (value.find("://") != std::string::npos || starts_with(value, "about:") || starts_with(value, "view-source:") ||
                       starts_with(value, "file:") || starts_with(value, "mailto:")))
        return value;
    if (value[0] == '/' || starts_with(value, "~/")) {  // a local path
        std::string path = value[0] == '~' ? std::string(g_get_home_dir()) + value.substr(1) : value;
        gchar *u = g_filename_to_uri(path.c_str(), nullptr, nullptr);
        std::string out = u ? u : value;
        g_free(u);
        return out;
    }
    if (has_space) return search_url(engine_id, value);
    std::string host = value.substr(0, value.find_first_of("/?#"));
    std::string host_port = host;
    if (!starts_with(host, "[")) host = host.substr(0, host.find(':'));
    else host = host.substr(0, host.find(']') + 1);
    bool has_port = host_port.size() > host.size() && host_port[host.size()] == ':' && host_port.size() > host.size() + 1 &&
                    host_port.find_first_not_of("0123456789", host.size() + 1) == std::string::npos;
    if (host.empty()) return search_url(engine_id, value);
    if (is_local_host(host)) return "http://" + value;
    if (is_ipv4(host)) return "http://" + value;
    // "foo.bar" with a dot and no trailing dot is a host; a single word with a port too.
    bool dotted = host.find('.') != std::string::npos && host.back() != '.' && host.front() != '.';
    if (dotted || has_port) return "https://" + value;
    return search_url(engine_id, value);
}

// Display form of a URL for the address bar tooltip etc.
inline std::string host_of(const std::string &uri) {
    GUri *g = g_uri_parse(uri.c_str(), G_URI_FLAGS_PARSE_RELAXED, nullptr);
    std::string h = g && g_uri_get_host(g) ? g_uri_get_host(g) : "";
    if (g) g_uri_unref(g);
    return h;
}

// scheme://host[:port] or "" for URLs without an origin (about:, data:, ...).
inline std::string origin_of(const std::string &uri) {
    GUri *g = g_uri_parse(uri.c_str(), G_URI_FLAGS_PARSE_RELAXED, nullptr);
    std::string out;
    if (g && g_uri_get_host(g) && *g_uri_get_host(g) && g_uri_get_scheme(g)) {
        out = std::string(g_uri_get_scheme(g)) + "://" + g_uri_get_host(g);
        if (g_uri_get_port(g) > 0) out += ":" + std::to_string(g_uri_get_port(g));
    }
    if (g) g_uri_unref(g);
    return out;
}

// What ReedBrowser reports where it has to look like Firefox: addons.mozilla.org (it only offers
// "Add to Firefox" to Firefox) and extension pages, whose code picks Firefox/Chrome/Safari code paths
// from navigator.userAgent (WebKit's default "Safari" sends Bitwarden down its Safari-app path).
inline const char *firefox_user_agent() { return "Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0"; }

}  // namespace urlutil
