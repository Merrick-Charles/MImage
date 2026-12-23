#pragma once
#include "MediaRequest.h"
#include "MediaLoad.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <type_traits>

namespace mimage::image::worker {
enum class Operation : uint32_t { Standard, Raw, RawHighQuality, VideoMetadata };
inline constexpr uint32_t ProtocolVersion = 2;
inline constexpr uint32_t Magic = 0x4d494457;
inline constexpr size_t MaxString = 32768;
struct Request { MediaCacheKey key; Operation operation = Operation::Standard; };
struct Response {
    bool success = false; LoadFailure failure; uint64_t elapsedUs = 0;
    uint32_t width = 0, height = 0; // Oriented display dimensions for metadata-only requests.
};

template<class T> void Put(std::ostream& out, const T& value) {
    static_assert(std::is_integral_v<T>);
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
    if (!out) throw std::runtime_error("Cannot write decode protocol");
}
template<class T> T Get(std::istream& input) {
    static_assert(std::is_integral_v<T>);
    T value{}; input.read(reinterpret_cast<char*>(&value), sizeof(value));
    if (!input) throw std::runtime_error("Truncated decode protocol");
    return value;
}
template<class Char> void PutString(std::ostream& out, const std::basic_string<Char>& value) {
    if (value.size() > MaxString) throw std::runtime_error("Oversize decode protocol string");
    Put(out, static_cast<uint32_t>(value.size()));
    out.write(reinterpret_cast<const char*>(value.data()), value.size() * sizeof(Char));
    if (!out) throw std::runtime_error("Cannot write decode protocol string");
}
template<class Char> std::basic_string<Char> GetString(std::istream& input) {
    auto size = Get<uint32_t>(input);
    if (size > MaxString) throw std::runtime_error("Oversize decode protocol string");
    std::basic_string<Char> value(size, Char{});
    input.read(reinterpret_cast<char*>(value.data()), size * sizeof(Char));
    if (!input || value.find(Char{}) != value.npos) throw std::runtime_error("Invalid decode protocol string");
    return value;
}
inline void Header(std::ostream& out) { Put(out, Magic); Put(out, ProtocolVersion); }
inline void CheckHeader(std::istream& input) {
    if (Get<uint32_t>(input) != Magic || Get<uint32_t>(input) != ProtocolVersion)
        throw std::runtime_error("Decode worker version mismatch");
}
inline void End(std::istream& input) {
    if (input.peek() != std::char_traits<char>::eof()) throw std::runtime_error("Trailing decode protocol data");
}
inline void WriteRequest(const std::filesystem::path& path, const Request& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc); Header(out);
    Put(out, static_cast<uint32_t>(value.operation));
    PutString(out, value.key.sourcePath); Put(out, static_cast<uint32_t>(value.key.variant));
    Put(out, static_cast<int32_t>(value.key.targetSize)); Put(out, value.key.sourceSize);
    Put(out, value.key.sourceWriteTime); Put(out, value.key.pipelineVersion);
    out.flush();
    if (!out) throw std::runtime_error("Cannot flush decode request");
}
inline Request ReadRequest(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary); CheckHeader(input);
    Request value; auto operation = Get<uint32_t>(input);
    if (operation > static_cast<uint32_t>(Operation::VideoMetadata)) throw std::runtime_error("Invalid decode operation");
    value.operation = static_cast<Operation>(operation); value.key.sourcePath = GetString<wchar_t>(input);
    auto variant = Get<uint32_t>(input);
    if (variant > static_cast<uint32_t>(MediaVariant::Original)) throw std::runtime_error("Invalid media variant");
    value.key.variant = static_cast<MediaVariant>(variant); value.key.targetSize = Get<int32_t>(input);
    value.key.sourceSize = Get<uint64_t>(input); value.key.sourceWriteTime = Get<int64_t>(input);
    value.key.pipelineVersion = Get<uint32_t>(input); End(input);
    if (!std::filesystem::path(value.key.sourcePath).is_absolute() || value.key.targetSize < 1 || value.key.targetSize > 16384)
        throw std::runtime_error("Invalid decode source/size");
    return value;
}
inline void WriteResponse(const std::filesystem::path& path, const Response& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc); Header(out);
    Put(out, static_cast<uint32_t>(value.success)); Put(out, static_cast<uint32_t>(value.failure.kind));
    PutString(out, value.failure.stage); Put(out, value.failure.code); PutString(out, value.failure.detail);
    Put(out, value.elapsedUs);
    Put(out, value.width); Put(out, value.height);
    out.flush();
    if (!out) throw std::runtime_error("Cannot flush decode result");
}
inline Response ReadResponse(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary); CheckHeader(input); Response value;
    auto success = Get<uint32_t>(input); auto kind = Get<uint32_t>(input);
    if (success > 1 || kind > static_cast<uint32_t>(LoadError::Unexpected)) throw std::runtime_error("Invalid decode result");
    value.success = success != 0; value.failure.kind = static_cast<LoadError>(kind);
    value.failure.stage = GetString<char>(input); value.failure.code = Get<int64_t>(input);
    value.failure.detail = GetString<char>(input); value.elapsedUs = Get<uint64_t>(input);
    value.width = Get<uint32_t>(input); value.height = Get<uint32_t>(input); End(input);
    if (value.width > 65535 || value.height > 65535) throw std::runtime_error("Invalid video dimensions");
    if (value.success == static_cast<bool>(value.failure)) throw std::runtime_error("Inconsistent decode result");
    return value;
}
}
