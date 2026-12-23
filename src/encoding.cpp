#define NOMINMAX
#include <windows.h>

#include "encoding.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "korean_frequency_data.inc"

namespace {

bool isPlausibleCodePoint(uint32_t cp) {
    if (cp == 0x09 || cp == 0x0A || cp == 0x0D || cp == 0x0C) return true;
    if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) return false;
    if (cp > 0x10FFFF) return false;
    if (cp >= 0xD800 && cp <= 0xDFFF) return false;
    if (cp >= 0xE000 && cp <= 0xF8FF) return false;
    if (cp >= 0xF0000) return false;                       // private use planes
    if (cp >= 0xFDD0 && cp <= 0xFDEF) return false;
    if ((cp & 0xFFFF) == 0xFFFE || (cp & 0xFFFF) == 0xFFFF) return false;
    if (cp == 0xFFFD) return false;
    return true;
}

bool isPlausibleTextWide(const std::wstring& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t c = static_cast<uint16_t>(text[i]);
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 >= text.size()) return false;
            uint32_t low = static_cast<uint16_t>(text[i + 1]);
            if (low < 0xDC00 || low > 0xDFFF) return false;
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            ++i;
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            return false;
        }
        if (!isPlausibleCodePoint(c)) return false;
    }
    return true;
}

bool isHan(uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0x20000 && cp <= 0x3134F);
}
bool isKana(uint32_t cp) {
    return (cp >= 0x3041 && cp <= 0x3096) ||
           (cp >= 0x30A1 && cp <= 0x30FA) ||
           (cp >= 0x31F0 && cp <= 0x31FF) ||
           (cp >= 0xFF66 && cp <= 0xFF9D);
}
bool isHalfwidthKana(uint32_t cp) { return cp >= 0xFF61 && cp <= 0xFF9F; }
bool isHangul(uint32_t cp) {
    return (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0x1100 && cp <= 0x11FF) ||
           (cp >= 0x3130 && cp <= 0x318F);
}
bool isScoredPunct(uint32_t cp) {
    return (cp >= 0x2000 && cp <= 0x206F) ||
           (cp >= 0x3000 && cp <= 0x303F) ||
           (cp >= 0xFF00 && cp <= 0xFF65);               // fullwidth forms before halfwidth kana
}

// Calls a code-page API with the strict flag. CP1252 leaves five byte values
// undefined; reject them before Windows can turn them into control characters.
bool decodeStrictImpl(const std::string& bytes, unsigned cp, std::wstring& out) {
    out.clear();
    if (bytes.empty()) return true;
    if (bytes.size() > static_cast<size_t>(INT_MAX)) return false;
    if (cp == 1252) {
        for (unsigned char c : bytes) {
            if (c == 0x81 || c == 0x8D || c == 0x8F || c == 0x90 || c == 0x9D)
                return false;
        }
    }
    const int flags = MB_ERR_INVALID_CHARS;
    int n = MultiByteToWideChar(cp, flags, bytes.data(),
                                static_cast<int>(bytes.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<size_t>(n));
    int m = MultiByteToWideChar(cp, flags, bytes.data(),
                                static_cast<int>(bytes.size()), &out[0], n);
    if (m != n) {
        out.clear();
        return false;
    }
    return true;
}

bool encodeStrictImpl(const std::wstring& text, unsigned cp, std::string& out) {
    out.clear();
    if (text.empty()) return true;
    if (text.size() > static_cast<size_t>(INT_MAX)) return false;
    DWORD flags = 0;
    if (cp == CP_UTF8) flags = WC_ERR_INVALID_CHARS;
    if (cp == 1252) flags = WC_NO_BEST_FIT_CHARS;
    for (int attempt = 0; attempt < 2; ++attempt) {
        BOOL usedDefault = FALSE;
        int n = WideCharToMultiByte(cp, flags, text.data(),
                                    static_cast<int>(text.size()), nullptr, 0,
                                    nullptr, &usedDefault);
        if (n <= 0) {
            DWORD e = GetLastError();
            if (cp == 1252 && attempt == 0 && e == ERROR_INVALID_FLAGS) {
                flags = 0;
                continue;
            }
            return false;
        }
        if (usedDefault) return false;
        out.resize(static_cast<size_t>(n));
        BOOL usedDefault2 = FALSE;
        int m = WideCharToMultiByte(cp, flags, text.data(),
                                    static_cast<int>(text.size()), &out[0], n,
                                    nullptr, &usedDefault2);
        if (m != n || usedDefault2) {
            out.clear();
            return false;
        }
        return true;
    }
    out.clear();
    return false;
}

void appendUtf16(std::wstring& out, uint32_t cp) {
    if (cp <= 0xFFFF) {
        out.push_back(static_cast<wchar_t>(cp));
    } else {
        cp -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
    }
}

bool decodeUtf16WithBom(const std::string& bytes, bool little, std::wstring& out) {
    out.clear();
    if (bytes.size() < 2 || ((bytes.size() - 2) % 2) != 0) return false;
    for (size_t i = 2; i < bytes.size(); i += 2) {
        uint32_t u = static_cast<unsigned char>(bytes[i]);
        uint32_t v = static_cast<unsigned char>(bytes[i + 1]);
        uint32_t unit = little ? (u | (v << 8)) : ((u << 8) | v);
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            if (i + 3 >= bytes.size()) return false;
            uint32_t a = static_cast<unsigned char>(bytes[i + 2]);
            uint32_t b = static_cast<unsigned char>(bytes[i + 3]);
            uint32_t low = little ? (a | (b << 8)) : ((a << 8) | b);
            if (low < 0xDC00 || low > 0xDFFF) return false;
            out.push_back(static_cast<wchar_t>(unit));
            out.push_back(static_cast<wchar_t>(low));
            i += 2;
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
            return false;
        } else {
            out.push_back(static_cast<wchar_t>(unit));
        }
    }
    return isPlausibleTextWide(out);
}

