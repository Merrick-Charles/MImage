#include "Core/AiServiceClient.h"
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    try {
        char token[512]{};
        size_t count = 0;
        if (getenv_s(&count, token, sizeof(token), "AI_SERVICE_TOKEN") != 0 || !count) return 2;
        char fingerprint[128]{};
        size_t fingerprintCount = 0;
        if (getenv_s(&fingerprintCount, fingerprint, sizeof(fingerprint), "AI_CATALOG_FINGERPRINT") != 0) return 2;
        const auto port = std::stoul(argv[1]);
        if (!port || port > 65535) return 2;
        mimage::core::AiServiceClient client(static_cast<uint16_t>(port), token, 30000, fingerprint);
        const std::string body{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
        auto response = std::wstring(argv[2]) == L"GET" ? client.Get(argv[3]) : client.Post(argv[3], body);
        std::cout << response.status << '\n' << response.body;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
