// Build: see CMakeLists (test-abp). Usage: test-abp list1.txt [list2.txt ...]
// Parses the given filter lists, converts them, and asks WebKit to compile every chunk.
#undef NDEBUG
#include <webkit/webkit.h>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "../src/abp.hpp"
static GMainLoop *loop; static bool ok_flag; static std::string err_msg;
static bool compile(WebKitUserContentFilterStore *store, const std::string &json) {
    GBytes *bytes = g_bytes_new(json.data(), json.size());
    ok_flag = false; err_msg.clear();
    webkit_user_content_filter_store_save(store, "t", bytes, nullptr, [](GObject *s, GAsyncResult *r, gpointer) {
        GError *e = nullptr;
        WebKitUserContentFilter *f = webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(s), r, &e);
        if (e) { err_msg = e->message; g_error_free(e); } else { ok_flag = true; webkit_user_content_filter_unref(f); }
        g_main_loop_quit(loop);
    }, nullptr);
    g_main_loop_run(loop);
    g_bytes_unref(bytes);
    return ok_flag;
}
// With no arguments: parser regression checks (no WebKit needed).
static int self_test() {
    auto conv = [](const std::string &list) { abp::Lists L; abp::parse_list(list, L); std::string all; for (auto &c : abp::to_webkit_chunks(L)) all += c; return all; };
    // Entity domains ("site.*") cannot be expressed: the rule must be dropped, never widened to every site.
    std::string j = conv("uploadrar.*##.fs-5, p, ul, li\n");
    assert(j.find("css-display-none") == std::string::npos);
    j = conv("uploadrar.*,example.com##.x\n");                 // the expressible domain survives
    assert(j.find("*example.com") != std::string::npos && j.find("uploadrar") == std::string::npos);
    j = conv("~uploadrar.*##.generic-ad\n");                  // only a negated entity: still generic, minus nothing
    assert(j.find(".generic-ad") != std::string::npos);
    j = conv("/^re/##.x\n");
    assert(j.find("css-display-none") == std::string::npos);
    j = conv("||ads.example^$domain=site.*\n");               // network: only entity initiators -> dropped
    assert(j.find("ads") == std::string::npos);
    j = conv("||ads.example^$domain=site.*|other.com\n");
    assert(j.find("*other.com") != std::string::npos && j.find("site.") == std::string::npos);
    j = conv("example.com##p\n");
    assert(j.find("\"if-domain\":[\"*example.com\"]") != std::string::npos);
    // $generichide only stops generic hiding; the site's own rules still apply. $elemhide stops both.
    j = conv("##.gen\nsite.com##.spec\n@@||site.com^$generichide\n");
    assert(j.find("\"unless-domain\":[\"*site.com\"]") != std::string::npos && j.find(".spec") != std::string::npos);
    j = conv("##.gen\nsite.com##.spec\n@@||site.com^$elemhide\n");
    assert(j.find("\"unless-domain\":[\"*site.com\"]") != std::string::npos && j.find(".spec") == std::string::npos);
    // EasyList's local-address exceptions
    j = conv("##.gen\n@@://127.0.0.1$generichide\n@@://localhost:$generichide\n@@://192.168.$generichide\n");
    assert(j.find("*127.0.0.1") != std::string::npos && j.find("*localhost") != std::string::npos && j.find("192.168") == std::string::npos);
    std::printf("abp self-test: ok\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 1) return self_test();
    abp::Lists L;
    for (int i = 1; i < argc; ++i) { std::ifstream f(argv[i]); std::stringstream ss; ss << f.rdbuf(); abp::parse_list(ss.str(), L); }
    std::printf("lines=%d network=%d exceptions=%d cosmetic=%d skipped(option=%d cosmetic=%d other=%d)\n", L.st.lines, L.st.network, L.st.exceptions, L.st.cosmetic, L.st.skipped_option, L.st.skipped_cosmetic, L.st.skipped_other);
    dnr::Stats ds; auto chunks = abp::to_webkit_chunks(L, 40000, &ds);
    std::printf("net rules emitted=%d skipped(regex=%d action=%d other=%d); chunks=%zu\n", ds.emitted, ds.skipped_regex, ds.skipped_unsupported_action, ds.skipped_other, chunks.size());
    char tmpl[] = "/tmp/abptestXXXXXX"; char *dir = mkdtemp(tmpl);
    WebKitUserContentFilterStore *store = webkit_user_content_filter_store_new(dir);
    loop = g_main_loop_new(nullptr, FALSE);
    int bad = 0;
    for (size_t i = 0; i < chunks.size(); ++i) {
        bool ok = compile(store, chunks[i]);
        std::printf("chunk %zu (%zu bytes): %s %s\n", i, chunks[i].size(), ok ? "OK" : "FAILED", err_msg.c_str());
        if (!ok) { ++bad; std::ofstream("/tmp/abp-failed-chunk.json") << chunks[i]; }
    }
    return bad ? 1 : 0;
}
