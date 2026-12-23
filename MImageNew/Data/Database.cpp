// [主要功能]: SQLite 数据库连接、建表与执行核心逻辑
#include "pch.h"
#include "Database.h"
#include "PhotoDatePolicy.h"

namespace mimage::data {
namespace {

constexpr int CurrentSchemaVersion = 8;

bool HasFts5(sqlite3* db) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA module_list;", -1, &statement, nullptr) != SQLITE_OK) return false;
    bool available = false;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        if (name && std::strcmp(name, "fts5") == 0) { available = true; break; }
    }
    sqlite3_finalize(statement);
    return available;
}

bool HasSchemaObject(sqlite3* db, const char* name, const char* type) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE name=? AND type=?", -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, type, -1, SQLITE_STATIC);
    const bool found = sqlite3_step(statement) == SQLITE_ROW;
    sqlite3_finalize(statement);
    return found;
}

constexpr const char* BaseSchema = R"SQL(
    CREATE TABLE IF NOT EXISTS images (
        id              INTEGER PRIMARY KEY AUTOINCREMENT,
        file_path       TEXT    NOT NULL UNIQUE,
        filename        TEXT    NOT NULL,
        file_size       INTEGER NOT NULL DEFAULT 0,
        file_hash       TEXT,
        width           INTEGER NOT NULL DEFAULT 0,
        height          INTEGER NOT NULL DEFAULT 0,
        date_taken      TEXT,
        date_added      TEXT    NOT NULL,
        camera_model    TEXT,
        lens            TEXT,
        focal_length    TEXT,
        exposure_time   TEXT,
        iso             INTEGER,
        aperture        TEXT,
        gps_latitude    REAL,
        gps_longitude   REAL,
        location_name   TEXT,
        thumbnail_path  TEXT,
        favorite        INTEGER NOT NULL DEFAULT 0,
        modified_at     TEXT,
        orientation     INTEGER NOT NULL DEFAULT 1
    );

    CREATE TABLE IF NOT EXISTS tags (
        id   INTEGER PRIMARY KEY AUTOINCREMENT,
        name TEXT NOT NULL UNIQUE
    );
    CREATE TABLE IF NOT EXISTS image_tags (
        image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
        tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
        PRIMARY KEY (image_id, tag_id)
    );
    CREATE TABLE IF NOT EXISTS albums (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        name TEXT NOT NULL,
        cover_image_id INTEGER REFERENCES images(id) ON DELETE SET NULL,
        created_at TEXT NOT NULL
    );
    CREATE TABLE IF NOT EXISTS album_images (
        album_id INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE,
        image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
        added_at TEXT NOT NULL,
        PRIMARY KEY (album_id, image_id)
    );
    CREATE TABLE IF NOT EXISTS locations (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        latitude REAL NOT NULL,
        longitude REAL NOT NULL,
        city TEXT,
        country TEXT,
        geohash TEXT
    );

    CREATE TABLE IF NOT EXISTS library_identity (
        key   TEXT PRIMARY KEY,
        value TEXT NOT NULL
    );
)SQL";

constexpr const char* BaseIndexes = R"SQL(
    CREATE INDEX IF NOT EXISTS idx_images_date_taken ON images(date_taken);
    CREATE INDEX IF NOT EXISTS idx_images_modified_at ON images(modified_at);
    CREATE INDEX IF NOT EXISTS idx_images_favorite ON images(favorite);
    CREATE INDEX IF NOT EXISTS idx_images_location ON images(location_name);
    CREATE INDEX IF NOT EXISTS idx_images_file_path ON images(file_path);
    CREATE INDEX IF NOT EXISTS idx_images_file_hash ON images(file_hash);
    CREATE INDEX IF NOT EXISTS idx_images_file_size ON images(file_size);
    CREATE INDEX IF NOT EXISTS idx_images_date_added ON images(date_added);
    CREATE INDEX IF NOT EXISTS idx_album_images_album ON album_images(album_id);
    CREATE INDEX IF NOT EXISTS idx_album_images_image ON album_images(image_id);
    CREATE INDEX IF NOT EXISTS idx_image_tags_tag ON image_tags(tag_id);
    CREATE INDEX IF NOT EXISTS idx_locations_coords ON locations(latitude, longitude);
)SQL";

