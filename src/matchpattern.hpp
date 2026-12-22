// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
//
// WebExtension match patterns (MDN "Match patterns"), used for host permissions and tabs.query({url}).
// WebKitGTK's webkit_web_extension_match_pattern_matches_url() returned false for every URL in
// testing (WebKitGTK 2.52), which silently denied host access to all extensions, so we match ourselves.
#pragma once

#include <glib.h>

#include <string>

namespace matchpattern {

inline bool glob(const char *p, const char *s) {  // '*' matches any run of characters
    const char *star = nullptr, *resume = nullptr;
    while (*s) {
        if (*p == '*') { star = p++; resume = s; }
        else if (*p == *s) { ++p; ++s; }
        else if (star) { p = star + 1; s = ++resume; }
        else return false;
    }
    while (*p == '*') ++p;
    return *p == '\0';
}

inline bool matches(const std::string &pattern, const std::string &url) {
    // Relaxed: sites do use URLs with a bare "%", which strict parsing rejects (no access, no blocking).
    // Encoded: patterns are matched against the path and query as they appear in the URL.
    GUri *u = g_uri_parse(url.c_str(), static_cast<GUriFlags>(G_URI_FLAGS_PARSE_RELAXED | G_URI_FLAGS_ENCODED_PATH | G_URI_FLAGS_ENCODED_QUERY), nullptr);
    if (!u) return false;
    std::string scheme = g_uri_get_scheme(u) ? g_uri_get_scheme(u) : "";
    for (auto &c : scheme) c = static_cast<char>(g_ascii_tolower(c));
    std::string host = g_uri_get_host(u) ? g_uri_get_host(u) : "";
    for (auto &c : host) c = static_cast<char>(g_ascii_tolower(c));
    std::string path = g_uri_get_path(u) ? g_uri_get_path(u) : "";
    if (path.empty()) path = "/";
    if (g_uri_get_query(u)) path += std::string("?") + g_uri_get_query(u);
    g_uri_unref(u);
    const bool web = scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss";
    if (pattern == "<all_urls>") return web || scheme == "ftp" || scheme == "file" || scheme == "data";

    auto sep = pattern.find("://");
    if (sep == std::string::npos) return false;
    std::string pscheme = pattern.substr(0, sep), rest = pattern.substr(sep + 3);
    if (pscheme == "*") { if (!web) return false; }
    else if (pscheme != scheme) return false;
    auto slash = rest.find('/');
    if (slash == std::string::npos) return false;  // a path is required
    std::string phost = rest.substr(0, slash), ppath = rest.substr(slash);
    for (auto &c : phost) c = static_cast<char>(g_ascii_tolower(c));
    if (auto colon = phost.rfind(':'); colon != std::string::npos && phost.find(']') == std::string::npos) phost = phost.substr(0, colon);  // ports are ignored
    if (scheme == "file") { if (!phost.empty() && phost != "*") return false; }
    else if (phost == "*") { /* any host */ }
    else if (phost.rfind("*.", 0) == 0) {
        std::string base = phost.substr(2);
        if (!(host == base || (host.size() > base.size() && host.compare(host.size() - base.size() - 1, base.size() + 1, "." + base) == 0))) return false;
    } else if (phost != host) return false;
    return glob(ppath.c_str(), path.c_str());
}

// Does holding pattern `held` grant everything pattern `asked` covers? (permissions.contains / request with
// origins: "https://*/*" contains "https://account.proton.me/*".)
inline bool covers(const std::string &held, const std::string &asked) {
    if (held == asked) return true;
    auto split = [](const std::string &p, std::string &scheme, std::string &host, std::string &path) {
        auto sep = p.find("://");
        if (sep == std::string::npos) return false;
        scheme = p.substr(0, sep);
        std::string rest = p.substr(sep + 3);
        auto slash = rest.find('/');
        if (slash == std::string::npos) return false;
        host = rest.substr(0, slash);
        path = rest.substr(slash);
        for (auto &c : host) c = static_cast<char>(g_ascii_tolower(c));
        if (auto colon = host.rfind(':'); colon != std::string::npos && host.find(']') == std::string::npos) host = host.substr(0, colon);
        return true;
    };
    std::string as, ah, ap;
    if (asked == "<all_urls>") return false;  // only <all_urls> itself (handled above) covers <all_urls>
    if (!split(asked, as, ah, ap)) return false;
    const bool asked_web = as == "http" || as == "https" || as == "ws" || as == "wss" || as == "*";
    if (held == "<all_urls>") return asked_web || as == "ftp" || as == "file";
    std::string hs, hh, hp;
    if (!split(held, hs, hh, hp)) return false;
    if (hs == "*") { if (!asked_web) return false; }
    else if (hs != as) return false;
    if (hh == "*") { /* any host */ }
    else if (hh.rfind("*.", 0) == 0) {
        std::string base = hh.substr(2), h = ah.rfind("*.", 0) == 0 ? ah.substr(2) : ah;
        if (!(h == base || (h.size() > base.size() && h.compare(h.size() - base.size() - 1, base.size() + 1, "." + base) == 0))) return false;
    } else if (hh != ah) return false;
    return glob(hp.c_str(), ap.c_str());
}

}  // namespace matchpattern
