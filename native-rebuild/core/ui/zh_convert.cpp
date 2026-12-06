#include "core/ui/zh_convert.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace lume::ui {
namespace {

#include "zh_convert_data.inc"

struct Row {
    std::string_view key;
    std::string_view value;
};

struct Table {
    std::vector<Row> rows;
    std::size_t maxKey = 1;
};

bool Continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }

Table ParseTable(const char* text) {
    Table table;
    const char* cursor = text;
    while (*cursor) {
        if (*cursor == '\n') {
            ++cursor;
            continue;
        }
        const char* line = cursor;
        const char* end = std::strchr(cursor, '\n');
        if (!end) break;
        const auto length = static_cast<std::size_t>(end - line);
        const auto* space = static_cast<const char*>(std::memchr(line, ' ', length));
        if (space && space != line) {
            Row row;
            row.key = std::string_view(line, static_cast<std::size_t>(space - line));
            row.value = std::string_view(space + 1, static_cast<std::size_t>(end - (space + 1)));
            if (row.key.size() > table.maxKey) table.maxKey = row.key.size();
            table.rows.push_back(row);
        }
        cursor = end + 1;
    }
    return table;
}

const Table& Stage1() {
    static const std::string text = ZhJoinStage1();
    static const Table table = ParseTable(text.c_str());
    return table;
}

const Table& Stage2() {
    static const Table table = ParseTable(kStage2Text);
    return table;
}

bool KeyLess(std::string_view left, std::string_view right) {
    const std::size_t count = std::min(left.size(), right.size());
    for (std::size_t index = 0; index < count; ++index) {
        const auto a = static_cast<unsigned char>(left[index]);
        const auto b = static_cast<unsigned char>(right[index]);
        if (a < b) return true;
        if (b < a) return false;
    }
    return left.size() < right.size();
}

const Row* Find(const Table& table, std::string_view key) {
    const auto it = std::lower_bound(table.rows.begin(), table.rows.end(), key,
        [](const Row& row, std::string_view expected) { return KeyLess(row.key, expected); });
    if (it == table.rows.end() || it->key != key) return nullptr;
    return &*it;
}

std::size_t SequenceLength(std::string_view text, std::size_t index) {
    if (index >= text.size()) return 1;
    const auto lead = static_cast<unsigned char>(text[index]);
    std::size_t length = 1;
    if ((lead & 0x80) == 0) length = 1;
    else if ((lead & 0xe0) == 0xc0) length = 2;
    else if ((lead & 0xf0) == 0xe0) length = 3;
    else if ((lead & 0xf8) == 0xf0) length = 4;
    if (index + length > text.size()) return 1;
    return length;
}

std::string Apply(std::string_view text, const Table& table) {
    std::string out;
    out.reserve(text.size() + text.size() / 8);
    std::size_t index = 0;
    while (index < text.size()) {
        std::size_t length = std::min(text.size() - index, table.maxKey);
        const Row* match = nullptr;
        std::size_t matchLength = 0;
        while (length > 0) {
            const bool boundary = index + length == text.size() ||
                !Continuation(static_cast<unsigned char>(text[index + length]));
            if (boundary) {
                if (const Row* row = Find(table, text.substr(index, length))) {
                    match = row;
                    matchLength = length;
                    break;
                }
            }
            --length;
            while (length > 0 && Continuation(static_cast<unsigned char>(text[index + length]))) --length;
        }
        if (match) {
            out.append(match->value);
            index += matchLength;
            continue;
        }
        const auto bytes = SequenceLength(text, index);
        out.append(text.substr(index, bytes));
        index += bytes;
    }
    return out;
}

void AppendUtf8(std::string& out, char32_t codePoint) {
    if (codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)) codePoint = 0xfffd;
    if (codePoint < 0x80) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else if (codePoint < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
    }
}

std::string WideToUtf8(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        char32_t codePoint = static_cast<char32_t>(text[index]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (codePoint >= 0xd800 && codePoint <= 0xdbff && index + 1 < text.size()) {
                const char32_t low = static_cast<char32_t>(text[index + 1]);
                if (low >= 0xdc00 && low <= 0xdfff) {
                    codePoint = 0x10000 + (((codePoint - 0xd800) << 10) | (low - 0xdc00));
                    ++index;
                } else {
                    codePoint = 0xfffd;
                }
            } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
                codePoint = 0xfffd;
            }
        }
        AppendUtf8(out, codePoint);
    }
    return out;
}

std::wstring Utf8ToWide(std::string_view text) {
    std::wstring out;
    for (std::size_t index = 0; index < text.size();) {
        const auto bytes = SequenceLength(text, index);
        char32_t codePoint = 0xfffd;
        const auto lead = static_cast<unsigned char>(text[index]);
        bool valid = bytes > 0 && index + bytes <= text.size();
        for (std::size_t offset = 1; valid && offset < bytes; ++offset) {
            valid = Continuation(static_cast<unsigned char>(text[index + offset]));
        }
        if (valid && bytes == 1) codePoint = lead;
        else if (valid && bytes == 2) {
            codePoint = ((lead & 0x1f) << 6) | (static_cast<unsigned char>(text[index + 1]) & 0x3f);
            valid = codePoint >= 0x80;
        } else if (valid && bytes == 3) {
            codePoint = ((lead & 0x0f) << 12) |
                ((static_cast<unsigned char>(text[index + 1]) & 0x3f) << 6) |
                (static_cast<unsigned char>(text[index + 2]) & 0x3f);
            valid = codePoint >= 0x800 && !(codePoint >= 0xd800 && codePoint <= 0xdfff);
        } else if (valid && bytes == 4) {
            codePoint = ((lead & 0x07) << 18) |
                ((static_cast<unsigned char>(text[index + 1]) & 0x3f) << 12) |
                ((static_cast<unsigned char>(text[index + 2]) & 0x3f) << 6) |
                (static_cast<unsigned char>(text[index + 3]) & 0x3f);
            valid = codePoint >= 0x10000 && codePoint <= 0x10ffff;
        } else {
            valid = false;
        }
        if (!valid) codePoint = 0xfffd;
        if constexpr (sizeof(wchar_t) == 2) {
            if (codePoint > 0xffff) {
                const char32_t value = codePoint - 0x10000;
                out.push_back(static_cast<wchar_t>(0xd800 + (value >> 10)));
                out.push_back(static_cast<wchar_t>(0xdc00 + (value & 0x3ff)));
            } else {
                out.push_back(static_cast<wchar_t>(codePoint));
            }
        } else {
            out.push_back(static_cast<wchar_t>(codePoint));
        }
        index += valid ? bytes : 1;
    }
    return out;
}

}  // namespace

std::wstring ToTraditional(std::wstring_view text) {
    if (text.empty()) return {};
    const std::string simplified = WideToUtf8(text);
    const std::string traditional = Apply(Apply(simplified, Stage1()), Stage2());
    return Utf8ToWide(traditional);
}

}  // namespace lume::ui
