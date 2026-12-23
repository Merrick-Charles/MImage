#include "pch.h"
#include "AiServiceController.h"
#include "AiServiceClient.h"
#include <bcrypt.h>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace mimage::core {
namespace {
class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value(value) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value; }
    HANDLE release() { auto result = value; value = nullptr; return result; }
    void reset(HANDLE newValue = nullptr) {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = newValue;
    }
private:
    HANDLE value;
};

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message) + " (" + std::to_string(GetLastError()) + ")");
}

std::wstring Env(const wchar_t* name) {
    DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) throw std::runtime_error("required Windows environment path missing");
    std::wstring value(size, L'\0');
    DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    if (!length || length >= size) throw std::runtime_error("unable to read Windows environment path");
    value.resize(length);
    return value;
}

std::wstring Quote(const std::wstring& arg) {
    // Windows paths cannot contain quote characters; reject rather than misquote.
    if (arg.find(L'"') != std::wstring::npos) throw std::invalid_argument("invalid argument path");
    std::wstring escaped = L"\"";
    size_t slashes = 0;
    for (auto ch : arg) {
        if (ch == L'\\') { ++slashes; continue; }
        escaped.append(slashes, L'\\');
        slashes = 0;
        escaped.push_back(ch);
    }
    escaped.append(slashes * 2, L'\\');
    escaped.push_back(L'"');
    return escaped;
}

std::string RandomToken() {
    unsigned char bytes[32];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("secure random generator failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string token;
    token.reserve(sizeof(bytes) * 2);
    for (auto byte : bytes) { token.push_back(digits[byte >> 4]); token.push_back(digits[byte & 15]); }
    return token;
}

std::string CatalogFingerprint(const std::string& catalogId) {
    unsigned char hash[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char*>(catalogId.data())),
                   static_cast<ULONG>(catalogId.size()), hash, sizeof(hash)) != 0)
        throw std::runtime_error("catalog fingerprint hash failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(sizeof(hash) * 2);
    for (auto byte : hash) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15]);
    }
    return result;
}

std::vector<wchar_t> EnvironmentWithToken(const std::string& token) {
    wchar_t* raw = GetEnvironmentStringsW();
    Require(raw != nullptr, "GetEnvironmentStringsW failed");
    std::vector<std::wstring> entries;
    try {
        for (auto p = raw; *p; p += wcslen(p) + 1) {
            if (_wcsnicmp(p, L"AI_SERVICE_TOKEN=", 17) != 0) entries.emplace_back(p);
        }
        FreeEnvironmentStringsW(raw);
    } catch (...) { FreeEnvironmentStringsW(raw); throw; }
    std::wstring entry = L"AI_SERVICE_TOKEN=";
    entry.append(token.begin(), token.end());
    entries.push_back(std::move(entry));
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    std::vector<wchar_t> environment;
    for (auto const& item : entries) { environment.insert(environment.end(), item.begin(), item.end()); environment.push_back(0); }
    environment.push_back(0);
    return environment;
}

uint16_t ParseReadyPort(const std::string& line) {
    constexpr std::string_view prefix = "MIMAGE_AI_READY ";
    if (!line.starts_with(prefix)) throw std::runtime_error("invalid AI service handshake");
    auto pos = line.find("\"port\":");
    if (pos == std::string::npos) throw std::runtime_error("missing AI service port");
    pos += 7;
    while (pos < line.size() && line[pos] == ' ') ++pos;
    unsigned int port = 0;
    const auto first = pos;
    while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
        port = port * 10 + static_cast<unsigned int>(line[pos++] - '0');
        if (port > 65535) throw std::runtime_error("invalid AI service port");
    }
    if (first == pos || port == 0) throw std::runtime_error("invalid AI service port");
    return static_cast<uint16_t>(port);
}

bool IsValidCatalogId(const std::string& id) {
    return !id.empty() && id.size() <= 128 &&
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
}

std::string NormalizeDevice(const std::string& device) {
    if (device.empty() || device == "auto") return "auto";
    if (device == "cuda" || device == "cpu") return device;
    throw std::invalid_argument("invalid AI compute device");
}

bool HasModelWeights(const std::filesystem::path& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    return std::filesystem::exists(dir / L"model.safetensors", ec) ||
        std::filesystem::exists(dir / L"pytorch_model.bin", ec);
}

