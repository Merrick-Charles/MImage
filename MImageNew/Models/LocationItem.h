// [主要功能]: 位置数据实体模型 (Model)
#pragma once
#include <cstdint>
#include <string>

namespace mimage::models {

/// <summary>
/// LocationItem 结构体定义了地理位置的数据实体模型，
/// 用于汇总某个地理坐标附近的照片数量。
/// </summary>
struct LocationItem {
    int64_t     id = 0;                  // 记录的唯一标识符
    double      latitude = 0.0;          // 该位置的中心纬度
    double      longitude = 0.0;         // 该位置的中心经度
    std::string city;                    // 反向地理编码得到的城市名称
    std::string country;                 // 反向地理编码得到的国家名称
    std::string geohash;                 // 地理坐标的哈希编码，用于快速聚类和空间搜索
    int         imageCount = 0;          // 在该位置附近拍摄的照片数量

    /// <summary>
    /// 获取用于 UI 显示的地理位置名称。
    /// 优先返回“城市, 国家”格式，缺失部分则省略，全部未知返回 "Unknown"。
    /// </summary>
    /// <returns>格式化后的位置显示名称。</returns>
    [[nodiscard]] std::string displayName() const {
        if (!city.empty() && !country.empty())
            return city + ", " + country;
        if (!city.empty()) return city;
        if (!country.empty()) return country;
        return "Unknown";
    }
};

} // namespace mimage::models
