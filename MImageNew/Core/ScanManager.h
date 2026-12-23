// [主要功能]: 本地文件夹遍历与照片元数据提取器头文件
#pragma once
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include "Models/ImageItem.h"

namespace mimage::data {
    class ImageRepository;
    class LocationRepository;
    class AlbumRepository;
}

namespace mimage::core {

struct ScanResult {
    // 扫描阶段发现的受支持图片文件数量
    int found = 0;
    // 成功写入图库数据库的数量
    int imported = 0;
    // 因重复、格式无效或解析失败而跳过的数量
    int skipped = 0;
    // 面向日志和界面的扫描摘要
    std::string detail;
    // 本次关联到目标相册的图片数量（仅当指定有效 targetAlbumId 时累加）
    int addedToAlbum = 0;
};

// [主要类]: 扫描管理器，用于解析图片文件、读取元数据（包括 EXIF 和 GPS），并批量导入到数据库
class ScanManager {
public:
    ScanManager(
        std::shared_ptr<data::ImageRepository> imageRepo,
        std::shared_ptr<data::LocationRepository> locationRepo,
        std::shared_ptr<data::AlbumRepository> albumRepo = nullptr);

    using ProgressCallback = std::function<void(int current, int total, const std::wstring& filePath)>;

    // [核心方法]: 递归扫描指定文件夹并导入图片，返回成功导入的数量
    int ScanFolder(const std::wstring& folderPath, ProgressCallback progress = nullptr);
    // [核心方法]: 递归扫描文件夹，返回详细统计结果（发现、导入、跳过），可选关联到目标相册
    ScanResult ScanFolderDetailed(
        const std::wstring& folderPath,
        ProgressCallback progress = nullptr,
        int64_t targetAlbumId = -1);
    // [核心方法]: 扫描并导入单个图片文件，并返回详细统计结果，可选关联到目标相册
    ScanResult ScanFilePath(
        const std::wstring& filePath,
        int64_t targetAlbumId = -1);
    ScanResult RefreshFilePath(const std::wstring& filePath);
    ScanResult MoveFilePath(
        const std::wstring& oldPath,
        const std::wstring& newPath);
    // [核心方法]: 获取应用所支持的所有图片文件扩展名列表
    static const std::vector<std::wstring>& SupportedExtensions();

private:
    std::shared_ptr<data::ImageRepository> m_imageRepo;
    std::shared_ptr<data::LocationRepository> m_locationRepo;
    std::shared_ptr<data::AlbumRepository> m_albumRepo;
    // [内部方法]: 判断文件扩展名是否为系统支持的图片格式
    bool IsImageFile(const std::wstring& ext);
    // [内部方法]: 解析单个图片文件的元数据并构建图片实体模型
    models::ImageItem ScanFile(const std::wstring& filePath);
    // [内部方法]: 校验文件是否与数据库中已有图片重复（基于 SHA-256 内容哈希，并支持旧记录按文件大小懒回填哈希）
    bool IsDuplicateOrBackfillHash(const std::wstring& filePath, int64_t fileSize, std::string& outHash);
    // [内部方法]: 解析并反查图片地理坐标对应的位置名称
    void ResolveLocation(models::ImageItem& item);
};

} // namespace mimage::core