std::filesystem::path ResolveModelDir(
    const std::filesystem::path& root,
    const std::filesystem::path& eagleModels,
    const wchar_t* name) {
    auto localDir = root / L"models" / name;
    if (HasModelWeights(localDir)) return localDir;
    auto eagleDir = eagleModels / name;
    if (HasModelWeights(eagleDir)) return eagleDir;
    return {};
}

std::string GenerateCatalogUuid() {
    unsigned char bytes[8]{};
    if (BCryptGenRandom(nullptr, bytes, static_cast<ULONG>(sizeof(bytes)), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("secure random generator failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string id = "mimage-";
    id.reserve(7 + sizeof(bytes) * 2);
    for (auto byte : bytes) {
        id.push_back(digits[byte >> 4]);
        id.push_back(digits[byte & 15]);
    }
    return id;
}

void WriteFileAtomicUtf8(const std::filesystem::path& target, const std::string& content) {
    std::filesystem::create_directories(target.parent_path());
    auto tmpPath = target;
    tmpPath += L"." + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    Handle file(CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    Require(file.get() != INVALID_HANDLE_VALUE, "cannot write temporary catalog identity file");
    DWORD written = 0;
    Require(WriteFile(file.get(), content.data(), static_cast<DWORD>(content.size()), &written, nullptr) != FALSE &&
            static_cast<size_t>(written) == content.size(), "failed writing catalog identity file");
    FlushFileBuffers(file.get());
    file.reset();
    Require(MoveFileExW(tmpPath.c_str(), target.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE,
            "cannot atomically commit catalog identity file");
}

std::string ReadTrimmedSmallFile(const std::filesystem::path& path) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.get() || file.get() == INVALID_HANDLE_VALUE) return {};
    char buf[256]{};
    DWORD read = 0;
    if (!ReadFile(file.get(), buf, static_cast<DWORD>(sizeof(buf) - 1), &read, nullptr) || read == 0) return {};
    std::string s(buf, buf + read);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    return s.substr(start);
}
} // namespace

std::string ReadOrCreateCatalogIdentityFile() {
    auto idPath = std::filesystem::path(Env(L"LOCALAPPDATA")) / L"MImage" / L"catalog-identity.txt";
    auto existing = ReadTrimmedSmallFile(idPath);
    if (IsValidCatalogId(existing)) return existing;
    auto fresh = GenerateCatalogUuid();
    WriteFileAtomicUtf8(idPath, fresh);
    return fresh;
}

void SyncCatalogIdentityFile(const std::string& catalogId) {
    if (!IsValidCatalogId(catalogId)) throw std::invalid_argument("invalid AI catalog ID");
    auto idPath = std::filesystem::path(Env(L"LOCALAPPDATA")) / L"MImage" / L"catalog-identity.txt";
    if (ReadTrimmedSmallFile(idPath) == catalogId) return;
    WriteFileAtomicUtf8(idPath, catalogId);
}

AiServiceController& AiServiceController::Instance() {
    // OS closes the job at process exit, including abnormal shutdown; avoid teardown races with background startup.
    static auto* instance = new AiServiceController();
    return *instance;
}

AiLaunchOptions AiServiceController::Discover(std::string catalogIdOverride, std::string deviceOverride) {
    wchar_t executable[32768]{};
    DWORD length = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    if (!length || length >= std::size(executable)) throw std::runtime_error("cannot locate application directory");
    auto dir = std::filesystem::path(executable).parent_path();
    std::filesystem::path root;
    for (;;) {
        if (std::filesystem::exists(dir / L"ai_service" / L"server.py") &&
            std::filesystem::exists(dir / L".venv-ai" / L"Scripts" / L"python.exe")) { root = dir; break; }
        auto parent = dir.parent_path();
        if (parent == dir || parent.empty()) break;
        dir = parent;
    }
    if (root.empty()) throw std::runtime_error("AI service or Python environment not found");

    auto local = std::filesystem::path(Env(L"LOCALAPPDATA")) / L"MImage";
    auto eagleModels = std::filesystem::path(Env(L"APPDATA")) / L"Eagle" / L"Plugins" / L"ai-search" / L"models";

    std::string id;
    if (!catalogIdOverride.empty()) {
        if (!IsValidCatalogId(catalogIdOverride)) throw std::invalid_argument("invalid AI catalog ID override");
        id = std::move(catalogIdOverride);
    } else {
        id = ReadOrCreateCatalogIdentityFile();
    }

    AiLaunchOptions opts;
    opts.projectRoot = root;
    opts.python = root / L".venv-ai" / L"Scripts" / L"python.exe";
    opts.modelDir = ResolveModelDir(root, eagleModels, L"facebook-dinov3-vitb16");
    opts.clipModelDir = ResolveModelDir(root, eagleModels, L"chinese-clip-vit-base-patch16");
    opts.potionModelDir = ResolveModelDir(root, eagleModels, L"potion-multilingual-128M");
    opts.bgeModelDir = ResolveModelDir(root, eagleModels, L"bge-reranker-base");
    if (!HasModelWeights(opts.modelDir) && !HasModelWeights(opts.clipModelDir) && !HasModelWeights(opts.potionModelDir)) {
        throw std::runtime_error("no AI model weights found (expected DINOv3, Chinese-CLIP, or Potion under models/)");
    }
    opts.projectionDir = root / L"ai_service" / L"assets";
    opts.legacyAiRoot = local / L"ai";
    opts.catalogId = id;
    opts.device = NormalizeDevice(deviceOverride);
    opts.sidecar = local / L"ai" / std::filesystem::path(id) / L"index.db";
    return opts;
}

AiServiceController::~AiServiceController() { Stop(); }
AiConnection AiServiceController::Current() { std::lock_guard lock(m_mutex); return m_current; }
void AiServiceController::Remember(const AiConnection& connection) { std::lock_guard lock(m_mutex); m_current = connection; }
void AiServiceController::ClearConnection() { std::lock_guard lock(m_mutex); m_current = {}; }

void AiServiceController::Stop() {
    std::lock_guard startLock(m_startMutex);
    std::lock_guard lock(m_mutex);
    if (m_job) { CloseHandle(m_job); m_job = nullptr; }
    if (m_process) { CloseHandle(m_process); m_process = nullptr; }
    m_owned = {};
    m_ownedCatalog.clear();
    m_ownedDevice.clear();
    if (m_current.managed) m_current = {};
}

AiConnection AiServiceController::EnsureStarted(const AiLaunchOptions& options) {
    std::lock_guard startLock(m_startMutex);
    m_starting.store(true);
    struct StartingGuard { std::atomic<bool>& flag; ~StartingGuard() { flag.store(false); } } startingGuard{m_starting};
    const auto requestedDevice = NormalizeDevice(options.device);
    AiConnection running;
    {
        std::lock_guard lock(m_mutex);
        if (m_process && m_ownedCatalog == options.catalogId && m_ownedDevice == requestedDevice &&
            WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT) {
            running = m_owned;
        }
    }
    if (running.port) {
        try {
            auto health = AiServiceClient(running.port, running.token, 3000).Get(L"/health");
            if (health.status == 200 && health.body.find("\"service\":\"mimagenew-ai\"") != std::string::npos &&
                health.body.find("\"catalog_guard_version\":1") != std::string::npos) {
                if (running.catalogFingerprint.empty() && !options.catalogId.empty()) {
                    running.catalogFingerprint = CatalogFingerprint(options.catalogId);
                }
                Remember(running);
                return running;
            }
        } catch (...) {}
    }
    {
        std::lock_guard lock(m_mutex);
        if (m_job) { CloseHandle(m_job); m_job = nullptr; }
        if (m_process) { CloseHandle(m_process); m_process = nullptr; }
        m_owned = {};
        m_ownedCatalog.clear();
        m_ownedDevice.clear();
        if (m_current.managed) m_current = {};
    }
    if (!IsValidCatalogId(options.catalogId))
        throw std::invalid_argument("invalid AI catalog ID");
    const bool hasDino = HasModelWeights(options.modelDir);
    const bool hasClip = HasModelWeights(options.clipModelDir);
    const bool hasPotion = HasModelWeights(options.potionModelDir);
    if (!std::filesystem::exists(options.python) || (!hasDino && !hasClip && !hasPotion) ||
        (hasDino && (!std::filesystem::exists(options.projectionDir / L"image-projection-weight.npy") ||
                     !std::filesystem::exists(options.projectionDir / L"image-projection-bias.npy"))))
        throw std::runtime_error("AI environment or model files are missing");
    auto token = RandomToken();
    auto environment = EnvironmentWithToken(token);
    std::wstring deviceWide(requestedDevice.begin(), requestedDevice.end());
    std::wstring command = Quote(options.python.wstring()) + L" -m ai_service.server --catalog-id " +
        Quote(std::wstring(options.catalogId.begin(), options.catalogId.end())) +
        L" --sidecar " + Quote(options.sidecar.wstring()) +
        L" --device " + deviceWide + L" --port 0 --ready-json";
    if (hasDino) {
        command += L" --model-dir " + Quote(options.modelDir.wstring()) +
            L" --projection-dir " + Quote(options.projectionDir.wstring());
    }
    if (hasClip) command += L" --clip-model-dir " + Quote(options.clipModelDir.wstring());
    if (hasPotion) command += L" --potion-model-dir " + Quote(options.potionModelDir.wstring());
    if (HasModelWeights(options.bgeModelDir)) command += L" --bge-model-dir " + Quote(options.bgeModelDir.wstring());
    if (!options.legacyAiRoot.empty()) command += L" --legacy-ai-root " + Quote(options.legacyAiRoot.wstring());

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE readRaw = nullptr, writeRaw = nullptr;
    Require(CreatePipe(&readRaw, &writeRaw, &security, 0) != FALSE, "cannot create AI handshake pipe");
    Handle readPipe(readRaw), writePipe(writeRaw);
    Require(SetHandleInformation(readPipe.get(), HANDLE_FLAG_INHERIT, 0) != FALSE, "cannot protect AI handshake pipe");
    Handle nullFile(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    Require(nullFile.get() && nullFile.get() != INVALID_HANDLE_VALUE, "cannot open NUL");
    Handle job(CreateJobObjectW(nullptr, nullptr));
    Require(job.get() != nullptr, "cannot create AI process job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Require(SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE,
            "cannot configure AI process job");

    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    std::vector<unsigned char> storage(attributeSize);
    auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    Require(InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) != FALSE, "cannot initialize process attributes");
    struct AttributeGuard { LPPROC_THREAD_ATTRIBUTE_LIST value; ~AttributeGuard() { DeleteProcThreadAttributeList(value); } } attributeGuard{attributes};
    HANDLE handles[] = {writePipe.get(), nullFile.get()};
    Require(UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr) != FALSE,
            "cannot restrict AI inherited handles");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nullFile.get();
    startup.StartupInfo.hStdOutput = writePipe.get();
    startup.StartupInfo.hStdError = nullFile.get();
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION processInfo{};
    Require(CreateProcessW(options.python.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
        environment.data(), options.projectRoot.c_str(), &startup.StartupInfo, &processInfo) != FALSE, "cannot start AI service");
    Handle process(processInfo.hProcess), thread(processInfo.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        TerminateProcess(process.get(), 1);
        throw std::runtime_error("cannot attach AI service to application lifecycle");
    }
    Require(ResumeThread(thread.get()) != static_cast<DWORD>(-1), "cannot resume AI service");
    CloseHandle(writePipe.release());
    std::string line;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (std::chrono::steady_clock::now() < deadline && line.find('\n') == std::string::npos) {
        DWORD available = 0;
        if (!PeekNamedPipe(readPipe.get(), nullptr, 0, nullptr, &available, nullptr)) break;
        if (available) {
            char buffer[1024]; DWORD count = 0;
            Require(ReadFile(readPipe.get(), buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) != FALSE,
                    "AI handshake read failed");
            line.append(buffer, count);
            if (line.size() > 8192) throw std::runtime_error("AI handshake too large");
        } else if (WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) break;
        else std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (line.find('\n') == std::string::npos) {
        if (WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            throw std::runtime_error("AI service exited during startup; check Python dependencies and model files");
        throw std::runtime_error("AI service startup timed out");
    }
    auto port = ParseReadyPort(line);
    AiServiceClient client(port, token, 1000);
    bool healthy = false;
    while (std::chrono::steady_clock::now() < deadline && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) {
        try {
            auto response = client.Get(L"/health");
            if (response.status == 200 && response.body.find("\"service\":\"mimagenew-ai\"") != std::string::npos &&
                response.body.find("\"catalog_guard_version\":1") != std::string::npos) { healthy = true; break; }
        } catch (...) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!healthy) throw std::runtime_error("AI service did not become healthy");
    AiConnection connection{port, token, CatalogFingerprint(options.catalogId), true};
    {
        std::lock_guard lock(m_mutex);
        m_job = job.release();
        m_process = process.release();
        m_owned = connection;
        m_ownedCatalog = options.catalogId;
        m_ownedDevice = requestedDevice;
        m_current = connection;
    }
    return connection;
}
} // namespace mimage::core
