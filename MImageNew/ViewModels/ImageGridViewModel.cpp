// [主要功能]: 照片网格页面的视图模型实现
#include "pch.h"
#include "ImageGridViewModel.h"
#include "Core/PhotoManager.h"
#include <algorithm>

namespace MImageNew::viewmodels {

// 构造函数，初始化视图模型并触发数据刷新
ImageGridViewModel::ImageGridViewModel() {
    Refresh();
}

// 加载更多图片，根据指定的数量或默认分页限制加载数据
void ImageGridViewModel::LoadMore(int count) {
    auto& pm = mimage::core::PhotoManager::Instance();
    int pageSize = count > 0 ? count : m_limit;
    auto more = pm.GetImages(pageSize, m_offset);

    if (!m_searchQuery.empty()) {
        more = pm.Search(m_searchQuery, pageSize);
    }

    m_images.insert(m_images.end(), more.begin(), more.end());
    m_offset += static_cast<int>(more.size());
}

// 刷新列表，清空当前数据并根据相册或搜索条件重新加载首批图片
void ImageGridViewModel::Refresh() {
    m_offset = 0;
    m_images.clear();
    m_selection.clear();

    auto& pm = mimage::core::PhotoManager::Instance();

    if (m_albumId > 0) {
        m_images = pm.GetImagesByAlbum(m_albumId);
    } else if (!m_searchQuery.empty()) {
        m_images = pm.Search(m_searchQuery, m_limit);
    } else {
        m_images = pm.GetImages(m_limit, 0);
    }

    m_offset = static_cast<int>(m_images.size());
    m_totalCount = pm.GetImageCount();
}

// 设置过滤条件并刷新图片列表
void ImageGridViewModel::SetFilter(const std::string& filter) {
    m_filter = filter;
    Refresh();
}

// 设置搜索查询参数并执行搜索，若查询为空则重置并刷新
void ImageGridViewModel::SetSearch(const std::string& query) {
    m_searchQuery = query;
    m_offset = 0;
    m_images.clear();
    m_selection.clear();

    if (query.empty()) {
        Refresh();
        return;
    }

    auto& pm = mimage::core::PhotoManager::Instance();
    m_images = pm.Search(query, m_limit);
    m_offset = static_cast<int>(m_images.size());
    m_totalCount = m_images.size();
}

// 按相册ID过滤图片，若ID无效则重置并刷新
void ImageGridViewModel::SetAlbumFilter(int64_t albumId) {
    m_albumId = albumId;
    m_offset = 0;
    m_images.clear();
    m_selection.clear();

    if (albumId <= 0) {
        Refresh();
        return;
    }

    auto& pm = mimage::core::PhotoManager::Instance();
    m_images = pm.GetImagesByAlbum(albumId);
    m_offset = static_cast<int>(m_images.size());
    m_totalCount = m_images.size();
}

// 清理所有过滤与搜索参数，恢复默认显示状态并刷新
void ImageGridViewModel::ClearFilters() {
    m_searchQuery.clear();
    m_filter.clear();
    m_albumId = -1;
    Refresh();
}

// 获取当前管理的图片集合
const std::vector<mimage::models::ImageItem>& ImageGridViewModel::GetImages() const {
    return m_images;
}

// 获取当前已加载的图片数量
size_t ImageGridViewModel::GetImageCount() const {
    return m_images.size();
}

// 获取符合当前过滤条件的总图片数量
size_t ImageGridViewModel::GetTotalCount() const {
    return m_totalCount;
}

// 设置缩略图的显示大小，确保在100到400的合法范围内
void ImageGridViewModel::SetThumbnailSize(int size) {
    if (size >= 100 && size <= 400) {
        m_thumbnailSize = size;
    }
}

// 获取当前的缩略图尺寸
int ImageGridViewModel::GetThumbnailSize() const {
    return m_thumbnailSize;
}

// 选中指定索引位置的图片，若尚未选中则将其加入选中列表
void ImageGridViewModel::SelectImage(int index) {
    if (index >= 0 && static_cast<size_t>(index) < m_images.size()) {
        if (!IsSelected(index)) {
            m_selection.push_back(index);
        }
    }
}

// 从选中列表中移除指定索引位置的图片
void ImageGridViewModel::DeselectImage(int index) {
    auto it = std::find(m_selection.begin(), m_selection.end(), index);
    if (it != m_selection.end()) {
        m_selection.erase(it);
    }
}

// 清空所有的选中状态
void ImageGridViewModel::ClearSelection() {
    m_selection.clear();
}

// 获取当前所有被选中图片的索引集合
const std::vector<int>& ImageGridViewModel::GetSelection() const {
    return m_selection;
}

// 判断特定索引的图片是否处于被选中状态
bool ImageGridViewModel::IsSelected(int index) const {
    return std::find(m_selection.begin(), m_selection.end(), index) != m_selection.end();
}

} // namespace MImageNew::viewmodels
