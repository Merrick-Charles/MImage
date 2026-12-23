// [主要功能]: 图像解码器，封装多种图片格式的加载
#pragma once
#include <wincodec.h>
#include <winrt/base.h>
#include "MediaLoad.h"

namespace mimage::image {

/**
 * @brief 解码后的图像数据结构
 * 
 * 包含解码生成的WIC位图源对象，以及图像的原始宽高信息。
 */
struct DecodedImage {
    winrt::com_ptr<IWICBitmapSource> bitmap; // WIC 位图源对象，通常转换为 32bpp BGRA 格式
    int width = 0;                           // 图像原始宽度（像素）
    int height = 0;                          // 图像原始高度（像素）
    LoadFailure failure;
};

/**
 * @brief 超高分辨率视口瓦片数据结构 (OPT-23)
 * 包含流式解码出的 32bpp BGRA 像素缓冲与视口几何信息
 */
struct DecodedTile {
    std::vector<uint8_t> bgraPixels; // 32bpp BGRA 像素数据 (width * height * 4)
    int roiX = 0;                     // 瓦片在原图显示坐标系中的 X 偏移
    int roiY = 0;                     // 瓦片在原图显示坐标系中的 Y 偏移
    int roiWidth = 0;                 // 瓦片实际像素宽度
    int roiHeight = 0;                // 瓦片实际像素高度
    int originalWidth = 0;            // 原图显示总宽度
    int originalHeight = 0;           // 原图显示总高度
    LoadFailure failure;
};

constexpr int UltraHighResThresholdDimension = 10000;
constexpr int64_t UltraHighResThresholdPixels = 70'000'000LL; // 7000 万像素 (70MP；允许 8K/50MP-64MP 原分辨率直出)
constexpr int UltraHighResBaseDecodeSize = 7680;              // 超大原图 (100MP-300MP) 基础全景预览封顶 8K 长边 (安全低于 D3D 16384 上限)

/**
 * @brief 判断图像是否属于超高分辨率 (>= 8192px 或 >= 50MP)
 */
inline bool IsUltraHighResolution(int width, int height) noexcept {
    if (width <= 0 || height <= 0) return false;
    if (width >= UltraHighResThresholdDimension || height >= UltraHighResThresholdDimension) {
        return true;
    }
    return (static_cast<int64_t>(width) * static_cast<int64_t>(height)) >= UltraHighResThresholdPixels;
}


/**
 * @brief 图像解码器类
 * 
 * 封装了对常规图像（通过 WIC）和 RAW 图像（通过 LibRaw）的加载和解码操作，
 * 统一输出标准格式的 WIC 位图源。
 */
class ImageDecoder {
public:
    /**
     * @brief 使用 WIC 解码标准图像格式（如 JPEG, PNG 等）
     * @param filePath 图像文件的绝对路径
     * @param targetSize 正值时先缩小到目标短边再应用 EXIF 方向，0 保持原尺寸
     * @return 包含解码位图和宽高的 DecodedImage 结构体
     */
    static DecodedImage Decode(const std::wstring& filePath, int targetSize = 0);
    static DecodedImage DecodeVideo(const std::wstring& filePath, int targetSize);

    /**
     * @brief 使用 LibRaw 解码 RAW 格式图像
     * 
     * 内部使用半尺寸(half_size)快速解码模式，以提升预览加载速度。
     * @param filePath RAW图像文件的绝对路径
     * @return 包含解码位图和宽高的 DecodedImage 结构体
     */
    static DecodedImage DecodeRaw(
        const std::wstring& filePath,
        bool halfSize = true,
        std::function<bool()> shouldCancel = {});

    /**
     * @brief 自动检测文件格式并执行合适的解码策略
     * 
     * 通过文件扩展名区分RAW文件和普通文件，DNG格式优先尝试WIC解码，失败则回退到LibRaw解码。
     * @param filePath 图像文件的绝对路径
     * @return 包含解码位图和宽高的 DecodedImage 结构体
     */
    static DecodedImage DecodeAuto(const std::wstring& filePath,
        std::function<bool()> shouldCancel = {}, int targetSize = 0);

    /**
     * @brief 将内存中的裸像素数据封装为 WIC 位图源
     * @param data 像素数据指针
     * @param width 图像宽度
     * @param height 图像高度
     * @param stride 每行像素所占的字节数（步长）
     * @return 转换后的 32bpp BGRA 格式 WIC 位图源，失败返回 nullptr
     */
    static winrt::com_ptr<IWICBitmapSource> CreateBitmapFromPixels(
        const uint8_t* data, int width, int height, int stride);

    static winrt::com_ptr<IWICBitmapSource> NormalizeOrientation(
        winrt::com_ptr<IWICBitmapSource> source,
        winrt::com_ptr<IWICBitmapFrameDecode> frame, int targetSize = 0,
        bool embeddedThumbnail = false); // Unknown thumbnail direction returns null for main-frame fallback.
    static winrt::com_ptr<IWICBitmapSource> ScaleToSize(
        winrt::com_ptr<IWICBitmapSource> source, int size);

    /**
     * @brief 解码指定文件中的局部视口区域（ROI），支持超大原图流式裁剪解码而无需解出整张图片 (OPT-23)
     * @param filePath 图像文件绝对路径
     * @param roiX 显示坐标系下的 X 起点
     * @param roiY 显示坐标系下的 Y 起点
     * @param roiWidth 显示坐标系下的宽度
     * @param roiHeight 显示坐标系下的高度
     * @param shouldCancel 取消检查回调
     * @return 包含 BGRA 像素与几何信息的 DecodedTile
     */
    static DecodedTile DecodeRegion(
        const std::wstring& filePath,
        int roiX,
        int roiY,
        int roiWidth,
        int roiHeight,
        std::function<bool()> shouldCancel = {});

    /**
     * @brief 快速探测文件分辨率与方向（仅读取文件头元数据，不分配像素内存）(OPT-23)
     */
    static bool ProbeDimensions(
        const std::wstring& filePath,
        int& width,
        int& height,
        int& orientation);

    /**
     * @brief 在当前 COM apartment 创建 WIC 图像工厂对象
     * @return WICImagingFactory 实例指针
     */
    static winrt::com_ptr<IWICImagingFactory> GetFactory();
};

} // namespace mimage::image
