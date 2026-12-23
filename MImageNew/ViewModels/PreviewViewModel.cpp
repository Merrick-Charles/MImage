// [主要功能]: 单张大图预览的视图模型实现
#include "pch.h"
#include "PreviewViewModel.h"
#include "Core/PhotoManager.h"

namespace MImageNew::viewmodels {

// 构造函数，初始化预览模型对象
PreviewViewModel::PreviewViewModel() {
}

// 内部方法，从数据层获取全量图片列表以供上下文导航
void PreviewViewModel::LoadImageList() {
    auto& pm = mimage::core::PhotoManager::Instance();
    m_imageList = pm.GetImages();
}

// 根据当前的图片ID从数据源中刷新最新信息（如更新了收藏状态后）
void PreviewViewModel::RefreshCurrentImage() {
    if (m_currentImageId < 0) return;

    auto& pm = mimage::core::PhotoManager::Instance();
    auto img = pm.GetImageById(m_currentImageId);
    if (img.has_value() && m_currentIndex < m_imageList.size()) {
        m_imageList[m_currentIndex] = img.value();
    }
}

// 设定指定的本地路径为当前预览图片，如果未找到则默认选中第一张
void PreviewViewModel::SetCurrentImage(const std::string& filePath) {
    LoadImageList();

    for (size_t i = 0; i < m_imageList.size(); ++i) {
        if (m_imageList[i].filePath == filePath ||
            m_imageList[i].thumbnailPath == filePath) {
            m_currentIndex = i;
            m_currentImageId = m_imageList[i].id;
            return;
        }
    }

    // Fallback: if not found, use first image
    if (!m_imageList.empty()) {
        m_currentIndex = 0;
        m_currentImageId = m_imageList[0].id;
    }
}

// 根据给定的数据库ID设定当前预览图片并更新当前索引
void PreviewViewModel::SetCurrentImageById(int64_t imageId) {
    LoadImageList();

    for (size_t i = 0; i < m_imageList.size(); ++i) {
        if (m_imageList[i].id == imageId) {
            m_currentIndex = i;
            m_currentImageId = imageId;
            return;
        }
    }
}

// 执行下一张图片导航，若已是最后一张则不产生操作
void PreviewViewModel::NavigateNext() {
    if (HasNext()) {
        m_currentIndex++;
        m_currentImageId = m_imageList[m_currentIndex].id;
    }
}

// 执行上一张图片导航，若已是第一张则不产生操作
void PreviewViewModel::NavigatePrevious() {
    if (HasPrevious()) {
        m_currentIndex--;
        m_currentImageId = m_imageList[m_currentIndex].id;
    }
}

// 尝试跳转至具体的列表索引，索引合法时更新当前状态并返回 true
bool PreviewViewModel::NavigateToIndex(size_t index) {
    if (index < m_imageList.size()) {
        m_currentIndex = index;
        m_currentImageId = m_imageList[index].id;
        return true;
    }
    return false;
}

// 反转当前预览图片的收藏标记，并立刻刷新其视图状态
void PreviewViewModel::ToggleFavorite() {
    if (m_currentImageId < 0) return;

    auto& pm = mimage::core::PhotoManager::Instance();
    pm.ToggleFavorite(m_currentImageId);
    RefreshCurrentImage();
}

// 切换信息侧边栏或浮窗的显示状态
void PreviewViewModel::ToggleInfoPanel() {
    m_infoVisible = !m_infoVisible;
}

// 强制设定信息栏的可见状态
void PreviewViewModel::SetInfoVisible(bool visible) {
    m_infoVisible = visible;
}

// 安全地返回当前正在预览的图片模型结构，若无则返回 nullopt
std::optional<mimage::models::ImageItem> PreviewViewModel::GetCurrentImage() const {
    if (m_currentIndex < m_imageList.size()) {
        return m_imageList[m_currentIndex];
    }
    return std::nullopt;
}

// 提取当前图片的来源文件路径
std::string PreviewViewModel::GetImageSource() const {
    auto img = GetCurrentImage();
    if (img.has_value()) {
        return img->filePath;
    }
    return "";
}

// 提取当前图片的完整大图路径
std::string PreviewViewModel::GetFullImagePath() const {
    auto img = GetCurrentImage();
    if (img.has_value()) {
        return img->filePath;
    }
    return "";
}

// 提取当前图片的缩略图路径，若无缩略图则回退为原图路径
std::string PreviewViewModel::GetThumbnailPath() const {
    auto img = GetCurrentImage();
    if (img.has_value()) {
        if (!img->thumbnailPath.empty()) {
            return img->thumbnailPath;
        }
        return img->filePath;
    }
    return "";
}

// 返回当前图片是否收藏的快捷判断
bool PreviewViewModel::IsFavorite() const {
    auto img = GetCurrentImage();
    return img.has_value() && img->favorite;
}

// 获取当前信息面板是否处于打开状态
bool PreviewViewModel::IsInfoVisible() const {
    return m_infoVisible;
}

// 返回当前图片在整体浏览队列中的位置索引
size_t PreviewViewModel::GetCurrentIndex() const {
    return m_currentIndex;
}

// 返回当前队列包含的照片总数
size_t PreviewViewModel::GetTotalCount() const {
    return m_imageList.size();
}

// 暴露出内部保存的所有图片队列集合，用于网格或底栏预览等
const std::vector<mimage::models::ImageItem>& PreviewViewModel::GetImageList() const {
    return m_imageList;
}

// 查询并返回当前图片绑定的所有标签名称集合
std::vector<std::string> PreviewViewModel::GetTags() const {
    if (m_currentImageId < 0) return {};

    auto& pm = mimage::core::PhotoManager::Instance();
    return pm.GetTagsForImage(m_currentImageId);
}

// 判定当前是否具备向左/上一张导航的条件
bool PreviewViewModel::HasPrevious() const {
    return m_currentIndex > 0;
}

// 判定当前是否具备向右/下一张导航的条件
bool PreviewViewModel::HasNext() const {
    return m_currentIndex + 1 < m_imageList.size();
}

} // namespace MImageNew::viewmodels
