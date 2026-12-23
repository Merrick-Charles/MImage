#pragma once
#include "Database.h"
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

namespace mimage::data {

// One short-lived connection per undo action. TEMP tables keep the exact rows
// (including UUIDs and metadata) without locking the library during the grace period.
class IndexRemoval {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    std::vector<int64_t> ids;
    int64_t album;
    bool removed = false;

    bool Exec(const char* sql) const {
        return sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    bool SnapshotAndRemove() {
        if (!Exec("CREATE TEMP TABLE removal_ids(id INTEGER PRIMARY KEY)")) return false;
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db.get(), "INSERT INTO removal_ids VALUES (?)", -1, &raw, nullptr) != SQLITE_OK)
            return false;
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
        for (auto id : ids) {
            if (sqlite3_bind_int64(raw, 1, id) != SQLITE_OK || sqlite3_step(raw) != SQLITE_DONE ||
                sqlite3_reset(raw) != SQLITE_OK) return false;
        }
        if (album > 0) {
            sqlite3_stmt* snapshot = nullptr;
            if (sqlite3_prepare_v2(db.get(),
                "CREATE TEMP TABLE saved_links AS SELECT * FROM album_images "
                "WHERE album_id=? AND image_id IN removal_ids", -1, &snapshot, nullptr) != SQLITE_OK)
                return false;
            stmt.reset(snapshot);
            if (sqlite3_bind_int64(snapshot, 1, album) != SQLITE_OK || sqlite3_step(snapshot) != SQLITE_DONE)
                return false;
            if (!Exec(R"sql(
                CREATE TEMP TABLE saved_covers AS SELECT id, cover_image_id FROM albums
                    WHERE (id, cover_image_id) IN (SELECT album_id, image_id FROM saved_links);
                UPDATE albums SET cover_image_id=NULL WHERE id IN (SELECT id FROM saved_covers);
                DELETE FROM album_images WHERE (album_id,image_id) IN
                    (SELECT album_id,image_id FROM saved_links);
            )sql")) return false;
        } else if (!Exec(R"sql(
            CREATE TEMP TABLE saved_images AS SELECT * FROM images WHERE id IN removal_ids;
            CREATE TEMP TABLE saved_links AS SELECT * FROM album_images WHERE image_id IN removal_ids;
            CREATE TEMP TABLE saved_tags AS SELECT * FROM image_tags WHERE image_id IN removal_ids;
            CREATE TEMP TABLE saved_covers AS SELECT id,cover_image_id FROM albums WHERE cover_image_id IN removal_ids;
            DELETE FROM images WHERE id IN removal_ids;
        )sql")) return false;
        // A stale selection must never produce a partial deletion.
        return sqlite3_changes64(db.get()) == static_cast<sqlite3_int64>(ids.size());
    }

    bool Restore() {
        // Never replace a newly indexed photo or a newly selected album cover.
        if (album <= 0) {
            // table_info omits generated columns (notably library_sort_time).
            sqlite3_stmt* raw = nullptr;
            if (sqlite3_prepare_v2(db.get(), "PRAGMA main.table_info(images)", -1, &raw, nullptr) != SQLITE_OK)
                return false;
            std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
            std::string columns;
            int rc;
            while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
                auto name = reinterpret_cast<const char*>(sqlite3_column_text(raw, 1));
                if (!name) return false;
                auto quoted = sqlite3_mprintf("\"%w\"", name);
                if (!quoted) return false;
                if (!columns.empty()) columns += ',';
                columns += quoted;
                sqlite3_free(quoted);
            }
            if (rc != SQLITE_DONE || columns.empty()) return false;
            const auto insert = "INSERT INTO images (" + columns + ") SELECT " + columns + " FROM saved_images";
            if (!Exec(insert.c_str()) || !Exec("INSERT INTO image_tags SELECT * FROM saved_tags "
                    "WHERE tag_id IN (SELECT id FROM tags)")) return false;
        }
        return Exec(R"sql(
            INSERT OR IGNORE INTO album_images SELECT * FROM saved_links;
            UPDATE albums SET cover_image_id=(SELECT cover_image_id FROM saved_covers WHERE id=albums.id)
                WHERE cover_image_id IS NULL AND id IN (SELECT id FROM saved_covers);
        )sql");
    }

public:
    IndexRemoval(std::vector<int64_t> selection, int64_t albumId)
        : ids(std::move(selection)), album(albumId) {
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }

    const auto& Ids() const { return ids; }
    bool AlbumOnly() const { return album > 0; }

    bool Apply(bool undo) {
        if (undo != removed || ids.empty() || ids.front() <= 0) return false;
        if (!undo) db.reset(Database::Instance().OpenWriteConnection());
        if (!db || !Exec("BEGIN IMMEDIATE")) return false;
        if (!(undo ? Restore() : SnapshotAndRemove()) || !Exec("COMMIT")) {
            Exec("ROLLBACK");
            return false;
        }
        removed = !undo;
        if (undo) db.reset();
        return true;
    }
};

} // namespace mimage::data
