#include "Core/AiServiceController.h"
#include "Core/AiServiceClient.h"
#include <chrono>
#include <iostream>
#include <thread>

std::string JsonPath(const wchar_t* path) {
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) throw std::runtime_error("invalid fixture path");
    std::string text(static_cast<size_t>(bytes), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, text.data(), bytes, nullptr, nullptr))
        throw std::runtime_error("invalid fixture path");
    text.pop_back();
    std::string escaped;
    for (char ch : text) {
        if (ch == '\\' || ch == '"') escaped.push_back('\\');
        escaped.push_back(ch);
    }
    return escaped;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring(argv[1]) == L"--discover") {
        try {
            auto found = mimage::core::AiServiceController::Discover();
            auto hasWeights = [](const std::filesystem::path& dir) {
                std::error_code ec;
                return !dir.empty() &&
                    (std::filesystem::exists(dir / L"model.safetensors", ec) ||
                     std::filesystem::exists(dir / L"pytorch_model.bin", ec));
            };
            if (found.catalogId.empty() || !std::filesystem::exists(found.python) ||
                (!hasWeights(found.modelDir) && !hasWeights(found.clipModelDir) && !hasWeights(found.potionModelDir))) {
                return 15;
            }
            std::cout << "workspace, local model and catalog identity discovered\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 5) return 2;
    try {
        mimage::core::AiLaunchOptions options;
        options.projectRoot = argv[1];
        options.python = options.projectRoot / L".venv-ai" / L"Scripts" / L"python.exe";
        options.projectionDir = options.projectRoot / L"ai_service" / L"assets";
        options.modelDir = argv[2];
        options.sidecar = std::filesystem::path(argv[3]) / L"index.db";
        options.catalogId = "native-controller-fixture";
        mimage::core::AiServiceController controller;
        mimage::core::AiConnection manual{38780, std::string(40, 'a'), std::string(64, 'b'), false};
        controller.Remember(manual);
        auto restored = controller.Current();
        if (restored.port != manual.port || restored.token != manual.token || restored.catalogFingerprint != manual.catalogFingerprint) return 14;
        auto first = controller.EnsureStarted(options);
        auto second = controller.EnsureStarted(options);
        if (!first.port || first.port != second.port || first.token != second.token ||
            first.catalogFingerprint.size() != 64 || first.catalogFingerprint != second.catalogFingerprint) return 3;
        mimage::core::AiServiceClient client(first.port, first.token, 2000, first.catalogFingerprint);
        if (client.Get(L"/health").status != 200 || client.Get(L"/status").status != 200) return 4;
        const auto body = "{\"items\":[{\"item_id\":1,\"path\":\"" + JsonPath(argv[4]) + "\",\"revision\":\"fixture\"}]}";
        if (client.Post(L"/items/batch-upsert", body).status != 200) return 9;
        bool indexed = false;
        for (int attempt = 0; attempt < 600; ++attempt) {
            auto status = client.Get(L"/status");
            if (status.body.find("\"failed\":1") != std::string::npos) return 10;
            if (status.body.find("\"done\":1") != std::string::npos) { indexed = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!indexed) return 11;
        auto result = client.Post(L"/search/item", "{\"item_id\":1,\"top_k\":1}");
        if (result.status != 200 || result.body.find("\"item_id\":1") == std::string::npos) return 12;
        controller.ClearConnection();
        if (controller.Current().port != 0 || controller.EnsureStarted(options).token != first.token) return 5;
        controller.Stop();
        bool stopped = false;
        for (int attempt = 0; attempt < 50; ++attempt) {
            try { client.Get(L"/health"); }
            catch (...) { stopped = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!stopped) return 6;
        auto restarted = controller.EnsureStarted(options);
        if (restarted.token == first.token || !restarted.port) return 7;
        if (mimage::core::AiServiceClient(restarted.port, restarted.token, 2000).Get(L"/status").status != 200) return 8;
        result = mimage::core::AiServiceClient(restarted.port, restarted.token, 2000).Post(L"/search/item", "{\"item_id\":1,\"top_k\":1}");
        if (result.status != 200 || result.body.find("\"item_id\":1") == std::string::npos) return 13;
        controller.Stop();
        std::cout << "native controller start, reuse, real DINO indexing, search, stop and restart passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
