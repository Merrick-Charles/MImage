// [主要功能]: 相册数据实体模型 (Model)
#pragma once
#include <cstdint>
#include <string>

namespace mimage::models {

/// <summary>
/// AlbumItem 结构体定义了相册的数据实体模型，
/// 用于在内存中表示数据库中的一条相册记录。
/// </summary>
struct AlbumItem {
    int64_t     id = 0;                  // 相册的唯一标识符
    std::string name;                    // 相册的显示名称
    int64_t     coverImageId = 0;        // 封面图片在数据库中的关联 ID
    std::string createdAt;               // 相册创建时间，通常格式为 ISO-8601 或时间戳字符串
    int         imageCount = 0;          // 相册内包含的照片总数
    std::string coverThumbnailPath;      // 相册封面缩略图的本地绝对或相对路径
};

} // namespace mimage::models
