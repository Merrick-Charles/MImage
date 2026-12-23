// [主要功能]: 诊断日志记录工具头文件
#pragma once
#include <string>

namespace mimage::core {

// [主要类]: 诊断日志记录器，用于记录应用运行时的调试、错误等日志信息，支持日志文件轮转
class DiagnosticLog {
public:
    // [核心方法]: 写入一条日志，包含分类标识和消息内容
    static void Write(const std::string& category, const std::string& message, bool flush = false);
    // [核心方法]: 获取当前日志文件的完整路径
    static std::wstring GetPath();
    // [核心方法]: 读取当前日志文件中的所有内容
    static std::string ReadAll();
    // [核心方法]: 清空并重置当前日志文件
    static bool Clear();

private:
    // [内部方法]: 在写入日志时检查文件大小，若超过最大限制则轮转（截断清空）日志文件
    static void RotateIfNeededLocked(const std::wstring& path);
};

} // namespace mimage::core
