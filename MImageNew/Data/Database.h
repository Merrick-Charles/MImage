// [主要功能]: SQLite 数据库连接核心封装
#pragma once
#include <sqlite3.h>
#include <mutex>
#include <optional>
#include <string>

namespace mimage::data {

/**
 * @class Database
 * @brief 核心数据库管理类，采用单例模式设计，负责维护 SQLite 数据库的连接句柄，并提供初始化、关闭等底层数据持久化能力。
 */
class Database {
public:
    /**
     * @brief 获取 Database 类的单例实例。
     * @return Database& 返回单例对象的引用。
     */
    static Database& Instance();

    /**
     * @brief 初始化数据库连接并创建必要的表结构。
     * @param dbPath 数据库文件的完整路径。
     * @return bool 如果初始化成功且建表无误返回 true，否则返回 false。
     */
    bool Initialize(const std::wstring& dbPath);

    /**
     * @brief 关闭当前的数据库连接，并释放相关资源。
     */
    void Close();
    /**
     * @brief 获取最后一次发生的错误信息。
     * @return std::string 返回最近一次的错误信息字符串。
     */
    std::string GetLastError() const { return m_lastError; }

    /**
     * @brief 获取底层的 SQLite 数据库句柄指针。
     * @note 调用者不得保存此指针，仅在其同步操作且数据库未关闭前有效。
     * @return sqlite3* 返回 SQLite 句柄指针。
     */
    // Returns the raw SQLite handle. Caller must NOT store this pointer —
    // it is only valid for the duration of the caller's synchronous use
    // and must not be accessed after Close().
    sqlite3* GetHandle() const { return m_db; }
    // Caller owns the returned connection. No writes or schema migrations.
    sqlite3* OpenReadConnection();
    // Caller owns the returned write connection via sqlite3_close. No schema migrations.
    sqlite3* OpenWriteConnection();
    std::optional<std::string> GetLibraryIdentity(const std::string& key);
    bool SetLibraryIdentity(const std::string& key, const std::string& value);

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

private:
    Database() = default;
    ~Database();
    // 创建业务表、索引、FTS5 虚拟表和同步触发器，并执行兼容性迁移
    bool CreateTables();
    bool RunMigrations();
    bool ApplyMigration(int fromVersion);
    bool ExecuteSql(const char* sql, const char* context);
    bool ColumnExists(const char* table, const char* column) const;
    int UserVersion() const;
    // 将 PRAGMA 执行错误追加到初始化错误信息，便于诊断数据库配置失败
    static void CheckPragmaError(sqlite3* db, int rc, const char* pragma,
                                  std::string& outError);

    sqlite3* m_db = nullptr;
    std::mutex m_mutex;
    std::string m_lastError;
};

} // namespace mimage::data
