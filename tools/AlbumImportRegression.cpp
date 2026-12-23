#include "pch.h"
#include "Core/AlbumImportPolicy.h"
#include "Core/AppSettings.h"
#include "Views/LoadFailureText.h"
#include "Core/ScanManager.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/AlbumRepository.h"
#include "Data/LocationRepository.h"
#include "Image/MediaFormats.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <iostream>

static void Require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

namespace {
// Minimal valid 1x1 PNG payload with a unique trailing chunk comment byte so each test image has a distinct SHA-256 hash.
void WriteTinyPngFile(const std::filesystem::path& path, unsigned char variantByte) {
    static const unsigned char kBasePng[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
        0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41,
        0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
        0x00, 0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D,
        0xB0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
        0x44, 0xAE, 0x42, 0x60, 0x82
    };
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    Require(static_cast<bool>(out), "failed to open temporary PNG test file for writing");
    out.write(reinterpret_cast<const char*>(kBasePng), sizeof(kBasePng));
    out.put(static_cast<char>(variantByte));
    out.flush();
    Require(static_cast<bool>(out), "failed to flush temporary PNG test file");
}
} // namespace

int main() {
    auto& database = mimage::data::Database::Instance();
    const auto tempRoot = std::filesystem::temp_directory_path() /
        (L"MImage_AlbumImportRegression_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code cleanupEc;
    std::filesystem::remove_all(tempRoot, cleanupEc);

    try {
        Require(database.Initialize(L":memory:"), "in-memory database initialization failed");
        sqlite3* db = database.GetHandle();
        Require(db != nullptr, "database handle missing");

        auto imageRepoPtr = std::make_shared<mimage::data::ImageRepository>(db);
        auto albumRepoPtr = std::make_shared<mimage::data::AlbumRepository>(db);
        auto locationRepoPtr = std::make_shared<mimage::data::LocationRepository>(db);
        auto& imageRepo = *imageRepoPtr;
        auto& albumRepo = *albumRepoPtr;

        mimage::models::ImageItem img;
        img.filePath = "C:\\Pictures\\sample-01.jpg";
        img.filename = "sample-01.jpg";
        img.fileSize = 1024;
        img.fileHash = "deadbeef01";
        img.width = 1600;
        img.height = 1200;
        img.dateAdded = "2026-11-21T09:00:00";
        img.dateTaken = "2026-11-21T08:30:00";
        img.modifiedAt = "2026-11-21T08:30:00";

        const int inserted = imageRepo.InsertBatch({ img });
        Require(inserted == 1, "InsertBatch failed to insert sample image");
        auto stored = imageRepo.GetByPath(img.filePath);
        Require(stored.has_value() && stored->id > 0, "inserted image not queryable by path");

        auto byHash = imageRepo.GetByHash("deadbeef01");
        Require(byHash.has_value() && byHash->id == stored->id,
            "ImageRepository::GetByHash failed to find image by file_hash");
        Require(!imageRepo.GetByHash("").has_value() && !imageRepo.GetByHash("nonexistent").has_value(),
            "ImageRepository::GetByHash should return nullopt for empty or unknown hash");

        const int64_t albumId = albumRepo.Create("1");
        Require(albumId > 0, "album creation failed");
        Require(imageRepo.GetCountByAlbum(albumId) == 0, "empty album GetCountByAlbum should be 0");

        Require(albumRepo.AddImage(albumId, stored->id), "AlbumRepository::AddImage returned false");
        auto ids = albumRepo.GetImageIds(albumId);
        Require(ids.size() == 1 && ids[0] == stored->id,
            "AlbumRepository::AddImage did not persist image row into album_images");

        auto albumItems = imageRepo.GetByAlbum(albumId, 100, 0, false);
        Require(albumItems.size() == 1 && albumItems[0].id == stored->id,
            "ImageRepository::GetByAlbum did not return added image");
        Require(imageRepo.GetCountByAlbum(albumId) == 1,
            "ImageRepository::GetCountByAlbum did not match album image count");

        auto albums = albumRepo.GetAll();
        Require(albums.size() == 1 && albums[0].imageCount == 1,
            "AlbumRepository::GetAll imageCount mismatch after AddImage");

        // Idempotent duplicate add keeps count at 1 without failing.
        Require(albumRepo.AddImage(albumId, stored->id), "duplicate AddImage should succeed idempotently");
        Require(albumRepo.GetImageIds(albumId).size() == 1, "duplicate AddImage created extra rows");

        Require(albumRepo.RemoveImage(albumId, stored->id), "RemoveImage failed");
        Require(albumRepo.GetImageIds(albumId).empty(), "RemoveImage did not clear album_images row");
        Require(imageRepo.GetCountByAlbum(albumId) == 0, "GetCountByAlbum should return 0 after RemoveImage");

        // Guard invalid IDs cleanly.
        Require(!albumRepo.AddImage(0, stored->id) && !albumRepo.AddImage(albumId, -1),
            "invalid IDs should be rejected");
        Require(imageRepo.GetCountByAlbum(0) == 0 && imageRepo.GetCountByAlbum(-1) == 0,
            "GetCountByAlbum should return 0 for invalid album IDs");

        // UTF-8 non-ASCII paths and album names round-trip properly across InsertBatch/GetByPath/GetByAlbum.
        mimage::models::ImageItem utf8Img;
        utf8Img.filePath = "C:\\\xE5\x9B\xBE\xE7\x89\x87\\\xE6\xB5\x8B\xE8\xAF\x95_01.jpg";
        utf8Img.filename = "\xE6\xB5\x8B\xE8\xAF\x95_01.jpg";
        utf8Img.fileSize = 2048;
        utf8Img.fileHash = "deadbeef02";
        utf8Img.width = 800;
        utf8Img.height = 600;
        utf8Img.dateAdded = "2026-11-21T09:05:00";
        utf8Img.dateTaken = "2026-11-21T09:00:00";
        utf8Img.modifiedAt = "2026-11-21T09:00:00";

        Require(imageRepo.InsertBatch({ utf8Img }) == 1, "InsertBatch failed for UTF-8 non-ASCII path");
        auto utf8Stored = imageRepo.GetByPath(utf8Img.filePath);
        Require(utf8Stored.has_value() && utf8Stored->id > 0, "UTF-8 image not queryable by path");

        const int64_t utf8AlbumId = albumRepo.Create("\xE6\xB5\x8B\xE8\xAF\x95\xE7\x9B\xB8\xE5\x86\x8C");
        Require(utf8AlbumId > 0, "UTF-8 album creation failed");
        Require(albumRepo.AddImage(utf8AlbumId, utf8Stored->id), "AddImage failed for UTF-8 album/image");
        auto utf8AlbumItems = imageRepo.GetByAlbum(utf8AlbumId, 100, 0, false);
        Require(utf8AlbumItems.size() == 1 && utf8AlbumItems[0].filePath == utf8Img.filePath,
            "GetByAlbum failed to round-trip UTF-8 image path");
        Require(imageRepo.GetCount() == 2 && imageRepo.GetCountByAlbum(utf8AlbumId) == 1,
            "GetCountByAlbum must return album-scoped count instead of global library count");

        // End-to-end ScanManager album import tests:
        // 1) Importing a brand-new image file directly into an album inserts AND links to album.
        // 2) Importing an already-in-library file (same path) into another album still links it to that album.
        // 3) Importing a duplicate-hash copy (different path, identical bytes) into an album links the existing hash-matched image.
        // 4) Importing a folder into an album links new, existing-path, and duplicate-hash files alike.
        mimage::core::ScanManager scanManager(imageRepoPtr, locationRepoPtr, albumRepoPtr);

        const auto fileA = tempRoot / L"single" / L"photo_a.png";
        const auto fileACopy = tempRoot / L"copies" / L"photo_a_copy.png";
        const auto folderImportDir = tempRoot / L"folder_import";
        const auto folderNewFile = folderImportDir / L"photo_b.png";
        const auto folderDupHashFile = folderImportDir / L"photo_a_dup_in_folder.png";
        WriteTinyPngFile(fileA, 0xA1);
        WriteTinyPngFile(fileACopy, 0xA1); // exact same content/hash as fileA
        WriteTinyPngFile(folderNewFile, 0xB2);
        WriteTinyPngFile(folderDupHashFile, 0xA1); // exact same content/hash as fileA

        const int64_t directAlbumId = albumRepo.Create("DirectImportAlbum");
        auto newFileRes = scanManager.ScanFilePath(fileA.wstring(), directAlbumId);
        Require(newFileRes.found == 1 && newFileRes.imported == 1 && newFileRes.addedToAlbum == 1,
            "ScanFilePath into album should import new image and link it to target album");
        Require(imageRepo.GetCountByAlbum(directAlbumId) == 1,
            "directAlbumId should contain 1 linked image after ScanFilePath");

        const int64_t existingPathAlbumId = albumRepo.Create("ExistingPathAlbum");
        auto samePathRes = scanManager.ScanFilePath(fileA.wstring(), existingPathAlbumId);
        Require(samePathRes.found == 1 && samePathRes.imported == 0 && samePathRes.skipped == 1 &&
                samePathRes.addedToAlbum == 1,
            "ScanFilePath of already-imported path into album must still link image to target album");
        Require(imageRepo.GetCountByAlbum(existingPathAlbumId) == 1,
            "existingPathAlbumId should contain 1 linked image after re-importing existing path");

        const int64_t dupHashAlbumId = albumRepo.Create("DuplicateHashAlbum");
        auto dupHashRes = scanManager.ScanFilePath(fileACopy.wstring(), dupHashAlbumId);
        Require(dupHashRes.found == 1 && dupHashRes.imported == 0 && dupHashRes.skipped == 1 &&
                dupHashRes.addedToAlbum == 1,
            "ScanFilePath of duplicate-hash copy into album must link existing hash-matched image");
        Require(imageRepo.GetCountByAlbum(dupHashAlbumId) == 1,
            "dupHashAlbumId should contain the hash-matched image");

        const int64_t folderAlbumId = albumRepo.Create("FolderImportAlbum");
        auto folderRes = scanManager.ScanFolderDetailed(folderImportDir.wstring(), nullptr, folderAlbumId);
        Require(folderRes.found == 2 && folderRes.imported == 1 && folderRes.skipped == 1 &&
                folderRes.addedToAlbum == 2,
            "ScanFolderDetailed into album must link both newly imported and duplicate-hash images");
        Require(imageRepo.GetCountByAlbum(folderAlbumId) == 2,
            "folderAlbumId should contain both unique images");

        // Re-importing the exact same folder into a brand-new album (all files already exist by path/hash)
        // must still populate the new album instead of leaving it empty!
        const int64_t secondFolderAlbumId = albumRepo.Create("SecondFolderImportAlbum");
        auto secondFolderRes = scanManager.ScanFolderDetailed(folderImportDir.wstring(), nullptr, secondFolderAlbumId);
        Require(secondFolderRes.found == 2 && secondFolderRes.imported == 0 &&
                secondFolderRes.addedToAlbum == 2,
            "Re-importing an already-scanned folder into a new album must link all images to the new album");
        Require(imageRepo.GetCountByAlbum(secondFolderAlbumId) == 2,
            "secondFolderAlbumId should contain 2 linked images");

        // Post-import navigation retention & status text policy checks:
        // Importing while viewing an album must stay on that album (not reset to -1 / All Photos).
        Require(mimage::core::ResolvePostImportAlbumId(folderAlbumId, folderAlbumId, true) == folderAlbumId,
            "Post-import navigation must retain the active album instead of returning to main page");
        // If user switched to another existing album mid-import, retain the user's current album selection.
        Require(mimage::core::ResolvePostImportAlbumId(folderAlbumId, secondFolderAlbumId, true) == secondFolderAlbumId,
            "Post-import navigation should respect current selected album if user switched albums");
        // If the album was deleted or import started outside an album, fall back to -1 (All Photos).
        Require(mimage::core::ResolvePostImportAlbumId(folderAlbumId, folderAlbumId, false) == -1,
            "Deleted target album must fall back to All Photos (-1)");
        Require(mimage::core::ResolvePostImportAlbumId(-1, -1, false) == -1,
            "Global import outside album should resolve to All Photos (-1)");

        using mimage::core::AppSettings;
        using mimage::core::SettingsStore;
        using mimage::i18n::Language;
        using mimage::i18n::UseEnglish;
        static_assert(!UseEnglish(Language::System, true) && UseEnglish(Language::System, false));
        static_assert(!UseEnglish(Language::Chinese, false) && UseEnglish(Language::English, true));
        const auto settingsPath = tempRoot / L"settings.ini";
        SettingsStore::OverridePathForTesting(settingsPath);
        Require(AppSettings::GetLanguage() == Language::System, "First launch must follow Windows");
        AppSettings::SetLanguage(Language::English);
        SettingsStore::OverridePathForTesting(settingsPath);
        Require(AppSettings::GetLanguage() == Language::English && mimage::i18n::IsEnglish(),
            "English must take effect and persist across a settings reload");
        Require(mimage::core::FormatImportStatusMessage(samePathRes, existingPathAlbumId).find("album") != std::string::npos,
            "Import messages should switch to English");
        Require(mimage::ui::LoadFailureText("图像尺寸超出安全上限 (20000x20000)") ==
                "Image dimensions exceed the safety limit (20000x20000)",
            "Localized decode error should retain the actual dimensions");
        AppSettings::SetLanguage(Language::Chinese);
        SettingsStore::OverridePathForTesting(settingsPath);
        Require(AppSettings::GetLanguage() == Language::Chinese && !mimage::i18n::IsEnglish(),
            "Chinese must take effect and persist across a settings reload");
        Require(mimage::ui::LoadFailureText("WIC 打开文件") == "WIC 打开文件",
            "Chinese decode details should be retained");
        const auto existingStatus = mimage::core::FormatImportStatusMessage(samePathRes, existingPathAlbumId);
        Require(existingStatus.find("相册") != std::string::npos,
            "Album import status for already-in-library image must report album addition");

        AppSettings::SetLanguage(Language::System);
        SettingsStore::OverridePathForTesting(settingsPath);
        Require(AppSettings::GetLanguage() == Language::System &&
                mimage::i18n::IsEnglish() == (PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_CHINESE),
            "Follow system should restore Windows language selection");
        SettingsStore::Set(L"Language", L"invalid");
        Require(AppSettings::GetLanguage() == Language::System, "Invalid preference should fall back to Windows");

        // Media format registry admission checks for file drag-and-drop / picker.
        Require(mimage::image::formats::IsAcceptedExtension(L".JPG"), "uppercase JPEG should be accepted");
        Require(mimage::image::formats::IsAcceptedExtension(L".png"), "PNG should be accepted");
        Require(!mimage::image::formats::IsAcceptedExtension(L".txt"), "TXT should be rejected");
        Require(!mimage::image::formats::OpenDialogPattern().empty(), "OpenDialogPattern should be non-empty");

        database.Close();
        std::filesystem::remove_all(tempRoot, cleanupEc);
        std::cout << "PASS AlbumImportRegression\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "AlbumImportRegression FAILED: " << ex.what() << "\n";
        database.Close();
        std::filesystem::remove_all(tempRoot, cleanupEc);
        return 1;
    }
}