bool decodeUtf32WithBom(const std::string& bytes, bool little, std::wstring& out) {
    out.clear();
    if (bytes.size() < 4 || ((bytes.size() - 4) % 4) != 0) return false;
    for (size_t i = 4; i < bytes.size(); i += 4) {
        uint32_t b0 = static_cast<unsigned char>(bytes[i]);
        uint32_t b1 = static_cast<unsigned char>(bytes[i + 1]);
        uint32_t b2 = static_cast<unsigned char>(bytes[i + 2]);
        uint32_t b3 = static_cast<unsigned char>(bytes[i + 3]);
        uint32_t cp = little ? (b0 | (b1 << 8) | (b2 << 16) | (b3 << 24))
                             : ((b0 << 24) | (b1 << 16) | (b2 << 8) | b3);
        if (!isPlausibleCodePoint(cp)) return false;
        appendUtf16(out, cp);
    }
    return isPlausibleTextWide(out);
}

bool bytesLookLikeText(const std::string& bytes) {
    for (unsigned char c : bytes) {
        if (c == 0) return false;
        if (c < 0x20 && c != 0x09 && c != 0x0A && c != 0x0D && c != 0x0C)
            return false;
        if (c == 0x7F) return false;
    }
    return true;
}

bool containsCjk(const std::wstring& text) {
    for (wchar_t ch : text) {
        uint32_t cp = static_cast<uint16_t>(ch);
        if (isHan(cp) || isKana(cp) || isHangul(cp)) return true;
    }
    return false;
}

bool isFrequentKoreanSyllable(wchar_t ch) {
    static const std::unordered_set<uint32_t> frequent = [] {
        std::unordered_set<uint32_t> s;
        for (const wchar_t* p = kFrequentKoreanSyllables; *p; ++p)
            s.insert(static_cast<uint16_t>(*p));
        return s;
    }();
    return frequent.count(static_cast<uint16_t>(ch)) != 0;
}

bool isFrequentKoreanBigram(wchar_t a, wchar_t b) {
    static const std::unordered_set<uint32_t> frequent = [] {
        std::unordered_set<uint32_t> s;
        std::wstring all(kFrequentKoreanBigrams);
        for (size_t i = 0; i + 1 < all.size(); i += 2) {
            uint32_t key = (static_cast<uint32_t>(static_cast<uint16_t>(all[i])) << 16) |
                           static_cast<uint16_t>(all[i + 1]);
            s.insert(key);
        }
        return s;
    }();
    uint32_t key = (static_cast<uint32_t>(static_cast<uint16_t>(a)) << 16) |
                   static_cast<uint16_t>(b);
    return frequent.count(key) != 0;
}

