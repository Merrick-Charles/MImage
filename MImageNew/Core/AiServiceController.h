#pragma once
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace mimage::core {

struct AiConnection {
    uint16_t port = 0;
    std::string token;
    std::string catalogFingerprint;
    bool managed = false;
};

struct AiLaunchOptions {
    std::filesystem::path projectRoot, python, modelDir, projectionDir, sidecar;
    std::filesystem::path clipModelDir, potionModelDir, bgeModelDir, legacyAiRoot;
    std::string catalogId;
    std::string device = "auto";
};

std::string ReadOrCreateCatalogIdentityFile();
void SyncCatalogIdentityFile(const std::string& catalogId);

class AiServiceController {
public:
    static AiServiceController& Instance();
    static AiLaunchOptions Discover(std::string catalogIdOverride = {}, std::string deviceOverride = {});
    AiServiceController() = default;
    ~AiServiceController();
    AiServiceController(const AiServiceController&) = delete;
    AiServiceController& operator=(const AiServiceController&) = delete;
    AiConnection EnsureStarted(const AiLaunchOptions& options);
    AiConnection Current();
    bool IsStarting() const { return m_starting.load(); }
    void Remember(const AiConnection& connection);
    void ClearConnection();
    void Stop();
private:
    std::mutex m_startMutex;
    std::mutex m_mutex;
    AiConnection m_current, m_owned;
    std::string m_ownedCatalog;
    std::string m_ownedDevice;
    HANDLE m_job = nullptr;
    HANDLE m_process = nullptr;
    std::atomic<bool> m_starting{ false };
};

} // namespace mimage::core
