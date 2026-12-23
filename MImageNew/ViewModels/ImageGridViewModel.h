// [主要功能]: 照片网格页面的视图模型 (ViewModel)
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include "Models/ImageItem.h"

namespace MImageNew::viewmodels {

class ImageGridViewModel {
public:
    // 构造函数，初始化视图模型并加载初始数据
    ImageGridViewModel();

    // 加载更多图片数据
    void LoadMore(int count = 100);
    // 刷新图片列表，重新加载数据
    void Refresh();
    // 设置图片过滤条件
    void SetFilter(const std::string& filter);
    // 设置搜索关键字并执行搜索
    void SetSearch(const std::string& query);
    // 设置相册过滤器以显示特定相册的图片
    void SetAlbumFilter(int64_t albumId);
    // 清除所有过滤和搜索条件
    void ClearFilters();

    // 获取当前加载的图片列表
    const std::vector<mimage::models::ImageItem>& GetImages() const;
    // 获取当前加载的图片数量
    size_t GetImageCount() const;
    // 获取满足当前条件的图片总数
    size_t GetTotalCount() const;

    // 设置缩略图显示大小
    void SetThumbnailSize(int size);
    // 获取当前缩略图显示大小
    int GetThumbnailSize() const;

    // 选中指定索引的图片
    void SelectImage(int index);
    // 取消选中指定索引的图片
    void DeselectImage(int index);
    // 清除所有选中状态
    void ClearSelection();
    // 获取已选中图片的索引列表
    const std::vector<int>& GetSelection() const;
    // 检查指定索引的图片是否被选中
    bool IsSelected(int index) const;

private:
    std::vector<mimage::models::ImageItem> m_images;
    int m_offset = 0;
    int m_limit = 500;
    int m_thumbnailSize = 200;
    std::string m_searchQuery;
    std::string m_filter;
    int64_t m_albumId = -1;
    std::vector<int> m_selection;
    size_t m_totalCount = 0;
};

} // namespace MImageNew::viewmodels