// EUC-KR's Hangul syllable range overlaps GB2312's Chinese range, so many
// GBK Chinese phrases also decode to a structurally valid EUC-KR sequence and
// score exactly as well. Distinguish the two using Korean language statistics:
// natural Korean is dominated by frequent syllables and frequent syllable
// pairs, whereas accidental GBK->EUC-KR output produces random syllable
// sequences such as "앉커쩌코휭" for "旧目录内容".
bool looksLikeStrongKorean(const std::wstring& wide, const std::wstring& label,
                           int candidateScore, int bestScore) {
    if (label != L"EUC-KR" || candidateScore + 2 < bestScore) return false;
    size_t hangul = 0, nonAscii = 0, frequentSyllables = 0;
    size_t bigrams = 0, frequentBigrams = 0;
    std::unordered_set<wchar_t> uniqueCommon;
    bool previousWasHangul = false;
    wchar_t previous = 0;
    for (wchar_t ch : wide) {
        uint32_t cp = static_cast<uint16_t>(ch);
        if (cp < 0x80) {
            previousWasHangul = false;
            continue;
        }
        ++nonAscii;
        if (isHangul(cp)) {
            ++hangul;
            if (commonSets().kr.count(ch)) uniqueCommon.insert(ch);
            if (isFrequentKoreanSyllable(ch)) ++frequentSyllables;
            if (previousWasHangul) {
                ++bigrams;
                if (isFrequentKoreanBigram(previous, ch)) ++frequentBigrams;
            }
            previousWasHangul = true;
            previous = ch;
        } else {
            previousWasHangul = false;
        }
    }
    // Requiring both lexical-statistics signals avoids the previous false
    // positive on natural Chinese text such as "旧目录内容。". Very short or
    // uncommon Korean text remains ambiguous; --encoding resolves it.
    return uniqueCommon.size() >= 5 && hangul > 0 && hangul * 2 >= nonAscii &&
           frequentSyllables * 2 >= hangul && bigrams > 0 &&
           frequentBigrams * 10 >= bigrams * 3;
}

