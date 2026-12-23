#pragma once
#include <sqlite3.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "PhotoDatePolicy.h"
#include "Image/MediaFormats.h"

namespace mimage::data::search {

struct Term { std::string field; std::string value; };
struct Suggestion { std::string label; std::string query; };
struct Predicate { std::string sql; std::vector<std::string> values; };
using LocationAliasResolver = std::vector<std::string>(*)(std::string_view term);

inline std::string Lower(std::string value) {
    for (auto& ch : value) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return value;
}

// Quotes group phrases; doubled quotes preserve a literal quote. Unmatched
// quotes are accepted while typing. No input is interpreted as SQL or FTS syntax.
inline std::vector<Term> Parse(std::string_view query) {
    std::vector<Term> terms;
    std::string word;
    bool quoted = false;
    auto flush = [&] {
        if (word.empty()) return;
        Term term{ {}, word };
        const auto colon = word.find(':');
        if (colon != std::string::npos) {
            const auto field = Lower(word.substr(0, colon));
            if (field == "name" || field == "location" || field == "date" ||
                field == "type" || field == "camera" || field == "tag") {
                term = { field, word.substr(colon + 1) };
            }
        }
        // A typed but empty filter must not disappear and broaden the query.
        if (!term.value.empty() || !term.field.empty()) terms.push_back(std::move(term));
        word.clear();
    };
    for (size_t i = 0; i < query.size(); ++i) {
        const char ch = query[i];
        if (ch == '"') {
            if (quoted && i + 1 < query.size() && query[i + 1] == '"') {
                word += '"'; ++i;
            } else quoted = !quoted;
        } else if (!quoted && std::isspace(static_cast<unsigned char>(ch))) {
            flush();
        } else word += ch;
    }
    flush();
    return terms;
}

inline std::string Quote(std::string_view text) {
    std::string result = "\"";
    for (char ch : text) { result += ch; if (ch == '"') result += '"'; }
    return result + '"';
}

// Serialize the existing parsed terms before adding a UI category. Appending
// raw text would put the category inside an unfinished quote while typing.
inline std::string WithTypeFilter(std::string_view query, std::string_view type) {
    if (type.empty()) return std::string(query);
    std::string result;
    for (const auto& term : Parse(query)) {
        if (!result.empty()) result += ' ';
        if (!term.field.empty()) result += term.field + ':';
        result += Quote(term.value);
    }
    if (!result.empty()) result += ' ';
    return result + "type:" + Quote(type);
}

struct QuerySplit {
    std::string structuredQuery;
    std::string freeText;
};

inline QuerySplit SplitQueryTerms(std::string_view query) {
    QuerySplit split;
    for (const auto& term : Parse(query)) {
        if (!term.field.empty()) {
            if (!split.structuredQuery.empty()) split.structuredQuery += ' ';
            split.structuredQuery += term.field + ':' + Quote(term.value);
        } else if (!term.value.empty()) {
            if (!split.freeText.empty()) split.freeText += ' ';
            split.freeText += term.value;
        }
    }
    return split;
}

inline std::vector<int64_t> FuseRrfRanks(
    const std::vector<std::vector<int64_t>>& rankedLists,
    int limit = 200,
    double k = 60.0,
    const std::vector<double>& weights = {}) {
    if (limit <= 0) return {};
    struct ScoreEntry {
        double score = 0.0;
        size_t bestList = SIZE_MAX;
        size_t bestRank = SIZE_MAX;
    };
    std::unordered_map<int64_t, ScoreEntry> scores;
    std::unordered_set<int64_t> seenInList;
    for (size_t listIdx = 0; listIdx < rankedLists.size(); ++listIdx) {
        seenInList.clear();
        const double weight = listIdx < weights.size() ? weights[listIdx] : 1.0;
        const auto& list = rankedLists[listIdx];
        for (size_t rank = 0; rank < list.size(); ++rank) {
            const int64_t id = list[rank];
            if (id <= 0) continue;
            if (!seenInList.insert(id).second) continue;
            auto& entry = scores[id];
            entry.score += weight / (k + static_cast<double>(rank + 1));
            if (listIdx < entry.bestList || (listIdx == entry.bestList && rank < entry.bestRank)) {
                entry.bestList = listIdx;
                entry.bestRank = rank;
            }
        }
    }
    std::vector<std::pair<int64_t, ScoreEntry>> sorted;
    sorted.reserve(scores.size());
    for (const auto& kv : scores) sorted.push_back(kv);
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        if (a.second.score != b.second.score) return a.second.score > b.second.score;
        if (a.second.bestList != b.second.bestList) return a.second.bestList < b.second.bestList;
        if (a.second.bestRank != b.second.bestRank) return a.second.bestRank < b.second.bestRank;
        return a.first < b.first;
    });
    std::vector<int64_t> ids;
    ids.reserve(std::min(static_cast<size_t>(limit), sorted.size()));
    for (size_t i = 0; i < sorted.size() && static_cast<int>(ids.size()) < limit; ++i) {
        ids.push_back(sorted[i].first);
    }
    return ids;
}

