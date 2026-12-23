#pragma once
#include "Core/Localization.h"
#include <string>
#include <string_view>

namespace mimage::ui {

// Decoder workers and the diagnostic log use the original stage identifiers.
// Translate on display, leaving arbitrary OS and codec error details intact.
inline std::string LoadFailureText(const std::string& text) {
    if (!i18n::IsEnglish()) return text;
    constexpr std::string_view limit = "图像尺寸超出安全上限";
    if (text.starts_with(limit)) return "Image dimensions exceed the safety limit" + text.substr(limit.size());
    static constexpr struct { std::string_view source; const char* english; } messages[] = {
        { "图像尺寸无效 (0x0)", "Invalid image dimensions (0x0)" },
        { "图片数据库记录不存在", "Missing library record" },
        { "等待缩略图生成", "Waiting for thumbnail" },
        { "缩略图任务", "Thumbnail task" },
        { "生成缩略图", "Generate thumbnail" },
        { "保存缩略图数据库记录", "Save thumbnail record" },
        { "缩略图请求", "Thumbnail request" },
        { "后台缩略图", "Background thumbnail" },
        { "创建 WIC 工厂", "Initialize WIC" },
        { "WIC 打开文件", "WIC open file" },
        { "WIC 读取首帧", "WIC read first frame" },
        { "WIC 获取尺寸", "WIC read dimensions" },
        { "WIC 尺寸校验", "WIC dimension check" },
        { "应用图片方向", "Apply image orientation" },
        { "WIC 创建格式转换器", "WIC create converter" },
        { "WIC 转换像素格式", "WIC convert pixels" },
        { "WIC 解码", "WIC decode" },
        { "WIC 方向矫正失败", "WIC orientation correction failed" },
        { "RAW 尺寸校验", "RAW dimension check" },
        { "RAW 传感器尺寸校验", "RAW sensor dimension check" },
        { "WIC 缩略图尺寸校验", "WIC thumbnail dimension check" },
        { "RAW 内嵌预览尺寸校验", "RAW preview dimension check" },
        { "RAW 内嵌位图尺寸校验", "RAW bitmap dimension check" },
        { "等待共享图片任务", "Waiting for shared image task" },
        { "图片任务", "Image task" },
        { "未知异常", "Unknown error" },
        { "图片生成", "Image generation" },
        { "解码器未返回可用图像", "The decoder did not return a usable image" }
    };
    for (const auto& message : messages) {
        if (text == message.source) return message.english;
    }
    return text;
}

} // namespace mimage::ui