// kind: 0 GB, 1 Big5, 2 Shift_JIS, 3 EUC-KR
int scoreDecoded(const std::wstring& text, int kind, const CommonSets& sets) {
    int score = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t cp = static_cast<uint16_t>(text[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()) {
            uint32_t low = static_cast<uint16_t>(text[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (cp < 0x80) continue;
        const wchar_t ch = static_cast<wchar_t>(cp);
        if (kind == 0) {
            if (sets.gb.count(ch)) score += 4;
            else if (isHan(cp)) score += 1;
            else if (isKana(cp) || isHangul(cp) || isHalfwidthKana(cp)) score -= 3;
            else if (isScoredPunct(cp)) score += 1;
        } else if (kind == 1) {
            if (sets.big5.count(ch)) score += 4;
            else if (isHan(cp)) score += 1;
            else if (isKana(cp) || isHangul(cp) || isHalfwidthKana(cp)) score -= 3;
            else if (isScoredPunct(cp)) score += 1;
        } else if (kind == 2) {
            if (cp >= 0x3041 && cp <= 0x3096) score += 5;
            else if (cp >= 0x30A1 && cp <= 0x30FA) score += 4;
            else if (isHalfwidthKana(cp)) score -= 2;
            else if (sets.jpKanji.count(ch)) score += 3;
            else if (isHan(cp)) score += 1;
            else if (isHangul(cp)) score -= 3;
            else if (isScoredPunct(cp)) score += 1;
        } else {
            if (sets.kr.count(ch)) score += 4;
            else if (isHangul(cp)) score += 2;
            else if (isKana(cp)) score -= 2;
            else if (isScoredPunct(cp)) score += 1;
        }
    }
    return score;
}

struct DecodedCandidate {
    bool ok = false;
    std::wstring wide;
    std::wstring label;
    unsigned usedCp = 0;
    int score = 0;
};

DecodedCandidate tryDecodeLegacy(const std::string& bytes, const std::vector<unsigned>& cps,
                                 const std::wstring& label, int kind) {
    DecodedCandidate r;
    for (unsigned cp : cps) {
        std::wstring w;
        if (!decodeStrictImpl(bytes, cp, w)) continue;
        if (!isPlausibleTextWide(w)) continue;
        std::string back;
        if (!encodeStrictImpl(w, cp, back) || back != bytes) continue;
        r.ok = true;
        r.wide = std::move(w);
        r.label = label;
        r.usedCp = cp;
        r.score = scoreDecoded(r.wide, kind, commonSets());
        return r;
    }
    return r;
}

int nameScore(const std::wstring& name) {
    const CommonSets& sets = commonSets();
    int s = 0;
    for (wchar_t ch : name) {
        if (sets.all.count(ch)) ++s;
    }
    return s;
}

bool isReservedDosName(const std::wstring& name) {
    size_t dot = name.find(L'.');
    std::wstring stem = (dot == std::wstring::npos) ? name : name.substr(0, dot);
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    if (stem.empty()) return false;
    for (wchar_t& c : stem) {
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
    }
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL") return true;
    if (stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0)) {
        if (stem[3] >= L'1' && stem[3] <= L'9') return true;
    }
    return false;
}

bool validNameCandidate(const std::wstring& name) {
    if (name.empty() || name.size() > 240) return false;
    if (name == L"." || name == L"..") return false;
    if (name.back() == L'.' || name.back() == L' ') return false;
    if (isReservedDosName(name)) return false;
    for (wchar_t ch : name) {
        uint32_t c = static_cast<uint16_t>(ch);
        if (c < 0x20 || c == 0x7F) return false;
        if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' ||
            c == L'\\' || c == L'|' || c == L'?' || c == L'*')
            return false;
    }
    if (!isPlausibleTextWide(name)) return false;
    std::string utf8;
    if (!encodeStrictImpl(name, CP_UTF8, utf8)) return false;
    return true;
}

bool hasNonAscii(const std::wstring& text) {
    for (wchar_t ch : text) {
        if (static_cast<uint16_t>(ch) >= 0x80) return true;
    }
    return false;
}

bool looksLikeLatinMojibake(const std::wstring& name) {
    // Typical lead characters produced when UTF-8 bytes are shown as CP1252.
    const wchar_t markers[] = {0x00C3, 0x00C2, 0x00E2, 0x00F0, 0x00E6, 0x00E5};
    for (wchar_t m : markers) {
        if (name.find(m) != std::wstring::npos) return true;
    }
    return false;
}

struct NameCandidate {
    std::wstring text;
    int priority = 0;
    int score = 0;
};

} // namespace

