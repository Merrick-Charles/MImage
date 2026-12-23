#pragma once
#include <cstdint>
#include "Models/ImageItem.h"
#include <string>
#include <string_view>

namespace mimage::data::dates {

// The library timeline follows file modification time; search and capture
// collections follow capture time (or import time when EXIF is absent). Keep
// these explicit policies distinct rather than silently changing an index or
// cursor when a metadata search is improved.
inline constexpr char LibrarySortExpression[] =
    "COALESCE(NULLIF(modified_at, ''), NULLIF(date_taken, ''), "
    "NULLIF(date_added, ''), filename)";

inline const std::string& LibrarySortKey(const mimage::models::ImageItem& image) {
    if (!image.modifiedAt.empty()) return image.modifiedAt;
    if (!image.dateTaken.empty()) return image.dateTaken;
    if (!image.dateAdded.empty()) return image.dateAdded;
    return image.filename;
}

// qualifier is a source-controlled SQL table/alias, never user input. Date
// metadata stays in its recorded calendar; no guessed timezone conversion.
inline std::string CaptureDateSql(std::string_view qualifier = {}) {
    const auto prefix = qualifier.empty() ? std::string{} : std::string(qualifier) + ".";
    return "COALESCE(NULLIF(" + prefix + "date_taken, ''), " + prefix + "date_added)";
}

inline std::string CaptureOrderSql(std::string_view qualifier = {}) {
    const auto prefix = qualifier.empty() ? std::string{} : std::string(qualifier) + ".";
    // Both separators occur in persisted EXIF/import metadata. Normalize only
    // presentation order; filtering still uses the original calendar dates.
    return "replace(" + CaptureDateSql(qualifier) + ", 'T', ' ') DESC, " + prefix + "id DESC";
}

} // namespace mimage::data::dates