inline std::string EscapeLike(std::string_view text) {
    std::string result;
    for (char ch : text) {
        if (ch == '%' || ch == '_' || ch == '!') result += '!';
        result += ch;
    }
    return result;
}

inline size_t CountUtf8CodePoints(std::string_view text) {
    size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0) != 0x80) ++count;
    }
    return count;
}

inline std::vector<std::string> ExpandLocationTerms(std::string_view text) {
    auto isAsciiSpace = [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
    };
    while (!text.empty() && isAsciiSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && isAsciiSpace(text.back())) text.remove_suffix(1);
    if (text.empty()) return {};

    std::vector<std::string> result;
    result.emplace_back(text);

    static constexpr std::string_view kSuffixes[] = {
        "特别行政区", "自治州", "自治区", "地区", "省", "市", "区", "县"
    };
    for (const auto suffix : kSuffixes) {
        if (text.size() >= suffix.size() &&
            text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const auto stem = text.substr(0, text.size() - suffix.size());
            if (CountUtf8CodePoints(stem) >= 2 && stem != text) {
                result.emplace_back(stem);
            }
            break;
        }
    }
    return result;
}

inline std::vector<std::string> LocationLikePatterns(
    std::string_view rawValue,
    LocationAliasResolver aliasResolver = nullptr) {
    std::vector<std::string> patterns;
    std::unordered_set<std::string> seen;
    auto addPattern = [&](std::string_view candidate) {
        if (candidate.empty()) return;
        auto pat = "%" + EscapeLike(candidate) + "%";
        if (seen.insert(pat).second) patterns.push_back(std::move(pat));
    };
    for (const auto& loc : ExpandLocationTerms(rawValue)) {
        addPattern(loc);
    }
    if (aliasResolver) {
        for (const auto& alias : aliasResolver(rawValue)) {
            addPattern(alias);
        }
    }
    if (patterns.empty()) patterns.push_back("%" + EscapeLike(rawValue) + "%");
    return patterns;
}

inline Predicate BuildLocationFilterPredicate(
    std::string_view cityQuery,
    LocationAliasResolver aliasResolver = nullptr) {
    Predicate result{ "1", {} };
    for (const auto& term : Parse(cityQuery)) {
        if (term.value.empty()) { result.sql += " AND 0"; continue; }
        const auto patterns = LocationLikePatterns(term.value, aliasResolver);
        result.sql += " AND (";
        for (size_t i = 0; i < patterns.size(); ++i) {
            if (i > 0) result.sql += " OR ";
            result.sql += "images.location_name LIKE ? ESCAPE '!'";
            result.values.push_back(patterns[i]);
        }
        result.sql += ")";
    }
    return result;
}

inline std::vector<std::string> Extensions(std::string value) {
    return mimage::image::formats::SearchExtensions(std::move(value));
}

struct DateWindow { std::string begin; std::string end; };