const CommonSets& commonSets() {
    // Worker threads may call this concurrently. C++11 guarantees that a
    // function-local static initialized from a lambda is initialized once,
    // thread-safely; the previous manual bool guard had a data race.
    static const CommonSets value = [] {
        CommonSets sets;

    // GB2312 level 1: common simplified Chinese characters.
    for (unsigned lead = 0xB0; lead <= 0xD7; ++lead) {
        for (unsigned trail = 0xA1; trail <= 0xFE; ++trail) {
            std::string b;
            b.push_back(static_cast<char>(lead));
            b.push_back(static_cast<char>(trail));
            std::wstring w;
            if (decodeStrictImpl(b, 936, w) && w.size() == 1 && isHan(static_cast<uint16_t>(w[0]))) {
                sets.gb.insert(w[0]);
                sets.all.insert(w[0]);
            }
        }
    }

    // Big5 level 1: common traditional Chinese characters.
    for (unsigned lead = 0xA4; lead <= 0xC6; ++lead) {
        for (unsigned trail = 0x40; trail <= 0xFE; ++trail) {
            if (trail > 0x7E && trail < 0xA1) continue;
            std::string b;
            b.push_back(static_cast<char>(lead));
            b.push_back(static_cast<char>(trail));
            std::wstring w;
            if (decodeStrictImpl(b, 950, w) && w.size() == 1 && isHan(static_cast<uint16_t>(w[0]))) {
                sets.big5.insert(w[0]);
                sets.all.insert(w[0]);
            }
        }
    }

    // JIS X 0208 level 1 kanji (Shift_JIS 0x889F..0x9872 region),
    // plus the fullwidth kana ranges that are common in ordinary Japanese.
    for (unsigned lead = 0x88; lead <= 0x98; ++lead) {
        for (unsigned trail = 0x40; trail <= 0xFC; ++trail) {
            if (trail > 0x7E && trail < 0x80) continue;
            std::string b;
            b.push_back(static_cast<char>(lead));
            b.push_back(static_cast<char>(trail));
            std::wstring w;
            if (decodeStrictImpl(b, 932, w) && w.size() == 1 && isHan(static_cast<uint16_t>(w[0]))) {
                sets.jpKanji.insert(w[0]);
                sets.all.insert(w[0]);
            }
        }
    }
    for (uint32_t cp = 0x3041; cp <= 0x3096; ++cp) {
        sets.jpKana.insert(static_cast<wchar_t>(cp));
        sets.all.insert(static_cast<wchar_t>(cp));
    }
    for (uint32_t cp = 0x30A1; cp <= 0x30FA; ++cp) {
        sets.jpKana.insert(static_cast<wchar_t>(cp));
        sets.all.insert(static_cast<wchar_t>(cp));
    }

    // KS X 1001 common Hangul syllables.
    for (unsigned lead = 0xB0; lead <= 0xC8; ++lead) {
        for (unsigned trail = 0xA1; trail <= 0xFE; ++trail) {
            std::string b;
            b.push_back(static_cast<char>(lead));
            b.push_back(static_cast<char>(trail));
            std::wstring w;
            if (decodeStrictImpl(b, 949, w) && w.size() == 1 && isHangul(static_cast<uint16_t>(w[0]))) {
                sets.kr.insert(w[0]);
                sets.all.insert(w[0]);
            }
        }
    }
        return sets;
    }();
    return value;
}

bool decodeCodePageStrict(const std::string& bytes, unsigned codePage, std::wstring& out) {
    return decodeStrictImpl(bytes, codePage, out);
}
bool encodeCodePageStrict(const std::wstring& text, unsigned codePage, std::string& out) {
    return encodeStrictImpl(text, codePage, out);
}
bool decodeUtf8Strict(const std::string& bytes, std::wstring& out) {
    return decodeStrictImpl(bytes, CP_UTF8, out);
}
std::string wideToUtf8(const std::wstring& text) {
    std::string out;
    encodeStrictImpl(text, CP_UTF8, out);
    return out;
}

