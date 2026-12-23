// [主要功能]: 单张大图预览的视图模型 (ViewModel)
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <optional>
#include "Models/ImageItem.h"

namespace MImageNew::viewmodels {

class PreviewViewModel {
public:
    // 构造函数，初始化预览视图模型
    PreviewViewModel();

    // 根据文件路径设置当前需要预览的图片
    void SetCurrentImage(const std::string& filePath);
    // 根据唯一的图片ID设置当前需要预览的图片
    void SetCurrentImageById(int64_t imageId);
    // 导航到当前列表中的下一张图片
    void NavigateNext();
    // 导航到当前列表中的上一张图片
    void NavigatePrevious();
    // 直接导航到指定的图片索引位置，成功返回true
    bool NavigateToIndex(size_t index);

    // 切换当前图片的收藏状态
    void ToggleFavorite();
    // 切换图片详细信息面板的显示/隐藏状态
    void ToggleInfoPanel();
    // 显式设置图片详细信息面板是否可见
    void SetInfoVisible(bool visible);

    // 获取当前正在预览的图片模型对象（可能为空）
    std::optional<mimage::models::ImageItem> GetCurrentImage() const;
    // 获取当前预览图片的资源源路径
    std::string GetImageSource() const;
    // 获取当前预览图片的完整原始路径
    std::string GetFullImagePath() const;
    // 获取当前预览图片的缩略图路径
    std::string GetThumbnailPath() const;

    // 检查当前预览的图片是否已被标记为收藏
    bool IsFavorite() const;
    // 检查右侧详细信息面板当前是否处于可见状态
    bool IsInfoVisible() const;

    // 获取当前预览图片在整个列表中的索引
    size_t GetCurrentIndex() const;
    // 获取当前可供预览的图片总数量
    size_t GetTotalCount() const;

    // 获取当前用于导航的完整图片列表
    const std::vector<mimage::models::ImageItem>& GetImageList() const;
    // 获取关联到当前预览图片的所有标签
    std::vector<std::string> GetTags() const;

    // Navigation state
    // 判断当前图片之前是否还有图片可供导航
    bool HasPrevious() const;
    // 判断当前图片之后是否还有图片可供导航
    bool HasNext() const;

private:
    void LoadImageList();
    void RefreshCurrentImage();

    std::vector<mimage::models::ImageItem> m_imageList;
    size_t m_currentIndex = 0;
    int64_t m_currentImageId = -1;
    bool m_infoVisible = false;
};

} // namespace MImageNew::viewmodels