// Calendar-only metadata filters: no ambiguous locale parsing or timezone
// conversion. The exclusive end includes every time on the final selected day.
inline std::optional<DateWindow> CalendarWindow(std::string_view value) {
    int parts[3]{};
    int count = 0;
    size_t start = 0;
    while (start < value.size() && count < 3) {
        const auto separator = value.find('-', start);
        const auto end = separator == std::string_view::npos ? value.size() : separator;
        const auto length = end - start;
        if (length == 0 || (count == 0 ? length != 4 : length > 2)) return {};
        for (size_t i = start; i < end; ++i) {
            if (value[i] < '0' || value[i] > '9') return {};
            parts[count] = parts[count] * 10 + value[i] - '0';
        }
        ++count;
        if (separator == std::string_view::npos) { start = value.size(); break; }
        start = separator + 1;
        if (start == value.size()) return {};
    }
    if (start != value.size() || count == 0 || parts[0] < 1) return {};
    using namespace std::chrono;
    const year yr{parts[0]};
    const month mon{static_cast<unsigned>(count > 1 ? parts[1] : 1)};
    const day dy{static_cast<unsigned>(count > 2 ? parts[2] : 1)};
    const year_month_day first{yr, mon, dy};
    if (!first.ok()) return {};
    const auto after = count == 1 ? sys_days{year_month_day{(yr + years{1}), January, day{1}}} :
        count == 2 ? sys_days{year_month_day{(yr / mon + months{1}) / day{1}}} : sys_days{first} + days{1};
    auto format = [](year_month_day date) {
        auto y = std::to_string(static_cast<int>(date.year()));
        y.insert(0, 4 - y.size(), '0');
        auto two = [](unsigned n) { return (n < 10 ? "0" : "") + std::to_string(n); };
        return y + "-" + two(static_cast<unsigned>(date.month())) + "-" + two(static_cast<unsigned>(date.day()));
    };
    // Lexical ISO ordering cannot compare a five-digit year with four-digit
    // stored dates. A noncalendar sentinel bounds the last supported day.
    const auto endDate = year_month_day{after};
    return DateWindow{format(first), static_cast<int>(endDate.year()) > 9999 ? "9999-12-32" : format(endDate)};
}

inline std::optional<DateWindow> ParseDateWindow(std::string_view value) {
    const auto separator = value.find("..");
    if (separator == std::string_view::npos) return CalendarWindow(value);
    const auto first = CalendarWindow(value.substr(0, separator));
    const auto last = CalendarWindow(value.substr(separator + 2));
    if (!first || !last || first->begin >= last->end) return {};
    return DateWindow{first->begin, last->end};
}

inline bool IsFtsSafeWord(std::string_view word) {
    if (word.empty()) return false;
    for (char c : word) {
        if (c == '"' || c == '*' || c == ':' || c == '^' || c == '{' || c == '}' ||
            c == '(' || c == ')' || c == '[' || c == ']' || c == '+' || c == '-' ||
            c == '\'' || c == '\\' || c == '/' || c == '%' || c == '_' || c == '!') {
            return false;
        }
    }
    return true;
}

inline Predicate BuildPredicate(
    std::string_view query,
    LocationAliasResolver aliasResolver = nullptr) {
    Predicate result{ "1", {} };
    for (const auto& term : Parse(query)) {
        if (term.value.empty()) { result.sql += " AND 0"; continue; }
        if (term.field == "date") {
            const auto window = ParseDateWindow(term.value);
            if (!window) { result.sql += " AND 0"; continue; }
            const auto date = dates::CaptureDateSql("images");
            result.sql += std::string(" AND (") + date + " >= ? AND " + date + " < ?)";
            result.values.push_back(window->begin);
            result.values.push_back(window->end);
            continue;
        }
        std::vector<std::string> alternatives;
        auto like = [&](const std::string& column, const std::string& pattern) {
            alternatives.push_back(column + " LIKE ? ESCAPE '!'");
            result.values.push_back(pattern);
        };
        const auto contains = "%" + EscapeLike(term.value) + "%";
        const auto extensions = Extensions(term.value);

        if (term.field == "type" || (term.field.empty() && !extensions.empty())) {
            std::vector<std::string> selected;
            size_t start = 0;
            do {
                const auto end = term.value.find(',', start);
                auto ext = Lower(term.value.substr(start, end == std::string::npos ? end : end - start));
                if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
                if (ext.empty()) { selected.clear(); break; }
                auto family = Extensions(ext);
                if (family.empty()) family.push_back(std::move(ext));
                for (auto& member : family)
                    if (std::find(selected.begin(), selected.end(), member) == selected.end())
                        selected.push_back(std::move(member));
                if (end == std::string::npos) break;
                start = end + 1;
            } while (true);
            if (selected.empty()) alternatives.push_back("0");
            for (const auto& ext : selected) like("images.filename", "%." + EscapeLike(ext));
        } else if (term.field == "name") {
            like("images.filename", contains);
        } else if (term.field == "location") {
            for (const auto& pat : LocationLikePatterns(term.value, aliasResolver)) {
                like("images.location_name", pat);
            }
        } else if (term.field == "camera") {
            like("images.camera_model", contains);
        } else if (term.field == "tag") {
            alternatives.push_back("EXISTS (SELECT 1 FROM image_tags it JOIN tags t ON t.id=it.tag_id "
                "WHERE it.image_id=images.id AND t.name LIKE ? ESCAPE '!')");
            result.values.push_back(contains);
        } else if (term.field.empty()) {
            // LIKE preserves substring and Chinese matching even without FTS5.
            like("images.filename", contains);
            for (const auto& pat : LocationLikePatterns(term.value, aliasResolver)) {
                like("images.location_name", pat);
            }
            like("images.camera_model", contains);
            like(dates::CaptureDateSql("images"), contains);
            // 补充标签匹配
            alternatives.push_back("EXISTS (SELECT 1 FROM image_tags it JOIN tags t ON t.id=it.tag_id "
                "WHERE it.image_id=images.id AND t.name LIKE ? ESCAPE '!')");
            result.values.push_back(contains);
        }

        result.sql += " AND (";
        for (size_t i = 0; i < alternatives.size(); ++i) {
            if (i) result.sql += " OR ";
            result.sql += alternatives[i];
        }
        result.sql += ")";
    }
    return result;
}

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

