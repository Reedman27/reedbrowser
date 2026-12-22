// SPDX-License-Identifier: AGPL-3.0-only
// Unit tests for address-bar input handling (urlutil.hpp) and WebExtension match patterns (matchpattern.hpp).
#include "matchpattern.hpp"
#include "urlutil.hpp"

#include <cstdio>

static int failures = 0;
static void expect_eq(const std::string &got, const std::string &want, const char *what) {
    if (got != want) { std::printf("FAIL %s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str()); ++failures; }
}
static void expect(bool ok, const char *what) { if (!ok) { std::printf("FAIL %s\n", what); ++failures; } }

int main() {
    using urlutil::normalize_input;
    expect_eq(normalize_input("example.com"), "https://example.com", "bare host gets https");
    expect_eq(normalize_input("  example.com/path?q=1  "), "https://example.com/path?q=1", "trimmed host with path");
    expect_eq(normalize_input("localhost:8080"), "http://localhost:8080", "localhost with port is http");
    expect_eq(normalize_input("192.168.1.1"), "http://192.168.1.1", "private IP is http");
    expect_eq(normalize_input("8.8.8.8"), "http://8.8.8.8", "IPv4 literal");
    expect_eq(normalize_input("172.16.0.9:81"), "http://172.16.0.9:81", "private IP with port is http");
    expect_eq(normalize_input("10.example.com"), "https://10.example.com", "a host that only starts like a private IP gets https");
    expect_eq(normalize_input("printer.local"), "http://printer.local", "mDNS host is http");
    expect_eq(normalize_input("https://example.com"), "https://example.com", "explicit URL unchanged");
    expect_eq(normalize_input("about:blank"), "about:blank", "about: unchanged");
    expect_eq(normalize_input("how to bake bread"), "https://duckduckgo.com/?q=how%20to%20bake%20bread", "words are a search");
    expect_eq(normalize_input("linux"), "https://duckduckgo.com/?q=linux", "single word is a search");
    expect_eq(normalize_input("what is https://x.org"), "https://duckduckgo.com/?q=what%20is%20https%3A%2F%2Fx.org", "URL inside a sentence is a search");
    expect_eq(normalize_input("c++ tips", "brave"), "https://search.brave.com/search?q=c%2B%2B%20tips", "engine choice and escaping");
    expect_eq(normalize_input("wiki", "google"), "https://www.google.com/search?q=wiki", "google engine");
    expect_eq(normalize_input("myhost:3000"), "https://myhost:3000", "single label with port is a host");
    expect_eq(normalize_input("example."), "https://duckduckgo.com/?q=example.", "trailing dot is a search");
    expect_eq(normalize_input("/tmp/x.html"), "file:///tmp/x.html", "absolute path becomes file URI");
    expect_eq(normalize_input(""), "", "empty input");
    expect_eq(urlutil::engine("nope").id, std::string("duckduckgo"), "unknown engine falls back");
    expect_eq(urlutil::origin_of("https://a.example.com:8443/x?y"), "https://a.example.com:8443", "origin with port");
    expect_eq(urlutil::origin_of("about:blank"), "", "no origin for about:");

    using matchpattern::matches;
    expect(matches("<all_urls>", "http://127.0.0.1:8099/"), "<all_urls> http");
    expect(matches("<all_urls>", "https://example.org/x"), "<all_urls> https");
    expect(!matches("<all_urls>", "moz-extension://abc/x"), "<all_urls> not extension pages");
    expect(matches("*://*/*", "https://example.org/a/b"), "*://*/*");
    expect(!matches("*://*/*", "ftp://example.org/"), "* scheme is web only");
    expect(matches("http://127.0.0.1/*", "http://127.0.0.1:8099/index.html"), "ports are ignored");
    expect(matches("*://*.mozilla.org/*", "https://mozilla.org/"), "*.host matches the host itself");
    expect(matches("*://*.mozilla.org/*", "https://addons.mozilla.org/en-US/"), "*.host matches subdomains");
    expect(!matches("*://*.mozilla.org/*", "https://evilmozilla.org/"), "*.host is not a suffix match");
    expect(matches("https://example.org/foo*", "https://example.org/foobar?x=1"), "path glob with query");
    expect(!matches("https://example.org/foo", "https://example.org/foo/bar"), "exact path");
    expect(!matches("https://example.org/*", "http://example.org/"), "scheme must match");
    expect(matches("file:///home/*", "file:///home/user/a.txt"), "file pattern");
    expect(!matches("https://example.org", "https://example.org/"), "pattern without a path is invalid");

    expect(matches("*://example.org/*", "https://example.org/100%"), "URL with a bare percent sign");
    expect(matches("*://example.org/*", "https://example.org/x?q=%zz"), "query with a bad escape");
    expect(matches("https://example.org/a%20b", "https://example.org/a%20b"), "escapes are compared as written");
    expect(matches("https://example.org/*", "HTTPS://EXAMPLE.org/"), "scheme and host ignore case");

    using matchpattern::covers;
    expect(covers("https://*/*", "https://account.proton.me/*"), "covers: wildcard host");
    expect(covers("<all_urls>", "https://pass.proton.me/*"), "covers: <all_urls>");
    expect(covers("*://*/*", "http://example.org/a/*"), "covers: * scheme, narrower path");
    expect(covers("*://*.proton.me/*", "https://*.proton.me/*"), "covers: same wildcard subdomain");
    expect(covers("*://*.proton.me/*", "https://pass.proton.me/*"), "covers: subdomain");
    expect(!covers("https://*/*", "http://example.org/*"), "covers: scheme differs");
    expect(!covers("https://example.org/*", "https://*/*"), "covers: narrower does not cover wider");
    expect(!covers("https://*.proton.me/*", "https://*/*"), "covers: subdomain wildcard does not cover all");
    expect(!covers("https://*/*", "<all_urls>"), "covers: only <all_urls> covers <all_urls>");

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("urlutil + matchpattern: all tests passed\n");
    return 0;
}
