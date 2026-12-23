#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <sstream>
#include <string>

namespace mimage::image {
enum class LoadError { None, Cancelled, Missing, Access, Empty, Decode, Cache, Timeout, Changed, Unexpected };

struct LoadFailure {
    LoadError kind = LoadError::None;
    std::string stage;
    int64_t code = 0;
    std::string detail;
    explicit operator bool() const { return kind != LoadError::None; }
    bool IsCancelled() const { return kind == LoadError::Cancelled; }
    std::string Message() const {
        std::string message;
        switch (kind) {
        case LoadError::None: return {};
        case LoadError::Cancelled: message = "加载已取消"; break;
        case LoadError::Missing: message = "原文件不存在或所在磁盘未连接"; break;
        case LoadError::Access: message = "无法读取文件，请检查访问权限或文件占用"; break;
        case LoadError::Empty: message = "文件为空，无法解码"; break;
        case LoadError::Decode: message = "图片无法解码，可能损坏或缺少对应格式的解码器"; break;
        case LoadError::Cache: message = "无法写入图片缓存，请检查磁盘空间和缓存目录权限"; break;
        case LoadError::Timeout: message = "图片处理超时，可重试或检查磁盘与图片文件"; break;
        case LoadError::Changed: message = "图片在加载过程中发生变化，请重新加载"; break;
        default: message = "图片加载发生异常"; break;
        }
        if (!stage.empty()) message += " [" + stage + "]";
        if (code) { std::ostringstream out; out << " code=0x" << std::hex << static_cast<uint32_t>(code); message += out.str(); }
        if (!detail.empty()) message += " " + detail;
        return message;
    }
};

inline LoadFailure HresultFailure(std::string stage, int64_t code) {
    const auto value = static_cast<uint32_t>(code);
    auto kind = value == 0x80070002u || value == 0x80070003u ? LoadError::Missing :
        value == 0x80070005u || value == 0x80070020u ? LoadError::Access : LoadError::Decode;
    return { kind, std::move(stage), code, {} };
}

struct MediaLoadResult { std::wstring path; LoadFailure failure; };

// Cooperative budget: it cannot preempt an OS/codec call that never reaches a
// callback. Cancellation stays distinct from a user-visible terminal failure.
class LoadBudget {
public:
    explicit LoadBudget(std::function<bool()> cancel = {},
        std::chrono::milliseconds limit = std::chrono::seconds(30))
        : cancelled(std::move(cancel)), deadline(std::chrono::steady_clock::now() + limit) {}
    bool Stop() const { return (cancelled && cancelled()) || std::chrono::steady_clock::now() >= deadline; }
    LoadFailure Failure(const std::string& stage) const {
        return { cancelled && cancelled() ? LoadError::Cancelled : LoadError::Timeout, stage, 0, {} };
    }
private:
    std::function<bool()> cancelled;
    std::chrono::steady_clock::time_point deadline;
};
} // namespace mimage::image
