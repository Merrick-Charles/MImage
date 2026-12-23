// [主要功能]: 图片 EXIF 元数据（拍摄参数、GPS）读取器
#pragma once
#include <string>
#include <set>

namespace mimage::image {

/**
 * @brief EXIF 元数据结构体
 * 
 * 包含图像的维度、拍摄参数（快门、光圈、ISO等）、设备型号以及GPS位置信息。
 */
struct ExifData {
    int         width = 0;          // 图像宽度（像素）
    int         height = 0;         // 图像高度（像素）
    int         orientation = 1;    // 图像方向（1表示正常，符合EXIF方向规范）
    std::string dateTaken;          // 拍摄日期与时间，格式通常为 ISO 8601
    std::string cameraModel;        // 相机型号或设备型号
    std::string lens;               // 镜头型号
    std::string focalLength;        // 焦距（格式例如："50mm"）
    std::string exposureTime;       // 曝光时间/快门速度（格式例如："1/200s" 或 "2s"）
    int         iso = 0;            // ISO感光度
    std::string aperture;           // 光圈大小（格式例如："f/2.8"）
    double      gpsLatitude = 0.0;  // GPS纬度，正值表示北纬，负值表示南纬
    double      gpsLongitude = 0.0; // GPS经度，正值表示东经，负值表示西经
    bool        hasGps = false;     // 是否包含有效的GPS地理位置信息
};

/**
 * @brief EXIF信息读取类
 * 
 * 提供从普通图片格式或RAW格式图像中提取EXIF元数据的功能。
 */
class ExifReader {
public:
    /**
     * @brief 使用 WIC 从标准图像文件中读取EXIF信息
     * @param filePath 图像文件的绝对路径
     * @return 解析后填充的 ExifData 结构体
     */
    static ExifData ReadFromWic(const std::wstring& filePath);

    /**
     * @brief 使用 LibRaw 从 RAW 格式图像文件中读取EXIF信息
     * @param filePath RAW图像文件的绝对路径
     * @return 解析后填充的 ExifData 结构体
     */
    static ExifData ReadFromRaw(const std::wstring& filePath);

    /**
     * @brief 自动判断图像格式并读取相应的EXIF信息
     * 
     * 会根据文件后缀名自动选择调用 ReadFromRaw 或 ReadFromWic，
     * 是外部获取EXIF数据的首选推荐方法。
     * @param filePath 图像文件的绝对路径
     * @return 解析后填充的 ExifData 结构体
     */
    static ExifData Read(const std::wstring& filePath);
};

} // namespace mimage::image