inline Statement Prepare(sqlite3* db, const std::string& sql) {
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
    Statement statement(raw, sqlite3_finalize);
    if (rc != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
    return statement;
}

inline void Bind(sqlite3* db, sqlite3_stmt* stmt, int index, const std::string& value) {
    if (sqlite3_bind_text(stmt, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
}

inline Statement PrepareResults(sqlite3* db, const std::string& select,
    std::string_view query, int limit,
    LocationAliasResolver aliasResolver = nullptr) {
    const auto predicate = BuildPredicate(query, aliasResolver);
    auto stmt = Prepare(db, select + " WHERE " + predicate.sql +
        " ORDER BY " + dates::CaptureOrderSql("images") + " LIMIT ?");
    int index = 1;
    for (const auto& value : predicate.values) Bind(db, stmt.get(), index++, value);
    if (sqlite3_bind_int(stmt.get(), index, std::clamp(limit, 0, 1000)) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
    return stmt;
}

// Suggestions are metadata values from the current read snapshot, bounded per
// category. They never write history or expose paths outside the photo library.
inline std::vector<Suggestion> Suggestions(
    sqlite3* db,
    std::string_view query,
    LocationAliasResolver aliasResolver = nullptr) {
    const auto terms = Parse(query);
    if (terms.size() != 1) return {};
    const auto& term = terms.front();
    if (term.value.empty()) return {};
    struct Category { const char* field; const char* label; std::string expression; };
    const Category categories[] = {
        { "location", "Location", "location_name" },
        { "date", "Date", "substr(" + dates::CaptureDateSql() + ", 1, 7)" },
        { "name", "Name", "filename" }
    };
    std::vector<Suggestion> results;
    for (const auto& category : categories) {
        if (!term.field.empty() && term.field != category.field) continue;
        const std::string expression = category.expression;
        const auto patterns = std::string_view(category.field) == "location"
            ? LocationLikePatterns(term.value, aliasResolver)
            : std::vector<std::string>{ "%" + EscapeLike(term.value) + "%" };
        std::string whereExpr = "(";
        for (size_t i = 0; i < patterns.size(); ++i) {
            if (i > 0) whereExpr += " OR ";
            whereExpr += expression + " LIKE ? ESCAPE '!'";
        }
        whereExpr += ")";
        auto stmt = Prepare(db, "SELECT DISTINCT " + expression + " AS value FROM images WHERE " +
            whereExpr + " AND " + expression + " <> '' ORDER BY value COLLATE NOCASE LIMIT 3");
        for (size_t i = 0; i < patterns.size(); ++i) {
            Bind(db, stmt.get(), static_cast<int>(i + 1), patterns[i]);
        }
        int rc;
        while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
            const auto value = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
            if (value) results.push_back({ std::string(category.label) + ": " + value,
                std::string(category.field) + ":" + Quote(value) });
        }
        if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    }
    // Type suggestions are offered only when that family exists in the library.
    if (term.field.empty() || term.field == "type") {
        const auto extensions = Extensions(term.value);
        if (!extensions.empty()) {
            const auto typeQuery = "type:" + Lower(term.value);
            auto stmt = PrepareResults(db, "SELECT images.id FROM images", typeQuery, 1);
            const int rc = sqlite3_step(stmt.get());
            if (rc == SQLITE_ROW) results.push_back({ "Type: " + Lower(term.value), typeQuery });
            else if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
        }
    }
    return results;
}

} // namespace mimage::data::search
