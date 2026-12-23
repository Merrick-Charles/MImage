// [主要功能]: 相册上下文导入后的视图保持与状态提示策略
#pragma once
#include <cstdint>
#include "Core/Localization.h"
#include <string>
#include "Core/ScanManager.h"

namespace mimage::core {
using mimage::i18n::Tr;

// 决定导入完成后的目标相册视图：
// - 若当前仍选中某个有效相册，则保持在该相册（不跳回“所有照片”主页面）；
// - 若侧边栏因列表重建暂时未选中，但导入发起自有效相册且相册仍存在，则保持原目标相册；
// - 其余情况（全局导入或目标相册已删除）回退至“所有照片” (-1)。
inline int64_t ResolvePostImportAlbumId(
    int64_t activeAlbumIdAtStart,
    int64_t currentSelectedAlbumId,
    bool candidateAlbumExists) noexcept
{
    if (currentSelectedAlbumId > 0) {
        return candidateAlbumExists ? currentSelectedAlbumId : -1;
    }
    if (activeAlbumIdAtStart > 0 && candidateAlbumExists) {
        return activeAlbumIdAtStart;
    }
    return -1;
}

// 生成面向底部状态栏的导入摘要文案（兼容全局图库导入与相册内导入）。
inline std::string FormatImportStatusMessage(
    const ScanResult& result,
    int64_t targetAlbumId = -1)
{
    if (result.found == 0) {
        if (!result.detail.empty()) {
            return Tr("导入失败：", "Import failed: ") + result.detail;
        }
        return Tr("未找到受支持的图片文件", "No supported images found");
    }

    if (targetAlbumId > 0 && result.addedToAlbum > 0) {
        if (i18n::IsEnglish()) {
            auto text = "Added " + std::to_string(result.addedToAlbum) +
                (result.addedToAlbum == 1 ? " image" : " images") + " to this album";
            if (result.imported > 0) text += " (new imports: " + std::to_string(result.imported) + ")";
            return text;
        }
        if (result.imported > 0) {
            return "已将 " + std::to_string(result.addedToAlbum) +
                " 张图片添加到当前相册（新入库 " + std::to_string(result.imported) + " 张）";
        }
        return "已将图库中已有的 " + std::to_string(result.addedToAlbum) +
            " 张图片添加到当前相册";
    }

    if (result.imported == 0) {
        if (!result.detail.empty()) {
            return result.detail;
        }
        return Tr("共扫描 ", "Scanned ") + std::to_string(result.found) + Tr(" 张图片，均已存在于图库", " images. All are already in the library");
    }

    if (i18n::IsEnglish()) {
        return "Scanned " + std::to_string(result.found) + ", imported " +
            std::to_string(result.imported) + " and skipped " + std::to_string(result.skipped);
    }
    return "共扫描 " + std::to_string(result.found) + " 张图片，新导入 " +
        std::to_string(result.imported) + " 张，跳过 " + std::to_string(result.skipped) + " 张";
}

} // namespace mimage::core
