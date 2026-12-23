// [主要功能]: 高性能缩略图生成器，支持常见图片与 RAW 格式
#pragma once
#include <functional>
#include <string>
#include <wincodec.h>
#include <winrt/base.h>
#include "MediaRequest.h"
#include "MediaLoad.h"

namespace mimage::image {

/**
 * @brief 高性能缩略图生成器类
 * 
 * 负责从图像中提取或生成缩略图，并将其缓存保存为JPEG文件。
 * 支持常规图片以及RAW格式图片（支持提取RAW内嵌预览图）。
 */
class ThumbnailGenerator {
public:
    static constexpr uint32_t PipelineVersion = 9; // 768px thumbs + 2400px/8K previews + 300MP/100MB safety limits + Q92 JPEG.

    /**
     * @brief 根据源文件指纹和生成参数构造稳定缓存键
     */
    static MediaCacheKey BuildCacheKey(
        const std::wstring& sourcePath,
        int thumbSize = 768);

    /**
     * @brief 计算指定缓存键对应的最终缩略图路径
     */
    static std::wstring GetCachePath(
        const MediaCacheKey& key,
        const std::wstring& outputDir);

    /**
     * @brief 为指定图像生成缩略图并保存到输出目录
     * 
     * 尝试读取内嵌缩略图；失败后通过 ImageDecoder 解码并按比例缩放。
     * RAW 文件的回退解码当前使用 LibRaw half_size 模式，并非原始全分辨率解码。
     * @param sourcePath 源图像的绝对路径
     * @param outputDir 缩略图输出的保存目录
     * @param thumbSize 缩略图参考尺寸边界（短边长度），默认256像素
     * @return 成功则返回生成的缩略图的绝对文件路径，失败返回空字符串
     */
    static std::wstring Generate(
        const std::wstring& sourcePath,
        const std::wstring& outputDir,
        int thumbSize = 768);

    static std::wstring Generate(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr,
        uint32_t* outDominantColor = nullptr);

    /**
     * @brief 针对RAW格式图像生成缩略图
     * 
     * 优先尝试使用LibRaw提取RAW文件内部嵌入的JPEG缩略图（速度极快），
     * 如果提取失败则回退到完整RAW解码再生成缩略图。
     * @param sourcePath 源RAW图像的绝对路径
     * @param outputDir 缩略图输出的保存目录
     * @param thumbSize 缩略图参考尺寸边界（短边长度），默认256像素
     * @return 成功则返回生成的缩略图的绝对文件路径，失败返回空字符串
     */
    static std::wstring GenerateFromRaw(
        const std::wstring& sourcePath,
        const std::wstring& outputDir,
        int thumbSize = 768);

    static std::wstring GenerateFromRaw(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr,
        uint32_t* outDominantColor = nullptr);

    /**
     * @brief 计算位图的平均/主色调 (0xAARRGGBB)
     */
    static uint32_t ExtractDominantColor(winrt::com_ptr<IWICBitmapSource> source);
    static uint32_t ExtractDominantColorFromPath(const std::wstring& sourcePath);

    static std::wstring GenerateRawPreview(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        bool highQuality,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr);

    static std::wstring GeneratePreview(
        const std::wstring& sourcePath,
        const std::wstring& outputDir,
        int previewSize = 2400,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr);

    static std::wstring GeneratePreview(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr);
private:
    /**
     * @brief 对图像进行缩放，保持宽高比
     * 
     * 缩小图像使较短边的长度等于指定尺寸（size），避免放大原始尺寸较小的图片。
     * @param source 源 WIC 位图源
     * @param size 目标较短边尺寸
     * @return 缩放后的 WIC 位图源，失败返回 nullptr
     */
    static winrt::com_ptr<IWICBitmapSource> ScaleForThumbnail(
        winrt::com_ptr<IWICBitmapSource> source, int size);

    /**
     * @brief 将 WIC 位图源编码为 JPEG 文件并保存
     * @param source 待保存的 WIC 位图源
     * @param outputPath 输出 JPEG 文件的绝对路径
     * @param quality JPEG 编码质量（0-100），默认85
     * @return 保存成功返回 true，失败返回 false
     */
    static bool SaveAsJpeg(
        winrt::com_ptr<IWICBitmapSource> source,
        const std::wstring& outputPath,
        int quality = 92, LoadFailure* failure = nullptr);

    /**
     * @brief 先编码到请求级临时文件，再原子发布到最终缓存路径
     */
    static bool SaveAsJpegAtomically(
        winrt::com_ptr<IWICBitmapSource> source,
        const std::wstring& finalPath, LoadFailure* failure = nullptr);

    static std::wstring GenerateCore(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr,
        uint32_t* outDominantColor = nullptr);

    static std::wstring GenerateFromRawCore(
        const MediaCacheKey& cacheKey,
        const std::wstring& outputDir,
        std::function<bool()> shouldCancel = {},
        LoadFailure* failure = nullptr,
        uint32_t* outDominantColor = nullptr);
};

} // namespace mimage::image
