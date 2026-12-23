// [主要功能]: 非 XAML 核心预编译头文件，供 Core/Data/Image/Task/Watcher/ViewModels 及 DecodeWorker 共享
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <unknwn.h>
#include <restrictederrorinfo.h>
#include <hstring.h>

// Undefine GetCurrentTime macro to prevent
// conflict with Storyboard::GetCurrentTime
#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <wil/cppwinrt_helpers.h>

// Additional Windows APIs
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

// C++ Standard Library
#include <string>
#include <vector>
#include <map>
#include <set>
#include <unordered_set>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <future>
#include <queue>
#include <functional>
#include <optional>
#include <sstream>
#include <fstream>
#include <algorithm>
#include <format>
#include <cmath>
#include <utility>

// Shell APIs
#include <shlobj.h>
#include <shellapi.h>
#include <fileapi.h>

// Using declarations
namespace fs = std::filesystem;
