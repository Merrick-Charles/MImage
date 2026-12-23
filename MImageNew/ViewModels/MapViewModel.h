// [主要功能]: 地图足迹页面的视图模型 (ViewModel)
#pragma once
#include <string>
#include <vector>
#include "Models/LocationItem.h"
#include "Core/PhotoManager.h"

namespace MImageNew::viewmodels {

class MapViewModel {
public:
    // 构造函数，初始化地图视图模型
    MapViewModel();
    // 获取所有带有位置信息的图片数据，返回格式化后的JSON字符串
    std::string GetLocationsJson();
private:
    mimage::core::PhotoManager& m_photoManager;
};

} // namespace MImageNew::viewmodels
