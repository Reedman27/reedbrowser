// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
// Persistent browser data: history, bookmarks, per-site zoom, session, downloads.
#pragma once

#include <sqlite3.h>

#include <string>
#include <vector>

struct Row {
    long long id = 0;
    std::string title, uri;
    long long visited = 0;  // unix seconds; only filled in by history()
};

struct Bookmark {
    long long id = 0;
    std::string title, uri, folder;
};

struct HistoryItem {
    long long id = 0;
    std::string title, uri;
    long long visited = 0;  // unix seconds
    int visits = 0;
};

struct SessionTab {
    std::string uri, title;  // an empty uri is a new-tab page
};

struct DownloadRow {
    std::string name, path, state;
};

class Store {
public:
    bool open(const std::string &path) {
        if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
            if (db_) sqlite3_close(db_);
            db_ = nullptr;
            return false;
        }
        sqlite3_busy_timeout(db_, 2000);
        exec("PRAGMA journal_mode=WAL;");
        exec("PRAGMA synchronous=NORMAL;");
        exec("CREATE TABLE IF NOT EXISTS history(id INTEGER PRIMARY KEY, title TEXT NOT NULL, uri TEXT NOT NULL, visited INTEGER NOT NULL);");
        exec("CREATE INDEX IF NOT EXISTS history_visited ON history(visited DESC);");
        exec("CREATE TABLE IF NOT EXISTS bookmarks(id INTEGER PRIMARY KEY, title TEXT NOT NULL, uri TEXT NOT NULL UNIQUE, created INTEGER NOT NULL);");
        exec("ALTER TABLE bookmarks ADD COLUMN folder TEXT NOT NULL DEFAULT '';");  // fails harmlessly if present
        exec("CREATE TABLE IF NOT EXISTS meta(k TEXT PRIMARY KEY, v TEXT NOT NULL);");
        exec("CREATE TABLE IF NOT EXISTS zoom(host TEXT PRIMARY KEY, level REAL NOT NULL);");
        exec("CREATE TABLE IF NOT EXISTS session(pos INTEGER PRIMARY KEY, uri TEXT NOT NULL, active INTEGER NOT NULL DEFAULT 0);");
        exec("ALTER TABLE session ADD COLUMN title TEXT NOT NULL DEFAULT '';");  // fails harmlessly if present
        exec("CREATE TABLE IF NOT EXISTS site_permissions(origin TEXT NOT NULL, kind TEXT NOT NULL, allow INTEGER NOT NULL, PRIMARY KEY(origin, kind));");
        exec("CREATE INDEX IF NOT EXISTS history_uri ON history(uri);");
        exec("CREATE TABLE IF NOT EXISTS downloads(id INTEGER PRIMARY KEY, name TEXT NOT NULL, path TEXT NOT NULL, state TEXT NOT NULL, finished INTEGER NOT NULL);");
        exec("DELETE FROM history WHERE id NOT IN (SELECT id FROM history ORDER BY visited DESC LIMIT 20000);");
        return true;
    }
    ~Store() { if (db_) sqlite3_close(db_); }

    // ---- history
    void record_visit(const std::string &title, const std::string &uri) {
        // Same page as the latest entry (reload, redirect settle): refresh it, don't duplicate.
        sqlite3_stmt *st = prep("SELECT id, uri FROM history ORDER BY visited DESC, id DESC LIMIT 1");
        long long last = 0; std::string last_uri;
        if (st && sqlite3_step(st) == SQLITE_ROW) { last = sqlite3_column_int64(st, 0); last_uri = text(st, 1); }
        sqlite3_finalize(st);
        if (last && last_uri == uri) {
            st = prep("UPDATE history SET title=?, visited=strftime('%s','now') WHERE id=?");
            if (st) { bind(st, 1, title); sqlite3_bind_int64(st, 2, last); sqlite3_step(st); }
            sqlite3_finalize(st);
            return;
        }
        st = prep("INSERT INTO history(title,uri,visited) VALUES(?,?,strftime('%s','now'))");
        if (st) { bind(st, 1, title.empty() ? uri : title); bind(st, 2, uri); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    // The title usually arrives after the visit was recorded: put it on the newest entry for that page.
    void update_visit_title(const std::string &uri, const std::string &title) {
        if (title.empty()) return;
        sqlite3_stmt *st = prep("UPDATE history SET title=?1 WHERE id=(SELECT id FROM history WHERE uri=?2 ORDER BY visited DESC, id DESC LIMIT 1) AND title<>?1");
        if (st) { bind(st, 1, title); bind(st, 2, uri); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    std::vector<Row> history(const std::string &filter, int limit = 500) {
        std::vector<Row> out;
        sqlite3_stmt *st = prep("SELECT id,title,uri,visited FROM history WHERE title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\' ORDER BY visited DESC, id DESC LIMIT ?2");
        if (!st) return out;
        bind(st, 1, like(filter));
        sqlite3_bind_int(st, 2, limit);
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2), sqlite3_column_int64(st, 3)});
        sqlite3_finalize(st);
        return out;
    }
    std::vector<Row> recent_unique(int limit) {
        std::vector<Row> out;
        sqlite3_stmt *st = prep("SELECT MAX(id),title,uri FROM history GROUP BY uri ORDER BY MAX(visited) DESC, MAX(id) DESC LIMIT ?1");
        if (!st) return out;
        sqlite3_bind_int(st, 1, limit);
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2)});
        sqlite3_finalize(st);
        return out;
    }
    void delete_history(long long id) { run1("DELETE FROM history WHERE id=?", id); }
    // One row per URL: latest title and visit, and how many times it was visited.
    std::vector<HistoryItem> history_items(const std::string &filter, int limit, long long since = 0) {
        std::vector<HistoryItem> out;
        sqlite3_stmt *st = prep("SELECT MAX(id), title, uri, MAX(visited), COUNT(*) FROM history WHERE (title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\') AND visited >= ?3 "
                                "GROUP BY uri ORDER BY MAX(visited) DESC LIMIT ?2");
        if (!st) return out;
        bind(st, 1, like(filter));
        sqlite3_bind_int(st, 2, limit);
        sqlite3_bind_int64(st, 3, since);
        while (sqlite3_step(st) == SQLITE_ROW)
            out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2), sqlite3_column_int64(st, 3), sqlite3_column_int(st, 4)});
        sqlite3_finalize(st);
        return out;
    }
    std::vector<long long> visit_times(const std::string &uri) {
        std::vector<long long> out;
        sqlite3_stmt *st = prep("SELECT visited FROM history WHERE uri=? ORDER BY visited DESC LIMIT 500");
        if (!st) return out;
        bind(st, 1, uri);
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back(sqlite3_column_int64(st, 0));
        sqlite3_finalize(st);
        return out;
    }
    void delete_history_uri(const std::string &uri) {
        sqlite3_stmt *st = prep("DELETE FROM history WHERE uri=?");
        if (st) { bind(st, 1, uri); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    void delete_history_range(long long from, long long to) {
        sqlite3_stmt *st = prep("DELETE FROM history WHERE visited >= ? AND visited <= ?");
        if (st) { sqlite3_bind_int64(st, 1, from); sqlite3_bind_int64(st, 2, to); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    // Address-bar suggestions: bookmarks first, then the most visited/recent history matches.
    std::vector<Row> suggest(const std::string &text_in, int limit) {
        std::vector<Row> out;
        if (text_in.empty()) return out;
        sqlite3_stmt *st = prep("SELECT id,title,uri FROM ("
                                " SELECT id, title, uri, 1000000 AS score FROM bookmarks WHERE title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\'"
                                " UNION ALL"
                                " SELECT MAX(id), title, uri, COUNT(*) * 10 + MAX(visited) / 86400 AS score FROM history WHERE title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\' GROUP BY uri"
                                ") GROUP BY uri ORDER BY MAX(score) DESC LIMIT ?2");
        if (!st) return out;
        bind(st, 1, like(text_in));
        sqlite3_bind_int(st, 2, limit);
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2)});
        sqlite3_finalize(st);
        return out;
    }
    void clear_history() { exec("DELETE FROM history;"); }

    // ---- bookmarks
    bool is_bookmarked(const std::string &uri) {
        sqlite3_stmt *st = prep("SELECT 1 FROM bookmarks WHERE uri=?");
        bool yes = false;
        if (st) { bind(st, 1, uri); yes = sqlite3_step(st) == SQLITE_ROW; }
        sqlite3_finalize(st);
        return yes;
    }
    void add_bookmark(const std::string &title, const std::string &uri) {
        sqlite3_stmt *st = prep("INSERT OR IGNORE INTO bookmarks(title,uri,created) VALUES(?,?,strftime('%s','now'))");
        if (st) { bind(st, 1, title.empty() ? uri : title); bind(st, 2, uri); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    void remove_bookmark_uri(const std::string &uri) {
        sqlite3_stmt *st = prep("DELETE FROM bookmarks WHERE uri=?");
        if (st) { bind(st, 1, uri); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    void delete_bookmark(long long id) { run1("DELETE FROM bookmarks WHERE id=?", id); }
    // Returns the new id, or 0 if the URL is already bookmarked.
    long long add_bookmark_in(const std::string &title, const std::string &uri, const std::string &folder) {
        sqlite3_stmt *st = prep("INSERT OR IGNORE INTO bookmarks(title,uri,folder,created) VALUES(?,?,?,strftime('%s','now'))");
        long long id = 0;
        if (st) { bind(st, 1, title.empty() ? uri : title); bind(st, 2, uri); bind(st, 3, folder); if (sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) > 0) id = sqlite3_last_insert_rowid(db_); }
        sqlite3_finalize(st);
        return id;
    }
    std::vector<Row> bookmarks(const std::string &filter = "") {
        std::vector<Row> out;
        sqlite3_stmt *st = prep("SELECT id,title,uri FROM bookmarks WHERE title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\' ORDER BY title COLLATE NOCASE");
        if (!st) return out;
        bind(st, 1, like(filter));
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2)});
        sqlite3_finalize(st);
        return out;
    }

    std::vector<Bookmark> bookmarks_full(const std::string &filter = "") {
        std::vector<Bookmark> out;
        sqlite3_stmt *st = prep("SELECT id,title,uri,folder FROM bookmarks WHERE title LIKE ?1 ESCAPE '\\' OR uri LIKE ?1 ESCAPE '\\' OR folder LIKE ?1 ESCAPE '\\' ORDER BY folder COLLATE NOCASE, title COLLATE NOCASE");
        if (!st) return out;
        bind(st, 1, like(filter));
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({sqlite3_column_int64(st, 0), text(st, 1), text(st, 2), text(st, 3)});
        sqlite3_finalize(st);
        return out;
    }
    bool get_bookmark(long long id, Bookmark *out) {
        sqlite3_stmt *st = prep("SELECT id,title,uri,folder FROM bookmarks WHERE id=?");
        bool ok = false;
        if (st) { sqlite3_bind_int64(st, 1, id); if (sqlite3_step(st) == SQLITE_ROW) { *out = {sqlite3_column_int64(st, 0), text(st, 1), text(st, 2), text(st, 3)}; ok = true; } }
        sqlite3_finalize(st);
        return ok;
    }
    // Returns false if the URL is already used by a different bookmark.
    bool update_bookmark(long long id, const std::string &title, const std::string &uri, const std::string &folder) {
        sqlite3_stmt *st = prep("UPDATE bookmarks SET title=?, uri=?, folder=? WHERE id=?");
        bool ok = false;
        if (st) { bind(st, 1, title.empty() ? uri : title); bind(st, 2, uri); bind(st, 3, folder); sqlite3_bind_int64(st, 4, id); ok = sqlite3_step(st) == SQLITE_DONE; }
        sqlite3_finalize(st);
        return ok;
    }
    // Bulk import in one transaction. Existing URLs are kept. Returns number of new bookmarks.
    int import_bookmarks(const std::vector<Bookmark> &items) {
        int before = count_bookmarks();
        exec("BEGIN;");
        for (const auto &it : items) {
            sqlite3_stmt *st = prep("INSERT OR IGNORE INTO bookmarks(title,uri,folder,created) VALUES(?,?,?,strftime('%s','now'))");
            if (!st) continue;
            bind(st, 1, it.title.empty() ? it.uri : it.title); bind(st, 2, it.uri); bind(st, 3, it.folder);
            sqlite3_step(st); sqlite3_finalize(st);
        }
        exec("COMMIT;");
        return count_bookmarks() - before;
    }
    int count_bookmarks() {
        sqlite3_stmt *st = prep("SELECT COUNT(*) FROM bookmarks");
        int n = 0;
        if (st && sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
        return n;
    }
    std::string meta(const std::string &k) {
        sqlite3_stmt *st = prep("SELECT v FROM meta WHERE k=?");
        std::string v;
        if (st) { bind(st, 1, k); if (sqlite3_step(st) == SQLITE_ROW) v = text(st, 0); }
        sqlite3_finalize(st);
        return v;
    }
    void set_meta(const std::string &k, const std::string &v) {
        sqlite3_stmt *st = prep("INSERT OR REPLACE INTO meta(k,v) VALUES(?,?)");
        if (st) { bind(st, 1, k); bind(st, 2, v); sqlite3_step(st); }
        sqlite3_finalize(st);
    }

    // ---- site permissions: 1 = allow, 0 = block, -1 = ask
    int site_permission(const std::string &origin, const std::string &kind) {
        sqlite3_stmt *st = prep("SELECT allow FROM site_permissions WHERE origin=? AND kind=?");
        int v = -1;
        if (st) { bind(st, 1, origin); bind(st, 2, kind); if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0); }
        sqlite3_finalize(st);
        return v;
    }
    void set_site_permission(const std::string &origin, const std::string &kind, int allow) {
        sqlite3_stmt *st = allow < 0 ? prep("DELETE FROM site_permissions WHERE origin=?1 AND kind=?2")
                                     : prep("INSERT OR REPLACE INTO site_permissions(origin,kind,allow) VALUES(?1,?2,?3)");
        if (!st) return;
        bind(st, 1, origin); bind(st, 2, kind);
        if (allow >= 0) sqlite3_bind_int(st, 3, allow);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    struct SitePermission { std::string origin, kind; int allow; };
    std::vector<SitePermission> site_permissions() {
        std::vector<SitePermission> out;
        sqlite3_stmt *st = prep("SELECT origin,kind,allow FROM site_permissions ORDER BY origin, kind");
        if (!st) return out;
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({text(st, 0), text(st, 1), sqlite3_column_int(st, 2)});
        sqlite3_finalize(st);
        return out;
    }

    // ---- zoom
    double zoom_for(const std::string &host) {
        double level = 1.0;
        sqlite3_stmt *st = prep("SELECT level FROM zoom WHERE host=?");
        if (st) { bind(st, 1, host); if (sqlite3_step(st) == SQLITE_ROW) level = sqlite3_column_double(st, 0); }
        sqlite3_finalize(st);
        return level;
    }
    void set_zoom(const std::string &host, double level) {
        sqlite3_stmt *st = (level > 0.99 && level < 1.01) ? prep("DELETE FROM zoom WHERE host=?1")
                                                         : prep("INSERT OR REPLACE INTO zoom(host,level) VALUES(?1,?2)");
        if (!st) return;
        bind(st, 1, host);
        if (sqlite3_bind_parameter_count(st) > 1) sqlite3_bind_double(st, 2, level);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }

    // ---- session
    // All or nothing: the old session is only replaced once every new row is written, so a crash or a
    // full disk in the middle leaves the previous one intact. Returns false if nothing was changed.
    bool save_session(const std::vector<SessionTab> &tabs, int active) {
        if (!db_ || sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return false;
        bool ok = sqlite3_exec(db_, "DELETE FROM session;", nullptr, nullptr, nullptr) == SQLITE_OK;
        sqlite3_stmt *st = ok ? prep("INSERT INTO session(pos,uri,active,title) VALUES(?,?,?,?)") : nullptr;
        ok = ok && st;
        for (size_t i = 0; ok && i < tabs.size(); ++i) {
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, static_cast<int>(i));
            bind(st, 2, tabs[i].uri);
            sqlite3_bind_int(st, 3, static_cast<int>(i) == active ? 1 : 0);
            bind(st, 4, tabs[i].title);
            ok = sqlite3_step(st) == SQLITE_DONE;
        }
        sqlite3_finalize(st);
        ok = ok && sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!ok) exec("ROLLBACK;");
        return ok;
    }
    std::vector<SessionTab> load_session(int *active) {
        std::vector<SessionTab> out;
        *active = 0;
        sqlite3_stmt *st = prep("SELECT uri,active,title FROM session ORDER BY pos");
        if (!st) return out;
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (sqlite3_column_int(st, 1)) *active = static_cast<int>(out.size());
            out.push_back({text(st, 0), text(st, 2)});
        }
        sqlite3_finalize(st);
        return out;
    }

    // ---- downloads
    void add_download(const std::string &name, const std::string &path, const std::string &state) {
        sqlite3_stmt *st = prep("INSERT INTO downloads(name,path,state,finished) VALUES(?,?,?,strftime('%s','now'))");
        if (st) { bind(st, 1, name); bind(st, 2, path); bind(st, 3, state); sqlite3_step(st); }
        sqlite3_finalize(st);
        exec("DELETE FROM downloads WHERE id NOT IN (SELECT id FROM downloads ORDER BY id DESC LIMIT 100);");
    }
    std::vector<DownloadRow> recent_downloads(int limit) {
        std::vector<DownloadRow> out;
        sqlite3_stmt *st = prep("SELECT name,path,state FROM downloads ORDER BY id DESC LIMIT ?");
        if (!st) return out;
        sqlite3_bind_int(st, 1, limit);
        while (sqlite3_step(st) == SQLITE_ROW) out.push_back({text(st, 0), text(st, 1), text(st, 2)});
        sqlite3_finalize(st);
        return out;
    }
    void clear_downloads() { exec("DELETE FROM downloads;"); }

private:
    sqlite3 *db_ = nullptr;

    void exec(const char *sql) { if (db_) sqlite3_exec(db_, sql, nullptr, nullptr, nullptr); }
    sqlite3_stmt *prep(const char *sql) {
        sqlite3_stmt *st = nullptr;
        if (!db_ || sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return nullptr;
        return st;
    }
    static void bind(sqlite3_stmt *st, int i, const std::string &s) { sqlite3_bind_text(st, i, s.c_str(), -1, SQLITE_TRANSIENT); }
    static std::string text(sqlite3_stmt *st, int col) {
        const unsigned char *t = sqlite3_column_text(st, col);
        return t ? reinterpret_cast<const char *>(t) : "";
    }
    void run1(const char *sql, long long id) {
        sqlite3_stmt *st = prep(sql);
        if (st) { sqlite3_bind_int64(st, 1, id); sqlite3_step(st); }
        sqlite3_finalize(st);
    }
    static std::string like(const std::string &f) {
        std::string r = "%";
        for (char c : f) { if (c == '%' || c == '_' || c == '\\') r.push_back('\\'); r.push_back(c); }
        return r + "%";
    }
};
