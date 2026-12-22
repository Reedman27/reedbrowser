// SPDX-License-Identifier: AGPL-3.0-only
// Tests for src/store.hpp: the session must survive failed writes, old databases must be upgraded.
#include <cstdio>
#include <cstdlib>
#include <string>

#include <glib.h>
#include <glib/gstdio.h>

#include "store.hpp"

static int failures = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }
static void sql(const std::string &path, const char *statement) {
    sqlite3 *db = nullptr;
    sqlite3_open(path.c_str(), &db);
    char *err = nullptr;
    if (sqlite3_exec(db, statement, nullptr, nullptr, &err) != SQLITE_OK) { printf("FAIL  %s: %s\n", statement, err); ++failures; }
    sqlite3_free(err);
    sqlite3_close(db);
}

int main() {
    char *dir = g_dir_make_tmp("reed-store-XXXXXX", nullptr);
    const std::string path = std::string(dir) + "/t.sqlite3";
    int active = -1;

    // A 0.7.0 database: the session table has no title column.
    sql(path, "CREATE TABLE session(pos INTEGER PRIMARY KEY, uri TEXT NOT NULL, active INTEGER NOT NULL DEFAULT 0);"
              "INSERT INTO session VALUES(0,'https://a.example/',0),(1,'https://b.example/',1);");
    {
        Store s;
        check(s.open(path), "opens an old database");
        auto t = s.load_session(&active);
        check(t.size() == 2 && t[1].uri == "https://b.example/" && t[1].title.empty() && active == 1, "old session is still readable");
        check(s.save_session({{"https://a.example/", "A"}, {"", ""}, {"https://c.example/", "C \xe6\x97\xa5"}}, 2), "saves a session");
        t = s.load_session(&active);
        check(t.size() == 3 && t[2].title == "C \xe6\x97\xa5" && t[1].uri.empty() && active == 2, "session round trip keeps order, titles and active tab");
    }

    // A write that fails halfway (disk full, crash) must leave the previous session untouched.
    sql(path, "CREATE TRIGGER boom BEFORE INSERT ON session WHEN NEW.pos=1 BEGIN SELECT RAISE(ABORT,'disk full'); END;");
    {
        Store s;
        s.open(path);
        check(!s.save_session({{"https://x.example/", "X"}, {"https://y.example/", "Y"}}, 0), "a failed save is reported");
        auto t = s.load_session(&active);
        check(t.size() == 3 && t[0].uri == "https://a.example/", "a failed save keeps the old session");
    }

    {
        Store s;
        s.open(path);
        s.record_visit("https://n.example/", "https://n.example/");  // title not known yet
        s.record_visit("Other", "https://o.example/");
        s.update_visit_title("https://n.example/", "Late title");
        s.update_visit_title("https://o.example/", "");
        auto h = s.history("");
        bool late = false, other = false;
        for (auto &r : h) { late |= r.uri == "https://n.example/" && r.title == "Late title"; other |= r.uri == "https://o.example/" && r.title == "Other"; }
        check(late, "a title that arrives after the visit is stored");
        check(other, "an empty title does not erase a known one");
    }
    for (const char *suffix : {"", "-wal", "-shm"}) g_unlink((path + suffix).c_str());
    g_rmdir(dir);
    g_free(dir);
    return failures ? 1 : 0;
}