constexpr const char* FtsSchema = R"SQL(
    CREATE VIRTUAL TABLE IF NOT EXISTS images_fts USING fts5(
        filename,
        location_name,
        camera_model,
        content='images',
        content_rowid='id'
    );
    CREATE TRIGGER IF NOT EXISTS images_ai AFTER INSERT ON images BEGIN
        INSERT INTO images_fts(rowid, filename, location_name, camera_model)
        VALUES (new.id, new.filename, new.location_name, new.camera_model);
    END;
    CREATE TRIGGER IF NOT EXISTS images_ad AFTER DELETE ON images BEGIN
        INSERT INTO images_fts(images_fts, rowid, filename, location_name, camera_model)
        VALUES ('delete', old.id, old.filename, old.location_name, old.camera_model);
    END;
    CREATE TRIGGER IF NOT EXISTS images_au AFTER UPDATE ON images BEGIN
        INSERT INTO images_fts(images_fts, rowid, filename, location_name, camera_model)
        VALUES ('delete', old.id, old.filename, old.location_name, old.camera_model);
        INSERT INTO images_fts(rowid, filename, location_name, camera_model)
        VALUES (new.id, new.filename, new.location_name, new.camera_model);
    END;
)SQL";

}

/**
 * @brief 获取 Database 单例实例的实现。通过静态局部变量保证线程安全的懒汉式初始化。
 * @return Database& 单例实例引用
 */
Database& Database::Instance() {
    static Database instance;
    return instance;
}

/**
 * @brief 析构函数，在对象销毁时自动调用 Close() 释放数据库连接。
 */
Database::~Database() {
    Close();
}

/**
 * @brief 执行数据库初始化，包括多线程防护、设置优化模式（如 WAL 和同步机制），并最终创建数据库表结构。
 * @param dbPath 数据库文件的存储路径。
 * @return bool 初始化及建表完全成功返回 true，发生任何错误则返回 false。
 */