TextConvertResult convertTextBytes(const std::string& bytes, TextEncoding mode,
                                   bool addUtf8Bom) {
    TextConvertResult result;
    if (mode == TextEncoding::Off || bytes.empty()) return result;

    const std::string bom("\xEF\xBB\xBF", 3);
    auto setResult = [&](const std::string& utf8, const wchar_t* label) {
        result.converted = true;
        result.utf8 = addUtf8Bom ? bom + utf8 : utf8;
        result.sourceLabel = label;
    };

    // UTF-8 with BOM: validate it. With BOM output enabled this is already the
    // desired form and must stay untouched (idempotence and preserved mtime).
    // Only --no-bom removes the BOM.
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        std::string rest = bytes.substr(3);
        std::wstring w;
        if (decodeStrictImpl(rest, CP_UTF8, w) && isPlausibleTextWide(w)) {
            if (!addUtf8Bom) setResult(rest, L"UTF-8 BOM");
        }
        return result;
    }

    // UTF-32 first: its little-endian BOM starts with the UTF-16 LE BOM.
    if (bytes.size() >= 4 &&
        static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE &&
        static_cast<unsigned char>(bytes[2]) == 0x00 &&
        static_cast<unsigned char>(bytes[3]) == 0x00) {
        std::wstring w;
        if (decodeUtf32WithBom(bytes, true, w)) {
            std::string u;
            if (encodeStrictImpl(w, CP_UTF8, u)) setResult(u, L"UTF-32 LE");
        }
        return result;
    }
    if (bytes.size() >= 4 &&
        static_cast<unsigned char>(bytes[0]) == 0x00 &&
        static_cast<unsigned char>(bytes[1]) == 0x00 &&
        static_cast<unsigned char>(bytes[2]) == 0xFE &&
        static_cast<unsigned char>(bytes[3]) == 0xFF) {
        std::wstring w;
        if (decodeUtf32WithBom(bytes, false, w)) {
            std::string u;
            if (encodeStrictImpl(w, CP_UTF8, u)) setResult(u, L"UTF-32 BE");
        }
        return result;
    }
    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        std::wstring w;
        if (decodeUtf16WithBom(bytes, true, w)) {
            std::string u;
            if (encodeStrictImpl(w, CP_UTF8, u)) setResult(u, L"UTF-16 LE");
        }
        return result;
    }
    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFE &&
        static_cast<unsigned char>(bytes[1]) == 0xFF) {
        std::wstring w;
        if (decodeUtf16WithBom(bytes, false, w)) {
            std::string u;
            if (encodeStrictImpl(w, CP_UTF8, u)) setResult(u, L"UTF-16 BE");
        }
        return result;
    }

    // Valid UTF-8 without a BOM. By default add a BOM only to plausible text
    // (never to binary), so Windows readers select UTF-8 automatically. With
    // BOM output disabled it is already in the desired form. Check this before
    // any legacy decoder; a forced --content mode must not corrupt real UTF-8.
    {
        std::wstring w;
        if (decodeStrictImpl(bytes, CP_UTF8, w)) {
            if (addUtf8Bom && bytesLookLikeText(bytes) && isPlausibleTextWide(w)) {
                setResult(bytes, L"UTF-8（无 BOM）");
            }
            return result;
        }
    }

    // No BOM. NUL/control-heavy data is binary and must stay byte-identical.
    if (!bytesLookLikeText(bytes)) return result;

    if (mode == TextEncoding::CP1252) {
        std::wstring w;
        if (decodeStrictImpl(bytes, 1252, w) && isPlausibleTextWide(w)) {
            std::string back;
            if (encodeStrictImpl(w, 1252, back) && back == bytes) {
                std::string u;
                if (encodeStrictImpl(w, CP_UTF8, u)) setResult(u, L"Windows-1252");
            }
        }
        return result;
    }

    std::vector<DecodedCandidate> candidates;
    if (mode == TextEncoding::Auto || mode == TextEncoding::GB18030) {
        DecodedCandidate c = tryDecodeLegacy(bytes, {54936, 936},
                                             L"GB18030/GBK", 0);
        if (c.ok && c.usedCp == 936) c.label = L"GBK";
        if (c.ok) candidates.push_back(std::move(c));
    }
    if (mode == TextEncoding::Auto || mode == TextEncoding::Big5) {
        DecodedCandidate c = tryDecodeLegacy(bytes, {950}, L"Big5", 1);
        if (c.ok) candidates.push_back(std::move(c));
    }
    if (mode == TextEncoding::Auto || mode == TextEncoding::ShiftJIS) {
        DecodedCandidate c = tryDecodeLegacy(bytes, {932}, L"Shift_JIS", 2);
        if (c.ok) candidates.push_back(std::move(c));
    }
    if (mode == TextEncoding::Auto || mode == TextEncoding::EUCKR) {
        DecodedCandidate c = tryDecodeLegacy(bytes, {949}, L"EUC-KR", 3);
        if (c.ok) candidates.push_back(std::move(c));
    }
    if (candidates.empty()) return result;

    const DecodedCandidate* best = &candidates[0];
    const DecodedCandidate* korean = nullptr;
    for (const auto& c : candidates) {
        if (c.score > best->score) best = &c;
        if (c.label == L"EUC-KR") korean = &c;
    }
    if (mode == TextEncoding::Auto) {
        // EUC-KR and GBK overlap heavily. Prefer a nearly-tied EUC-KR result
        // when it is overwhelmingly composed of common Hangul.
        if (korean && best != korean &&
            looksLikeStrongKorean(korean->wide, korean->label, korean->score, best->score)) {
            best = korean;
        }
        // Do not guess a CJK code page for mere punctuation/Latin bytes.
        if (best->score < 1 || !containsCjk(best->wide)) return result;
    }
    std::string u;
    if (!encodeStrictImpl(best->wide, CP_UTF8, u)) return result;
    setResult(u, best->label.c_str());
    return result;
}

