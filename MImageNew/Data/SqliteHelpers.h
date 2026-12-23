// [主要功能]: SQLite 原生 C API 操作的辅助宏与模板
#pragma once
#include <sqlite3.h>
#include <string>

namespace mimage::data {

/**
 * @brief 安全地从 SQLite 预处理语句的指定列中提取字符串。
 * @details 处理了结果为 NULL 的情况，防止 std::string 构造时发生空指针异常崩溃。
 * @param stmt 当前处于有数据行（SQLITE_ROW）状态的 SQLite 语句对象指针。
 * @param col 要提取的目标列索引（基于 0 开始计数）。
 * @return 提取出的 std::string 数据。如果底层数据是 NULL，则返回空字符串。
 */
inline std::string SafeStr(sqlite3_stmt* stmt, int col) {
    const char* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
    return txt ? std::string(txt) : std::string();
}

} // namespace mimage::data