bool Database::Initialize(const std::wstring& dbPath) {
    // 互斥锁保护，防止多线程重复初始化
    std::lock_guard lock(m_mutex);

    // Guard against double-initialization
    if (m_db) {
        return true;
    }

    std::string pathUtf8 = winrt::to_string(dbPath);
    // 以读写模式打开或创建数据库，并开启完整互斥锁以支持多线程并发
    int rc = sqlite3_open_v2(pathUtf8.c_str(), &m_db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);

    if (rc != SQLITE_OK) {
        m_lastError = "sqlite3_open_v2 failed: " + std::to_string(rc);
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }

    sqlite3_busy_timeout(m_db, 5000);

    // 执行 PRAGMA 优化语句，开启 WAL (预写日志) 模式以极大提高并发写入性能
    CheckPragmaError(m_db,
        sqlite3_exec(m_db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr),
        "journal_mode=WAL", m_lastError);
    CheckPragmaError(m_db,
        sqlite3_exec(m_db, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr),
        "synchronous=NORMAL", m_lastError);
    CheckPragmaError(m_db,
        sqlite3_exec(m_db, "PRAGMA cache_size=-8000;", nullptr, nullptr, nullptr),
        "cache_size=-8000", m_lastError);
    CheckPragmaError(m_db,
        sqlite3_exec(m_db, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr),
        "foreign_keys=ON", m_lastError);
    CheckPragmaError(m_db,
        sqlite3_exec(m_db, "PRAGMA mmap_size=268435456;", nullptr, nullptr, nullptr),
        "mmap_size=268435456", m_lastError);

    if (!CreateTables()) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

// 打开独立只读连接，调用方持有其完整生命周期和取消处理器。
sqlite3* Database::OpenReadConnection() {
    std::lock_guard lock(m_mutex);
    if (!m_db) return nullptr;
    const char* path = sqlite3_db_filename(m_db, "main");
    if (!path || !*path) return nullptr;
    sqlite3* reader = nullptr;
    const int rc = sqlite3_open_v2(path, &reader,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK) {
        sqlite3_close(reader);
        return nullptr;
    }
    sqlite3_busy_timeout(reader, 5000);
    return reader;
}

// 打开独立写连接，调用方持有其完整生命周期（通过 sqlite3_close 关闭）。
sqlite3* Database::OpenWriteConnection() {
    std::lock_guard lock(m_mutex);
    if (!m_db) return nullptr;
    const char* path = sqlite3_db_filename(m_db, "main");
    if (!path || !*path) return nullptr;
    sqlite3* writer = nullptr;
    const int rc = sqlite3_open_v2(path, &writer,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK) {
        sqlite3_close(writer);
        return nullptr;
    }
    sqlite3_busy_timeout(writer, 5000);
    if (sqlite3_exec(writer, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr) != SQLITE_OK ||
        sqlite3_exec(writer, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr) != SQLITE_OK ||
        sqlite3_exec(writer, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(writer);
        return nullptr;
    }
    return writer;
}

std::optional<std::string> Database::GetLibraryIdentity(const std::string& key) {
    std::lock_guard lock(m_mutex);
    if (!m_db || key.empty()) return std::nullopt;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT value FROM library_identity WHERE key = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;
    sqlite3_bind_text(stmt, 1, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
    std::optional<std::string> value;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        if (txt) value = txt;
    }
    sqlite3_finalize(stmt);
    return value;
}

bool Database::SetLibraryIdentity(const std::string& key, const std::string& value) {
    std::lock_guard lock(m_mutex);
    if (!m_db || key.empty()) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "INSERT INTO library_identity(key, value) VALUES(?, ?) "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(stmt, 1, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 安全地关闭当前打开的 SQLite 数据库句柄，并清空指针状态。使用互斥锁保证线程安全。
 */
void Database::Close() {
    std::lock_guard lock(m_mutex);
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool Database::ExecuteSql(const char* sql, const char* context) {
    char* error = nullptr;
    const int rc = sqlite3_exec(m_db, sql, nullptr, nullptr, &error);
    if (rc == SQLITE_OK) {
        return true;
    }

    m_lastError = std::string(context) + ": " +
        (error ? error : sqlite3_errmsg(m_db));
    OutputDebugStringA((m_lastError + "\n").c_str());
    sqlite3_free(error);
    return false;
}

int Database::UserVersion() const {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "PRAGMA user_version;",
            -1,
            &statement,
            nullptr) != SQLITE_OK) {
        return -1;
    }

    int version = -1;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        version = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    return version;
}

bool Database::ColumnExists(const char* table, const char* column) const {
    const std::string sql = "PRAGMA table_xinfo(" + std::string(table) + ");";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }

    bool found = false;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        auto name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        if (name && std::strcmp(name, column) == 0) {
            found = true;
            break;
        }
    }
    sqlite3_finalize(statement);
    return found;
}

bool Database::ApplyMigration(int fromVersion) {
    if (!ExecuteSql("BEGIN IMMEDIATE;", "begin schema migration")) {
        return false;
    }

    bool success = false;
    if (fromVersion == 0) {
        success = ExecuteSql(BaseSchema, "create base schema");
        if (success && !ColumnExists("images", "modified_at")) {
            success = ExecuteSql(
                "ALTER TABLE images ADD COLUMN modified_at TEXT;",
                "add images.modified_at");
        }
        if (success && !ColumnExists("images", "orientation")) {
            success = ExecuteSql(
                "ALTER TABLE images ADD COLUMN orientation INTEGER NOT NULL DEFAULT 1;",
                "add images.orientation");
        }
        if (success) {
            success = ExecuteSql(BaseIndexes, "create base indexes");
        }
        if (success) {
            success = ExecuteSql("PRAGMA user_version=1;", "set schema version 1");
        }
    }
    else if (fromVersion == 1) {
        const auto indexSql = std::string(
            "CREATE INDEX IF NOT EXISTS idx_images_sort_time_id ON images(") +
            dates::LibrarySortExpression + ", id);PRAGMA user_version=2;";
        success = ExecuteSql(indexSql.c_str(),
            "create timeline sort index");
    }
    else if (fromVersion == 2) {
        success = ExecuteSql(
            "DROP INDEX IF EXISTS idx_images_sort_time_id;",
            "replace timeline sort index");
        if (success && !ColumnExists("images", "sort_time")) {
            const auto columnSql = std::string(
                "ALTER TABLE images ADD COLUMN sort_time TEXT "
                "GENERATED ALWAYS AS (") + dates::LibrarySortExpression + ") VIRTUAL;";
            success = ExecuteSql(columnSql.c_str(),
                "add images.sort_time");
        }
        if (success) {
            success = ExecuteSql(
                "CREATE INDEX IF NOT EXISTS idx_images_sort_time_id "
                "ON images(sort_time, id);"
                "PRAGMA user_version=3;",
            "index images.sort_time");
        }
    }
    else if (fromVersion == 3) {
        success = ExecuteSql(
            "CREATE TABLE IF NOT EXISTS library_roots ("
            "path TEXT PRIMARY KEY NOT NULL,"
            "added_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP"
            ");"
            "PRAGMA user_version=4;",
            "create library roots");
    }
    else if (fromVersion == 4) {
        // A partial latitude/longitude B-tree narrows viewport scans. This is
        // deliberately not an RTree; the second range is a residual predicate.
        success = ExecuteSql(
            "CREATE INDEX IF NOT EXISTS idx_images_map_gps "
            "ON images(gps_latitude,gps_longitude) "
            "WHERE gps_latitude BETWEEN -90 AND 90 AND gps_longitude BETWEEN -180 AND 180 "
            "AND (ABS(gps_latitude)>0.000001 OR ABS(gps_longitude)>0.000001);"
            "PRAGMA user_version=5;", "index map GPS viewport");
    }
    else if (fromVersion == 5) {
        if (!ColumnExists("images", "dominant_color")) {
            success = ExecuteSql(
                "ALTER TABLE images ADD COLUMN dominant_color INTEGER NOT NULL DEFAULT 0;",
                "add images.dominant_color");
        } else {
            success = true;
        }
        if (success) {
            success = ExecuteSql("PRAGMA user_version=6;", "set schema version 6");
        }
    }
    else if (fromVersion == 6) {
        if (!HasFts5(m_db)) {
            // FTS is optional. Disable its triggers while the module is absent;
            // preserve any old index so it can be rebuilt when FTS returns.
            success = ExecuteSql(
                "DROP TRIGGER IF EXISTS images_ai;"
                "DROP TRIGGER IF EXISTS images_ad;"
                "DROP TRIGGER IF EXISTS images_au;"
                "PRAGMA user_version=7;", "defer optional FTS5 migration");
        } else {
        // Migration 6 -> 7 (OPT-15): 升级 images_fts 倒排索引虚拟表，加入 camera_model 并完整重建 FTS5
        success = ExecuteSql(
            "DROP TRIGGER IF EXISTS images_ai;"
            "DROP TRIGGER IF EXISTS images_ad;"
            "DROP TRIGGER IF EXISTS images_au;"
            "DROP TABLE IF EXISTS images_fts;"
            "CREATE VIRTUAL TABLE IF NOT EXISTS images_fts USING fts5("
            "    filename, location_name, camera_model,"
            "    content='images', content_rowid='id'"
            ");"
            "CREATE TRIGGER IF NOT EXISTS images_ai AFTER INSERT ON images BEGIN "
            "    INSERT INTO images_fts(rowid, filename, location_name, camera_model) "
            "    VALUES (new.id, new.filename, new.location_name, new.camera_model); "
            "END;"
            "CREATE TRIGGER IF NOT EXISTS images_ad AFTER DELETE ON images BEGIN "
            "    INSERT INTO images_fts(images_fts, rowid, filename, location_name, camera_model) "
            "    VALUES ('delete', old.id, old.filename, old.location_name, old.camera_model); "
            "END;"
            "CREATE TRIGGER IF NOT EXISTS images_au AFTER UPDATE ON images BEGIN "
            "    INSERT INTO images_fts(images_fts, rowid, filename, location_name, camera_model) "
            "    VALUES ('delete', old.id, old.filename, old.location_name, old.camera_model); "
            "    INSERT INTO images_fts(rowid, filename, location_name, camera_model) "
            "    VALUES (new.id, new.filename, new.location_name, new.camera_model); "
            "END;"
            "INSERT INTO images_fts(rowid, filename, location_name, camera_model) "
            "SELECT id, filename, location_name, camera_model FROM images;"
            "PRAGMA user_version=7;",
            "upgrade images_fts with camera_model");
        }
    }
    else if (fromVersion == 7) {
        success = ExecuteSql(
            "CREATE TABLE IF NOT EXISTS library_identity ("
            "key TEXT PRIMARY KEY,"
            "value TEXT NOT NULL"
            ");"
            "CREATE INDEX IF NOT EXISTS idx_album_images_image ON album_images(image_id);"
            "PRAGMA user_version=8;",
            "create library_identity and album_images(image_id) index");
    }

    if (!success) {
        sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    if (!ExecuteSql("COMMIT;", "commit schema migration")) {
        sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

bool Database::RunMigrations() {
    int version = UserVersion();
    if (version < 0) {
        m_lastError = "Unable to read PRAGMA user_version";
        return false;
    }
    if (version > CurrentSchemaVersion) {
        m_lastError = "Database schema is newer than this application: " +
            std::to_string(version);
        return false;
    }

    while (version < CurrentSchemaVersion) {
        if (!ApplyMigration(version)) {
            return false;
        }
        const int nextVersion = UserVersion();
        if (nextVersion != version + 1) {
            m_lastError = "Schema migration did not advance from version " +
                std::to_string(version);
            return false;
        }
        version = nextVersion;
    }
    return true;
}

/**
 * @brief 创建所有核心数据表结构，包括 images、tags、albums、locations 及其关联关系表。
 *        同时建立必须的索引以提升查询效率，并配置全文搜索（FTS5）虚拟表和触发器。
 * @return bool 建表脚本执行成功返回 true，否则返回 false 并记录错误信息。
 */
bool Database::CreateTables() {
    if (!m_db) {
        m_lastError = "CreateTables called with null database handle";
        return false;
    }
    if (!RunMigrations()) {
        return false;
    }

    const char* baseSchema = R"SQL(
        CREATE TABLE IF NOT EXISTS images (
            id              INTEGER PRIMARY KEY AUTOINCREMENT,
            file_path       TEXT    NOT NULL UNIQUE,
            filename        TEXT    NOT NULL,
            file_size       INTEGER NOT NULL DEFAULT 0,
            file_hash       TEXT,
            width           INTEGER NOT NULL DEFAULT 0,
            height          INTEGER NOT NULL DEFAULT 0,
            date_taken      TEXT,
            date_added      TEXT    NOT NULL,
            camera_model    TEXT,
            lens            TEXT,
            focal_length    TEXT,
            exposure_time   TEXT,
            iso             INTEGER,
            aperture        TEXT,
            gps_latitude    REAL,
            gps_longitude   REAL,
            location_name   TEXT,
            thumbnail_path  TEXT,
            favorite        INTEGER NOT NULL DEFAULT 0,
            modified_at     TEXT,
            orientation     INTEGER NOT NULL DEFAULT 1,
            dominant_color  INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS tags (
            id   INTEGER PRIMARY KEY AUTOINCREMENT,
            name TEXT    NOT NULL UNIQUE
        );

        CREATE TABLE IF NOT EXISTS image_tags (
            image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
            tag_id   INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
            PRIMARY KEY (image_id, tag_id)
        );

        CREATE TABLE IF NOT EXISTS albums (
            id             INTEGER PRIMARY KEY AUTOINCREMENT,
            name           TEXT    NOT NULL,
            cover_image_id INTEGER REFERENCES images(id) ON DELETE SET NULL,
            created_at     TEXT    NOT NULL
        );

        CREATE TABLE IF NOT EXISTS album_images (
            album_id INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE,
            image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
            added_at TEXT    NOT NULL,
            PRIMARY KEY (album_id, image_id)
        );

        CREATE TABLE IF NOT EXISTS locations (
            id        INTEGER PRIMARY KEY AUTOINCREMENT,
            latitude  REAL    NOT NULL,
            longitude REAL    NOT NULL,
            city      TEXT,
            country   TEXT,
            geohash   TEXT
        );

        CREATE TABLE IF NOT EXISTS library_identity (
            key   TEXT PRIMARY KEY,
            value TEXT NOT NULL
        );

        CREATE INDEX IF NOT EXISTS idx_images_date_taken ON images(date_taken);
        CREATE INDEX IF NOT EXISTS idx_images_modified_at ON images(modified_at);
        CREATE INDEX IF NOT EXISTS idx_images_favorite  ON images(favorite);
        CREATE INDEX IF NOT EXISTS idx_images_location  ON images(location_name);
        CREATE INDEX IF NOT EXISTS idx_images_file_path ON images(file_path);
        CREATE INDEX IF NOT EXISTS idx_images_file_hash ON images(file_hash);
        CREATE INDEX IF NOT EXISTS idx_images_file_size ON images(file_size);
        CREATE INDEX IF NOT EXISTS idx_images_date_added ON images(date_added);
        CREATE INDEX IF NOT EXISTS idx_album_images_album ON album_images(album_id);
        CREATE INDEX IF NOT EXISTS idx_album_images_image ON album_images(image_id);
        CREATE INDEX IF NOT EXISTS idx_image_tags_tag    ON image_tags(tag_id);
        CREATE INDEX IF NOT EXISTS idx_locations_coords  ON locations(latitude, longitude);
    )SQL";

    char* errMsg = nullptr;
    int rc = sqlite3_exec(m_db, baseSchema, nullptr, nullptr, &errMsg);
    if (rc != SQLITE_OK) {
        m_lastError = errMsg ? errMsg : "Unknown schema error";
        OutputDebugStringA(m_lastError.c_str());
        sqlite3_free(errMsg);
        return false;
    }

    if (!HasFts5(m_db)) {
        // A database created by an FTS-enabled build may still contain triggers.
        // They cannot run without the module and would break ordinary writes.
        return ExecuteSql("DROP TRIGGER IF EXISTS images_ai;"
            "DROP TRIGGER IF EXISTS images_ad; DROP TRIGGER IF EXISTS images_au;",
            "disable unavailable FTS5 triggers");
    }

    const bool rebuild = !ColumnExists("images_fts", "camera_model") ||
        !HasSchemaObject(m_db, "images_ai", "trigger") ||
        !HasSchemaObject(m_db, "images_ad", "trigger") ||
        !HasSchemaObject(m_db, "images_au", "trigger");
    if (rebuild) {
        if (!ExecuteSql("BEGIN IMMEDIATE;", "begin FTS5 repair")) return false;
        const bool repaired = ExecuteSql("DROP TRIGGER IF EXISTS images_ai;"
            "DROP TRIGGER IF EXISTS images_ad; DROP TRIGGER IF EXISTS images_au;"
            "DROP TABLE IF EXISTS images_fts;", "reset FTS5 index") &&
            ExecuteSql(FtsSchema, "create FTS5 index") &&
            ExecuteSql("INSERT INTO images_fts(images_fts) VALUES('rebuild');", "rebuild FTS5 index");
        if (!repaired || !ExecuteSql("COMMIT;", "commit FTS5 repair")) {
            sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
    }

    return true;
}

/**
 * @brief 辅助方法，用于检查 SQLite PRAGMA 语句的执行结果，若失败则提取并记录详细错误信息。
 * @param db 数据库句柄指针
 * @param rc SQLite API 返回的状态码
 * @param pragma 执行的 PRAGMA 语句描述
 * @param outError 用于接收首个错误的输出字符串引用
 */
void Database::CheckPragmaError(sqlite3* db, int rc, const char* pragma,
                                 std::string& outError) {
    if (rc != SQLITE_OK) {
        std::string msg = "PRAGMA ";
        msg += pragma;
        msg += " failed: ";
        msg += sqlite3_errmsg(db);
        OutputDebugStringA(msg.c_str());
        if (outError.empty()) {
            outError = msg;
        }
    }
}

} // namespace mimage::data
