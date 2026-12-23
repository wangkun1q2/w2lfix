#pragma once

#include <string>
#include <unordered_set>

// Text encodings understood by the text-content fixer.
enum class TextEncoding {
    Auto,
    Off,
    GB18030,
    Big5,
    ShiftJIS,
    EUCKR,
    CP1252,
};

// Frequent characters for the major CJK scripts. Built from the code pages
// installed with Windows, so no giant character tables are needed in source.
struct CommonSets {
    std::unordered_set<wchar_t> gb;
    std::unordered_set<wchar_t> big5;
    std::unordered_set<wchar_t> jpKanji;
    std::unordered_set<wchar_t> jpKana;
    std::unordered_set<wchar_t> kr;
    std::unordered_set<wchar_t> all;
};

const CommonSets& commonSets();

struct TextConvertResult {
    bool converted = false;
    std::string utf8;
    std::wstring sourceLabel;
};

// Strict conversion helpers. They return false instead of replacing or
// silently dropping bytes.
bool decodeCodePageStrict(const std::string& bytes, unsigned codePage,
                          std::wstring& out);
bool encodeCodePageStrict(const std::wstring& text, unsigned codePage,
                          std::string& out);
bool decodeUtf8Strict(const std::string& bytes, std::wstring& out);
std::string wideToUtf8(const std::wstring& text);

// Convert text to UTF-8. By default a UTF-8 BOM is written as well, so Windows
// readers such as Notepad and Windows PowerShell 5.1 auto-detect UTF-8 without
// the user choosing an encoding. Set addUtf8Bom=false to omit the BOM (and to
// remove one if present). Binary files and files that cannot be converted
// losslessly leave `converted` false. With addUtf8Bom=true, valid UTF-8 text
// that already has a BOM is left untouched so repeated runs stay idempotent.
TextConvertResult convertTextBytes(const std::string& bytes, TextEncoding mode,
                                   bool addUtf8Bom = true);

// Conservative repair of names such as "æµ‹è¯•", "ÖÐÎÄ" and "娴嬭瘯".
// Legitimate names are left alone. `normalizeNfc` does Unicode NFC separately
// so that a failed normalization can never prevent the rest of the work.
std::wstring repairMojibakeName(const std::wstring& name);
std::wstring normalizeNfc(const std::wstring& text);
