#pragma once
#include "Core/DiagnosticLog.h"
#include "LoadMetrics.h"
#include <chrono>
#include <string>
#include <winrt/base.h>

namespace mimage::image {
// A start without a matching finish helps locate an unresponsive codec/OS call.
template<class Operation>
int TraceCodecCall(const std::string& stage, const std::wstring& source, Operation&& operation) {
    LoadMetricScope metric(LoadMetric::CodecCall);
    const auto specific = stage == "RAW open" || stage == "RAW embedded open" ? LoadMetric::RawOpen :
        stage == "RAW unpack" || stage == "RAW embedded unpack" ? LoadMetric::RawUnpack :
        stage == "RAW process" ? LoadMetric::RawProcess :
        stage == "WIC scale/orientation" ? LoadMetric::WicTransform : LoadMetric::WicPixelEncode;
    LoadMetricScope stageMetric(specific);
    const auto identity = " stage=" + stage + " source=" + winrt::to_string(source);
    const auto started = std::chrono::steady_clock::now();
    core::DiagnosticLog::Write("DECODE", "begin" + identity, true);
    const int code = operation();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    core::DiagnosticLog::Write("DECODE", "finish" + identity + " elapsedMs=" +
        std::to_string(elapsed) + " code=" + std::to_string(code), true);
    return code;
}
}
