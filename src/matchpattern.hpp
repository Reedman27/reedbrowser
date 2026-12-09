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
    GUri *u = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!u) return false;
    std::string scheme = g_uri_get_scheme(u) ? g_ascii_strdown(g_uri_get_scheme(u), -1) : "";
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

}  // namespace matchpattern
