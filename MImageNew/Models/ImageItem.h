// [主要功能]: 照片数据实体模型 (Model)
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace mimage::models {

/// <summary>
/// ImageItem 结构体定义了照片的数据实体模型，
/// 涵盖了基本文件信息、EXIF 元数据以及位置和收藏状态。
/// </summary>
struct ImageItem {
    int64_t     id = 0;                  // 照片记录的唯一标识符
    std::string filePath;                // 照片文件的完整本地路径
    std::string filename;                // 照片文件名（带扩展名）
    int64_t     fileSize = 0;            // 文件大小（字节）
    std::string fileHash;                // 文件内容摘要/哈希值（用于重复检查）
    int         width = 0;               // 图片的像素宽度
    int         height = 0;              // 图片的像素高度
    std::string dateTaken;               // 照片拍摄日期（提取自 EXIF）
    std::string dateAdded;               // 照片导入数据库的日期
    std::string modifiedAt;              // 照片文件的最后修改日期
    std::string cameraModel;             // 相机设备型号（提取自 EXIF）
    std::string lens;                    // 镜头信息（提取自 EXIF）
    std::string focalLength;             // 焦距（提取自 EXIF）
    std::string exposureTime;            // 曝光时间/快门速度（提取自 EXIF）
    int         iso = 0;                 // ISO 感光度（提取自 EXIF）
    std::string aperture;                // 光圈值（提取自 EXIF）
    double      gpsLatitude = 0.0;       // GPS 纬度（提取自 EXIF）
    double      gpsLongitude = 0.0;      // GPS 经度（提取自 EXIF）
    std::string locationName;            // 解析出的地理位置名称
    std::string thumbnailPath;           // 该照片缩略图的存储路径
    bool        favorite = false;        // 是否被标记为“我喜欢”
    int         orientation = 1;         // 图片的 EXIF 旋转方向（1-8）
    uint32_t    dominantColor = 0;       // 图片的主色调 (0xAARRGGBB，0 表示未提取)
    bool        detailsHydrated = true;  // 是否已加载完整的 EXIF 及 GPS 详情 (OPT-18 两阶段水合)

    /// <summary>
    /// 计算照片的长宽比。
    /// 当旋转属性指示照片已旋转 90 度或 270 度时，交换宽高计算比例。
    /// </summary>
    /// <returns>照片的实际显示长宽比。</returns>
    [[nodiscard]] double aspectRatio() const {
        if (width <= 0 || height <= 0) return 1.0;
        const bool rotate90 = orientation >= 5 && orientation <= 8;
        return rotate90
            ? static_cast<double>(height) / width
            : static_cast<double>(width) / height;
    }
};

/// <summary>
/// 规范化光圈值展示文本，避免已含 "f/" 前缀时出现 "f/f/2.8" 重复前缀。
/// </summary>
inline std::string FormatApertureDisplay(std::string_view raw) {
    while (!raw.empty() && raw.front() == ' ') {
        raw.remove_prefix(1);
    }
    if (raw.empty()) return {};
    if (raw.starts_with("f/") || raw.starts_with("F/")) {
        return "f/" + std::string(raw.substr(2));
    }
    return "f/" + std::string(raw);
}

/// <summary>
/// TimelineBucket 表示全图库时间线中的一个粗粒度时间桶。
/// 第一阶段使用 YYYY-MM 月份桶，只保存 key 和数量，供视口跳转估算使用。
/// </summary>
struct TimelineBucket {
    std::string key;
    int count = 0;
};

} // namespace mimage::models
