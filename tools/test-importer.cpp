// Build: g++ -std=c++17 -Isrc tools/test-importer.cpp $(pkg-config --cflags --libs json-glib-1.0 sqlite3) -o /tmp/test-importer
#undef NDEBUG  // the checks below have side effects and must run in Release builds
#include "../src/importer.hpp"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
static void dump(const char *n, const std::vector<Bookmark> &v) { std::printf("%s: %zu\n", n, v.size()); for (auto &b : v) std::printf("  [%s] %s -> %s\n", b.folder.c_str(), b.title.c_str(), b.uri.c_str()); }
static void write_samples(const std::string &dir) {
    std::ofstream(dir + "/Bookmarks") << R"J({"roots":{
        "bookmark_bar":{"name":"Bookmarks bar","children":[
            {"type":"url","name":"One","url":"https://one.example/"},
            {"type":"folder","name":"Dev","children":[{"type":"url","name":"Two","url":"https://two.example/"}]},
            {"type":"url","name":"Script","url":"javascript:void(0)"}]},
        "other":{"name":"Other bookmarks","children":[{"type":"url","name":"Three","url":"https://three.example/"}]}}})J";
    std::ofstream(dir + "/bookmarks.html") << R"(<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p><DT><H3>Toolbar</H3><DL><p>
        <DT><A HREF="https://a.example/">&amp;lt;b&amp;gt;</A>
        <DT><H3>News &amp; Stuff</H3><DL><p><DT><A HREF="https://b.example/">A &amp; B</A></DL><p>
        <DT><A HREF="https://c.example/">C</A></DL><p></DL>)";
    sqlite3 *db = nullptr;
    std::filesystem::remove(dir + "/places.sqlite");
    assert(sqlite3_open((dir + "/places.sqlite").c_str(), &db) == SQLITE_OK);
    // "Work" (id 6) comes after the tag folder (id 5), so the tag's untitled copy is read first.
    assert(sqlite3_exec(db, R"(
        CREATE TABLE moz_places(id INTEGER PRIMARY KEY, url TEXT);
        CREATE TABLE moz_bookmarks(id INTEGER PRIMARY KEY, type INT, fk INT, parent INT, position INT, title TEXT, guid TEXT);
        INSERT INTO moz_places VALUES(1,'https://work.example/'),(2,'https://later.example/');
        INSERT INTO moz_bookmarks VALUES(1,2,NULL,0,0,'','root________'),(2,2,NULL,1,0,'toolbar','toolbar_____'),
            (3,2,NULL,1,1,'unfiled','unfiled_____'),(4,2,NULL,1,2,'tags','tags________'),(5,2,NULL,4,0,'job','tagfolder'),
            (6,2,NULL,2,0,'Work','workfolder'),(7,1,1,5,0,NULL,'tagcopy'),(8,1,1,6,0,'Work site','b1'),(9,1,2,3,0,'Later','b2');)",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
}
int main(int argc, char **argv) {
    gchar *made = g_dir_make_tmp("reed-test-XXXXXX", nullptr);
    assert(made);
    struct Cleanup { std::string p; ~Cleanup() { std::error_code e; std::filesystem::remove_all(p, e); } } cleanup{made};
    g_free(made);
    std::string dir = argc > 1 ? argv[1] : cleanup.p;
    if (argc < 2) write_samples(dir);
    std::string err;
    auto c = importer::parse_chromium(dir + "/Bookmarks", &err); dump("chromium", c);
    assert(c.size() == 3 && c[0].folder == "Bookmarks bar" && c[1].folder == "Bookmarks bar / Dev" && c[2].folder == "Other bookmarks");
    auto h = importer::parse_html_file(dir + "/bookmarks.html", &err); dump("html", h);
    assert(h.size() == 3 && h[1].folder == "Toolbar / News & Stuff" && h[1].title == "A & B" && h[2].folder == "Toolbar");
    auto f = importer::parse_firefox(dir + "/places.sqlite", &err); dump("firefox", f);
    assert(f.size() == 2);
    if (argc < 2) {
        assert(h[0].title == "&lt;b&gt;");                        // decoded once, not twice
        for (auto &b : f) assert(!b.title.empty() && b.folder.find("job") == std::string::npos);  // tag copies skipped
    }
    assert((f[0].folder == "Bookmarks Toolbar / Work") != (f[1].folder == "Bookmarks Toolbar / Work")); assert(f[0].folder == "Other Bookmarks" || f[1].folder == "Other Bookmarks");
    Store s; assert(s.open(":memory:"));
    assert(s.import_bookmarks(c) == 3); assert(s.import_bookmarks(c) == 0);
    Bookmark b; auto all = s.bookmarks_full(); assert(s.get_bookmark(all[0].id, &b));
    assert(s.update_bookmark(b.id, "Renamed", b.uri, "X")); s.get_bookmark(b.id, &b); assert(b.title == "Renamed" && b.folder == "X");
    s.delete_bookmark(b.id); assert(s.count_bookmarks() == 2);
    std::puts("ALL OK");
}
