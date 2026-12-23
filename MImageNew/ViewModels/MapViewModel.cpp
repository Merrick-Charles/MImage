// [主要功能]: 地图足迹页面的视图模型实现
#include "pch.h"
#include <nlohmann/json.hpp>
#include "MapViewModel.h"
#include "Core/PhotoManager.h"

namespace MImageNew::viewmodels {
using json = nlohmann::json;

// 构造函数，获取核心图片管理器(PhotoManager)的实例
MapViewModel::MapViewModel()
    : m_photoManager(mimage::core::PhotoManager::Instance()) {
}

// 获取并转换图片的地理位置数据，将其封装为便于前端或地图组件读取的JSON格式
std::string MapViewModel::GetLocationsJson() {
    auto locations = m_photoManager.GetMapData();
    json j = json::array();
    for (const auto& loc : locations) {
        json item;
        item["id"] = loc.id;
        item["latitude"] = loc.latitude;
        item["longitude"] = loc.longitude;
        item["displayName"] = loc.displayName();
        item["city"] = loc.city;
        item["country"] = loc.country;
        item["imageCount"] = loc.imageCount;
        j.push_back(item);
    }
    return j.dump();
}

} // namespace MImageNew::viewmodels