std::wstring repairMojibakeName(const std::wstring& name) {
    if (name.empty() || !hasNonAscii(name)) return name;
    const int origScore = nameScore(name);
    NameCandidate best;

    auto consider = [&](const std::wstring& text, int priority) {
        if (text == name || !validNameCandidate(text) || !hasNonAscii(text)) return;
        int s = nameScore(text);
        if (priority > best.priority || (priority == best.priority && s > best.score)) {
            best = {text, priority, s};
        }
    };

    // (1) UTF-8 bytes that were displayed through CP1252/Latin-1, such as
    //     "æµ‹è¯•" for "测试", and (2) GBK bytes displayed through CP1252,
    //     such as "ÖÐÎÄ" for "中文".
    std::string cp1252Bytes;
    if (encodeStrictImpl(name, 1252, cp1252Bytes) && !cp1252Bytes.empty()) {
        std::wstring viaUtf8;
        bool acceptedA = false;
        if (decodeStrictImpl(cp1252Bytes, CP_UTF8, viaUtf8) &&
            isPlausibleTextWide(viaUtf8) && validNameCandidate(viaUtf8) &&
            hasNonAscii(viaUtf8)) {
            if (nameScore(viaUtf8) > origScore || looksLikeLatinMojibake(name)) {
                consider(viaUtf8, 4);  // strongest signal: exact UTF-8 byte roundtrip
                acceptedA = true;
            }
        }
        if (!acceptedA) {
            std::wstring viaGb;
            bool ok = decodeStrictImpl(cp1252Bytes, 54936, viaGb);
            if (!ok || !isPlausibleTextWide(viaGb)) ok = decodeStrictImpl(cp1252Bytes, 936, viaGb);
            if (ok && isPlausibleTextWide(viaGb) && validNameCandidate(viaGb) &&
                containsCjk(viaGb) && nameScore(viaGb) > origScore) {
                consider(viaGb, 3);
            }
        }
    }

    // (3) UTF-8 bytes displayed as a CJK legacy code page, such as
    //     "娴嬭瘯" (UTF-8 bytes of 测试 read as GBK).
    const unsigned cps[] = {936, 950, 932, 949};
    for (unsigned cp : cps) {
        std::string bytes;
        if (!encodeStrictImpl(name, cp, bytes) || bytes.empty()) continue;
        std::wstring viaUtf8;
        if (!decodeStrictImpl(bytes, CP_UTF8, viaUtf8)) continue;
        if (!isPlausibleTextWide(viaUtf8) || !validNameCandidate(viaUtf8)) continue;
        if (nameScore(viaUtf8) > origScore) consider(viaUtf8, 2);
    }

    return best.priority > 0 ? best.text : name;
}

std::wstring normalizeNfc(const std::wstring& text) {
    if (text.empty()) return text;
    size_t cap = text.size() * 2 + 16;
    std::vector<wchar_t> buf(cap);
    int n = NormalizeString(NormalizationC, text.c_str(), static_cast<int>(text.size()),
                            buf.data(), static_cast<int>(buf.size()));
    if (n > 0) return std::wstring(buf.data(), static_cast<size_t>(n));
    if (n < 0) {
        // Some Windows versions report the required size as a negative value
        // when the buffer is too small. Retry with exactly that much room.
        size_t need = static_cast<size_t>(-n) + 1;
        if (need > text.size() * 8 + 64) return text;
        buf.assign(need, L'\0');
        n = NormalizeString(NormalizationC, text.c_str(), static_cast<int>(text.size()),
                            buf.data(), static_cast<int>(buf.size()));
        if (n > 0) return std::wstring(buf.data(), static_cast<size_t>(n));
    }
    return text;
}
