#define NOMINMAX
#include <windows.h>

#include "fixer.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

const uint64_t kMaxTextBytes = 64ull * 1024ull * 1024ull;
const size_t kMaxBufferedFiles = 4096;

struct PreparedTextResult {
    enum class Kind { Unchanged, Converted, TooLarge, Error };
    Kind kind = Kind::Unchanged;
    uint32_t errorCode = 0;
    std::string utf8;
    std::wstring sourceLabel;
};

unsigned resolveWorkerCount(const Options& opt) {
    if (opt.threadMode == ThreadMode::Single) return 1;
    if (opt.threadMode == ThreadMode::Fixed) {
        return static_cast<unsigned>(std::max(1, std::min(opt.workerThreads, 64)));
    }
    unsigned hardware = std::thread::hardware_concurrency();
    if (hardware == 0) hardware = 4;
    return std::min<unsigned>(hardware, 32);
}

const wchar_t* threadModeName(ThreadMode mode) {
    switch (mode) {
        case ThreadMode::Single: return L"single";
        case ThreadMode::Fixed: return L"fixed";
        case ThreadMode::Auto: return L"auto";
    }
    return L"auto";
}

std::wstring lowerAscii(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

bool startsWith(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}
bool contains(const std::wstring& s, const std::wstring& needle) {
    return s.find(needle) != std::wstring::npos;
}

std::wstring trimWide(std::wstring s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) s.pop_back();
    return s;
}

std::wstring formatWinError(DWORD code) {
    wchar_t* buffer = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text;
    if (n && buffer) {
        text.assign(buffer, n);
        LocalFree(buffer);
        text = trimWide(text);
    }
    if (text.empty()) text = L"Windows 错误";
    return text + L" (" + std::to_wstring(code) + L")";
}

std::wstring trimTrailingSeparators(std::wstring p) {
    while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) {
        if (p.size() == 3 && p[1] == L':') break;
        p.pop_back();
    }
    return p;
}

std::wstring normalizeSeparators(std::wstring p) {
    for (wchar_t& c : p) {
        if (c == L'/') c = L'\\';
    }
    return p;
}

std::wstring toAbsolute(const std::wstring& p) {
    if (p.empty()) return p;
    DWORD need = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (need == 0) return trimTrailingSeparators(normalizeSeparators(p));
    std::wstring out(need, L'\0');
    DWORD got = GetFullPathNameW(p.c_str(), need, &out[0], nullptr);
    if (got == 0 || got >= need) return trimTrailingSeparators(normalizeSeparators(p));
    out.resize(got);
    return trimTrailingSeparators(normalizeSeparators(out));
}

std::wstring joinPath(const std::wstring& base, const std::wstring& name) {
    if (base.empty()) return name;
    if (name.empty()) return base;
    if (base.back() == L'\\' || base.back() == L'/') return base + name;
    return base + L"\\" + name;
}

std::wstring displayJoin(const std::wstring& base, const std::wstring& name) {
    if (base.empty()) return name;
    if (base.back() == L'!' || base.back() == L'\\' || base.back() == L'/') return base + name;
    return base + L"\\" + name;
}

std::wstring baseName(const std::wstring& input) {
    std::wstring p = trimTrailingSeparators(normalizeSeparators(input));
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return p;
    if (pos + 1 >= p.size()) return L"";
    return p.substr(pos + 1);
}

std::wstring dirName(const std::wstring& input) {
    std::wstring p = trimTrailingSeparators(normalizeSeparators(input));
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    if (pos == 0) return p.substr(0, 1);
    if (pos == 2 && p[1] == L':') return p.substr(0, 3);
    return p.substr(0, pos);
}

std::wstring extensionLower(const std::wstring& path) {
    std::wstring name = baseName(path);
    size_t pos = name.find_last_of(L'.');
    if (pos == std::wstring::npos) return L"";
    return lowerAscii(name.substr(pos));
}

std::wstring nameStem(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return name;
    return name.substr(0, dot);
}
std::wstring nameExtension(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return L"";
    return name.substr(dot);
}

bool pathExists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool samePath(const std::wstring& a, const std::wstring& b) {
    std::wstring aa = toAbsolute(a), bb = toAbsolute(b);
    if (aa.size() != bb.size()) return false;
    return CompareStringOrdinal(aa.c_str(), static_cast<int>(aa.size()), bb.c_str(),
                                static_cast<int>(bb.size()), TRUE) == CSTR_EQUAL;
}

bool isSameOrInside(const std::wstring& child, const std::wstring& parent) {
    std::wstring c = toAbsolute(child), p = toAbsolute(parent);
    if (c.size() < p.size()) return false;
    if (CompareStringOrdinal(c.c_str(), static_cast<int>(p.size()), p.c_str(),
                             static_cast<int>(p.size()), TRUE) != CSTR_EQUAL)
        return false;
    if (c.size() == p.size()) return true;
    if (p.back() == L'\\') return true;
    return c[p.size()] == L'\\';
}

bool setFileTimesFrom(const std::wstring& path, const WIN32_FILE_ATTRIBUTE_DATA& info, bool directory) {
    DWORD flags = FILE_ATTRIBUTE_NORMAL;
    if (directory) flags |= FILE_FLAG_BACKUP_SEMANTICS;
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BOOL ok = SetFileTime(h, &info.ftCreationTime, &info.ftLastAccessTime, &info.ftLastWriteTime);
    CloseHandle(h);
    return ok != FALSE;
}

bool applyMetadata(const std::wstring& path, const WIN32_FILE_ATTRIBUTE_DATA& info) {
    SetFileAttributesW(path.c_str(), info.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY);
    return setFileTimesFrom(path, info, (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

bool readFileContents(const std::wstring& path, uint64_t maxBytes, std::string& out, bool& larger) {
    out.clear();
    larger = false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) {
        CloseHandle(h);
        return false;
    }
    uint64_t total = static_cast<uint64_t>(size.QuadPart);
    if (total > maxBytes) {
        larger = true;
        total = maxBytes;
    }
    out.resize(static_cast<size_t>(total));
    size_t done = 0;
    while (done < out.size()) {
        DWORD want = static_cast<DWORD>(std::min<uint64_t>(out.size() - done, 8ull * 1024ull * 1024ull));
        DWORD got = 0;
        if (!ReadFile(h, &out[done], want, &got, nullptr)) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        if (got == 0) break;
        done += got;
    }
    out.resize(done);
    CloseHandle(h);
    return true;
}

bool writeFileBytes(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t done = 0;
    bool ok = true;
    DWORD savedError = 0;
    while (done < data.size()) {
        DWORD want = static_cast<DWORD>(std::min<size_t>(data.size() - done, 8ull * 1024ull * 1024ull));
        DWORD wrote = 0;
        if (!WriteFile(h, data.data() + done, want, &wrote, nullptr) || wrote == 0) {
            savedError = GetLastError();
            if (savedError == 0) savedError = ERROR_WRITE_FAULT;
            ok = false;
            break;
        }
        done += wrote;
    }
    if (ok) {
        if (!FlushFileBuffers(h)) {
            savedError = GetLastError();
            if (savedError == 0) savedError = ERROR_WRITE_FAULT;
            ok = false;
        }
    }
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(path.c_str());
        // Keep the write/flush error for callers even though DeleteFileW may
        // overwrite the thread's last-error value.
        SetLastError(savedError);
    }
    return ok;
}

bool readWholeHeader(const std::wstring& path, size_t atMost, std::string& out) {
    bool larger = false;
    uint64_t limit = atMost;
    if (!readFileContents(path, limit, out, larger)) return false;
    return true;
}

bool directoryIsEmpty(const std::wstring& dir, bool& ok) {
    std::wstring pattern = joinPath(dir, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        ok = (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES);
        return true;
    }
    bool empty = true;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    ok = true;
    return empty;
}

bool removeTree(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            std::wstring pattern = joinPath(path, L"*");
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    removeTree(joinPath(path, fd.cFileName));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return RemoveDirectoryW(path.c_str()) != FALSE;
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(path.c_str()) != FALSE;
}

std::wstring uniqueSiblingPath(const std::wstring& dir, const std::wstring& desiredName,
                               bool isDirectory, const std::wstring& ignoreFullPath) {
    std::wstring candidate = joinPath(dir, desiredName);
    if (!pathExists(candidate) || (!ignoreFullPath.empty() && samePath(candidate, ignoreFullPath))) {
        return candidate;
    }
    std::wstring stem = isDirectory ? desiredName : nameStem(desiredName);
    std::wstring ext = isDirectory ? L"" : nameExtension(desiredName);
    for (int n = 1; n < 10000; ++n) {
        std::wstring suffix = (n == 1) ? L" (fixed)" : (L" (fixed " + std::to_wstring(n) + L")");
        std::wstring name = stem + suffix + ext;
        if (name.size() > 240) break;
        candidate = joinPath(dir, name);
        if (!pathExists(candidate) || (!ignoreFullPath.empty() && samePath(candidate, ignoreFullPath))) {
            return candidate;
        }
    }
    return L"";
}

std::wstring quoteArgImpl(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring bytesToWideLoose(const std::string& bytes) {
    std::wstring w;
    if (decodeCodePageStrict(bytes, CP_UTF8, w)) return w;
    w.clear();
    if (bytes.empty()) return w;
    int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (n <= 0) return w;
    w.resize(static_cast<size_t>(n));
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), &w[0], n);
    return w;
}

std::wstring describeSevenZipFailure(const SevenZipResult& r, bool hadPassword) {
    std::wstring all = lowerAscii(bytesToWideLoose(r.out + "\n" + r.err));
    if (contains(all, L"wrong password") || contains(all, L"enter password") ||
        contains(all, L"encrypted") || contains(all, L"password")) {
        if (!hadPassword) return L"压缩包已加密，需要密码；请使用 -p/--password 或 --password-file";
        return L"压缩包密码错误，或加密内容无法解密";
    }
    if (contains(all, L"not archive") || contains(all, L"is not archive") ||
        contains(all, L"can not open file as archive")) {
        return L"不是有效的压缩包";
    }
    if (contains(all, L"missing volume") || contains(all, L"can not find volume") ||
        (contains(all, L"volume") && contains(all, L"missing"))) {
        return L"压缩包分卷不完整，无法处理";
    }
    if (contains(all, L"crc failed") || contains(all, L"data error") ||
        contains(all, L"unexpected end") || contains(all, L"headers error")) {
        return L"压缩包已损坏，或数据校验失败";
    }
    return L"7-Zip 处理失败（压缩包可能损坏或格式不受支持）";
}

std::wstring lastUsefulLine(const SevenZipResult& r) {
    std::wstring text = bytesToWideLoose(r.err);
    if (trimWide(text).empty()) text = bytesToWideLoose(r.out);
    size_t end = text.size();
    while (end > 0) {
        size_t pos = text.rfind(L'\n', end - 1);
        std::wstring line = trimWide(text.substr(pos == std::wstring::npos ? 0 : pos + 1, end - (pos == std::wstring::npos ? 0 : pos + 1)));
        if (!line.empty() && line.rfind(L"Scanning", 0) != 0 && line.rfind(L"Extracting archive", 0) != 0) {
            if (line.size() > 240) line.resize(240);
            return line;
        }
        if (pos == std::wstring::npos) break;
        end = pos;
    }
    return L"";
}

enum class ArchiveKind { Zip, SevenZ, Tar, Gzip, Bzip2, Xz, ConvertZip };

ArchiveKind kindFromType(const std::wstring& type) {
    std::wstring t = lowerAscii(type);
    if (t == L"zip") return ArchiveKind::Zip;
    if (t == L"7z") return ArchiveKind::SevenZ;
    if (t == L"tar") return ArchiveKind::Tar;
    if (t == L"gzip") return ArchiveKind::Gzip;
    if (t == L"bzip2") return ArchiveKind::Bzip2;
    if (t == L"xz") return ArchiveKind::Xz;
    return ArchiveKind::ConvertZip;
}

ArchiveKind fallbackKind(const std::wstring& path) {
    std::wstring ext = extensionLower(path);
    if (ext == L".zip" || ext == L".zipx") return ArchiveKind::Zip;
    if (ext == L".7z") return ArchiveKind::SevenZ;
    if (ext == L".tar") return ArchiveKind::Tar;
    if (ext == L".gz" || ext == L".tgz") return ArchiveKind::Gzip;
    if (ext == L".bz2" || ext == L".tbz" || ext == L".tbz2") return ArchiveKind::Bzip2;
    if (ext == L".xz" || ext == L".txz") return ArchiveKind::Xz;
    return ArchiveKind::ConvertZip;
}

const wchar_t* kindName(ArchiveKind k) {
    switch (k) {
        case ArchiveKind::Zip: return L"ZIP";
        case ArchiveKind::SevenZ: return L"7Z";
        case ArchiveKind::Tar: return L"TAR";
        case ArchiveKind::Gzip: return L"GZIP";
        case ArchiveKind::Bzip2: return L"BZIP2";
        case ArchiveKind::Xz: return L"XZ";
        default: return L"ZIP";
    }
}
const wchar_t* sevenZipFormat(ArchiveKind k) {
    switch (k) {
        case ArchiveKind::Zip: return L"zip";
        case ArchiveKind::SevenZ: return L"7z";
        case ArchiveKind::Tar: return L"tar";
        case ArchiveKind::Gzip: return L"gzip";
        case ArchiveKind::Bzip2: return L"bzip2";
        case ArchiveKind::Xz: return L"xz";
        default: return L"zip";
    }
}

struct DirCleanup {
    std::wstring path;
    ~DirCleanup() {
        if (!path.empty()) removeTree(path);
    }
};

} // namespace

namespace w2lfix_detail {
std::wstring quoteArg(const std::wstring& arg) { return quoteArgImpl(arg); }
} // namespace w2lfix_detail

// ---------------------------------------------------------------------------
// Console output
// ---------------------------------------------------------------------------

static void writeConsoleHandle(HANDLE h, const std::wstring& text) {
    if (h == INVALID_HANDLE_VALUE || h == nullptr || text.empty()) return;
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {
        size_t off = 0;
        while (off < text.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(text.size() - off, 8192));
            DWORD written = 0;
            if (!WriteConsoleW(h, text.data() + off, chunk, &written, nullptr) || written == 0) break;
            off += written;
        }
    } else {
        std::string u = wideToUtf8(text);
        if (u.empty() && !text.empty()) {
            // Should not happen (our strings are all valid UTF-16). Never
            // silently drop an error message.
            u = "?";
        }
        size_t off = 0;
        while (off < u.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(u.size() - off, 8192));
            DWORD written = 0;
            if (!WriteFile(h, u.data() + off, chunk, &written, nullptr) || written == 0) break;
            off += written;
        }
    }
}

void writeStdout(const std::wstring& text) { writeConsoleHandle(GetStdHandle(STD_OUTPUT_HANDLE), text); }
void writeStderr(const std::wstring& text) { writeConsoleHandle(GetStdHandle(STD_ERROR_HANDLE), text); }

// ---------------------------------------------------------------------------
// Fixer construction, temp state, logging
// ---------------------------------------------------------------------------

Fixer::Fixer(Options options, const std::wstring& exeDir) : opt_(std::move(options)), exeDir_(exeDir) {}
Fixer::~Fixer() {
    if (!tempRoot_.empty()) removeTree(tempRoot_);
}

void Fixer::action(const std::wstring& message) {
    if (opt_.quiet) return;
    writeStdout((opt_.dryRun ? L"[预览] " : L"") + message + L"\n");
}
void Fixer::note(const std::wstring& message) {
    if (opt_.quiet || !opt_.verbose) return;
    writeStdout((opt_.dryRun ? L"[预览] " : L"") + message + L"\n");
}
void Fixer::warning(const std::wstring& message) {
    if (opt_.quiet) return;
    writeStderr(L"[提示] " + message + L"\n");
}
void Fixer::error(const std::wstring& message) {
    ++stats_.errors;
    writeStderr(L"[错误] " + message + L"\n");
}

bool Fixer::ensureTempRoot() {
    if (!tempRoot_.empty()) return true;
    wchar_t tempBuffer[32768];
    std::vector<std::wstring> bases;
    DWORD got = GetTempPathW(32768, tempBuffer);
    if (got > 0 && got < 32768) bases.emplace_back(tempBuffer, got);
    wchar_t cwdBuffer[32768];
    DWORD cwdLen = GetCurrentDirectoryW(32768, cwdBuffer);
    if (cwdLen > 0 && cwdLen < 32768) bases.emplace_back(cwdBuffer, cwdLen);
    if (!exeDir_.empty()) bases.push_back(exeDir_);
    uint64_t stamp = GetTickCount64();
    for (const auto& base : bases) {
        for (int i = 0; i < 24; ++i) {
            std::wstring candidate = joinPath(base, L".w2lfix-" + std::to_wstring(GetCurrentProcessId()) +
                                                           L"-" + std::to_wstring(stamp) + L"-" + std::to_wstring(i));
            if (CreateDirectoryW(candidate.c_str(), nullptr)) {
                tempRoot_ = candidate;
                return true;
            }
            DWORD e = GetLastError();
            if (e != ERROR_ALREADY_EXISTS) break;
        }
    }
    return false;
}

std::wstring Fixer::newTempSubdir(const std::wstring& label) {
    if (tempRoot_.empty()) return L"";
    std::wstring p = joinPath(tempRoot_, label + L"-" + std::to_wstring(counter_++));
    if (!CreateDirectoryW(p.c_str(), nullptr)) return L"";
    return p;
}

std::wstring Fixer::newTempSibling(const std::wstring& target) {
    std::wstring dir = dirName(target);
    for (int i = 0; i < 1000; ++i) {
        std::wstring name = L".w2lfix-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(counter_++) + L".tmp";
        std::wstring p = joinPath(dir, name);
        if (!pathExists(p)) return p;
    }
    return L"";
}

bool Fixer::locateSevenZip() {
    if (!sevenZip_.empty()) return true;
    auto tryPath = [&](const std::wstring& p) -> bool {
        if (p.empty()) return false;
        DWORD a = GetFileAttributesW(p.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return false;
        sevenZip_ = toAbsolute(p);
        return true;
    };
    wchar_t envBuf[32768];
    DWORD en = GetEnvironmentVariableW(L"W2LFIX_7Z", envBuf, 32768);
    if (en > 0 && en < 32768) {
        if (tryPath(std::wstring(envBuf, en))) return true;
    }
    if (tryPath(joinPath(exeDir_, L"7z.exe"))) return true;
    if (tryPath(joinPath(exeDir_, L"7za.exe"))) return true;
    if (tryPath(joinPath(joinPath(exeDir_, L"tools"), L"7z.exe"))) return true;
    for (const wchar_t* name : {L"7z.exe", L"7za.exe"}) {
        wchar_t found[MAX_PATH];
        DWORD n = SearchPathW(nullptr, name, nullptr, MAX_PATH, found, nullptr);
        if (n > 0 && n < MAX_PATH) {
            if (tryPath(std::wstring(found, n))) return true;
        }
    }
    wchar_t pf[MAX_PATH], pf86[MAX_PATH], local[MAX_PATH];
    DWORD a = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
    if (a > 0 && a < MAX_PATH) {
        std::wstring p = joinPath(std::wstring(pf, a), L"7-Zip\\7z.exe");
        if (tryPath(p)) return true;
    }
    DWORD b = GetEnvironmentVariableW(L"ProgramFiles(x86)", pf86, MAX_PATH);
    if (b > 0 && b < MAX_PATH) {
        std::wstring p = joinPath(std::wstring(pf86, b), L"7-Zip\\7z.exe");
        if (tryPath(p)) return true;
    }
    DWORD c = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (c > 0 && c < MAX_PATH) {
        std::wstring p = joinPath(std::wstring(local, c), L"Programs\\7-Zip\\7z.exe");
        if (tryPath(p)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Child 7-Zip processes
// ---------------------------------------------------------------------------

SevenZipResult Fixer::runSevenZip(const std::vector<std::wstring>& args,
                                  const std::wstring& cwd, bool listing) {
    (void)listing;
    SevenZipResult result;
    if (sevenZip_.empty() || tempRoot_.empty()) return result;

    std::wstring tag = L"capture-" + std::to_wstring(counter_++);
    std::wstring outPath = joinPath(tempRoot_, tag + L".out");
    std::wstring errPath = joinPath(tempRoot_, tag + L".err");
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    auto openCapture = [&](const std::wstring& p) {
        return CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, nullptr);
    };
    HANDLE hOut = openCapture(outPath);
    HANDLE hErr = openCapture(errPath);
    HANDLE hIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE || hErr == INVALID_HANDLE_VALUE || hIn == INVALID_HANDLE_VALUE) {
        result.err = wideToUtf8(L"无法创建 7-Zip 输出捕获文件: " + formatWinError(GetLastError()));
        if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut);
        if (hErr != INVALID_HANDLE_VALUE) CloseHandle(hErr);
        if (hIn != INVALID_HANDLE_VALUE) CloseHandle(hIn);
        DeleteFileW(outPath.c_str());
        DeleteFileW(errPath.c_str());
        return result;
    }

    std::wstring cmd = quoteArgImpl(sevenZip_);
    for (const auto& a : args) {
        cmd += L" ";
        cmd += quoteArgImpl(a);
    }
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hIn;
    si.hStdOutput = hOut;
    si.hStdError = hErr;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(sevenZip_.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    result.launched = ok != FALSE;
    if (!ok) {
        DWORD e = GetLastError();
        result.err = wideToUtf8(L"启动 7-Zip 失败: " + formatWinError(e));
        CloseHandle(hOut);
        CloseHandle(hErr);
        CloseHandle(hIn);
        DeleteFileW(outPath.c_str());
        DeleteFileW(errPath.c_str());
        return result;
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    result.exitCode = static_cast<int>(ec);
    CloseHandle(pi.hProcess);
    CloseHandle(hOut);
    CloseHandle(hErr);
    CloseHandle(hIn);

    bool larger = false;
    readFileContents(outPath, 128ull * 1024ull * 1024ull, result.out, larger);
    readFileContents(errPath, 128ull * 1024ull * 1024ull, result.err, larger);
    DeleteFileW(outPath.c_str());
    DeleteFileW(errPath.c_str());
    return result;
}

namespace {

struct ParsedArchiveListing {
    ArchiveInfo info;
    bool hasReplacement = false;
};

ParsedArchiveListing parseArchiveListing(const std::string& raw, int exitCode) {
    ParsedArchiveListing parsed;
    ArchiveInfo& info = parsed.info;
    std::wstring out = bytesToWideLoose(raw);
    size_t pos = 0;
    while (pos <= out.size()) {
        size_t end = out.find(L'\n', pos);
        if (end == std::wstring::npos) end = out.size();
        std::wstring line = trimWide(out.substr(pos, end - pos));
        pos = end + 1;
        if (startsWith(line, L"Path = ")) {
            for (wchar_t ch : line) {
                uint32_t cp = static_cast<uint16_t>(ch);
                // With an unsuitable code page 7-Zip 26.06 may emit Private
                // Use Area characters (and occasional C0/C1 controls) rather
                // than U+FFFD when a legacy byte sequence is not valid UTF-8.
                if (cp == 0xFFFD || (cp >= 0xE000 && cp <= 0xF8FF) ||
                    cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) {
                    parsed.hasReplacement = true;
                    break;
                }
            }
        } else if (startsWith(line, L"Type = ") && info.type.empty()) {
            info.type = trimWide(line.substr(7));
        } else if (startsWith(line, L"Encrypted = ")) {
            if (trimWide(line.substr(12)) == L"+") info.encrypted = true;
        } else if (startsWith(line, L"Method = ")) {
            std::wstring m = lowerAscii(line.substr(9));
            if (contains(m, L"aes")) info.aes = true;
            if (contains(m, L"zipcrypto")) info.zipcrypto = true;
        }
    }
    info.listed = !info.type.empty() && (exitCode == 0 || exitCode == 1);
    return parsed;
}

} // namespace

ArchiveInfo Fixer::probeArchive(const std::wstring& path) {
    ArchiveInfo info;
    if (sevenZip_.empty()) return info;
    auto list = [&](unsigned codepage, bool& hasReplacement) -> ArchiveInfo {
        // Without -ba the listing begins with the archive's own metadata block
        // ("Type = tar" etc.). TAR entries have no per-entry Type field, so
        // omitting -ba is required to identify them reliably.
        std::vector<std::wstring> args = {L"l", L"-slt", L"-sccUTF-8", L"-bd", L"-bsp0"};
        if (!opt_.password.empty()) args.push_back(L"-p" + opt_.password);
        if (codepage > 0) args.push_back(L"-mcp=" + std::to_wstring(codepage));
        args.push_back(L"--");
        args.push_back(path);
        hasReplacement = false;
        SevenZipResult r = runSevenZip(args, L"", true);
        if (!r.launched) return ArchiveInfo{};
        ParsedArchiveListing parsed = parseArchiveListing(r.out, r.exitCode);
        if (!parsed.info.listed) {
            std::wstring all = lowerAscii(bytesToWideLoose(r.out + "\n" + r.err));
            if (contains(all, L"enter password") || contains(all, L"wrong password") ||
                contains(all, L"encrypted archive")) {
                // Header-encrypted 7z archives cannot be listed without the
                // password. Remember this so we can give an actionable error.
                parsed.info.encrypted = true;
            }
        }
        hasReplacement = parsed.hasReplacement;
        return parsed.info;
    };

    // First list without -mcp: 7-Zip rejects -mcp for 7z/gzip/bzip2/xz and some
    // other formats. We can only choose a code page after learning the type.
    bool ignoredReplacement = false;
    ArchiveInfo initial = list(0, ignoredReplacement);
    info = initial;
    std::wstring type = lowerAscii(info.type);
    if (type == L"tar") {
        // TAR has no UTF-8 flag and modern tarballs normally store UTF-8 bytes.
        // In auto mode prefer UTF-8 unless 7-Zip had to insert replacement
        // characters (which means the names are probably in a legacy code page).
        bool autoMode = !opt_.archiveCodepageExplicit || opt_.archiveCodepage == 0;
        if (autoMode) {
            bool replacement = false;
            ArchiveInfo utf8 = list(65001, replacement);
            if (utf8.listed && !replacement) {
                info = utf8;
                info.codepage = 65001;
            } else if (opt_.archiveCodepage > 0) {
                bool ignored = false;
                info = list(static_cast<unsigned>(opt_.archiveCodepage), ignored);
                info.codepage = static_cast<unsigned>(opt_.archiveCodepage);
            } else {
                info = initial;
            }
        } else if (opt_.archiveCodepage > 0) {
            bool replacement = false;
            info = list(static_cast<unsigned>(opt_.archiveCodepage), replacement);
            info.codepage = static_cast<unsigned>(opt_.archiveCodepage);
        }
    } else if (type == L"zip" && opt_.archiveCodepage > 0) {
        bool replacement = false;
        info = list(static_cast<unsigned>(opt_.archiveCodepage), replacement);
        info.codepage = static_cast<unsigned>(opt_.archiveCodepage);
    }
    return info;
}

namespace {

bool getSingleRootFile(const std::wstring& dir, std::wstring& name) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    int count = 0;
    std::wstring found;
    bool isDir = false;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        ++count;
        found = fd.cFileName;
        isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (count > 1) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (count == 1 && !isDir) {
        name = found;
        return true;
    }
    return false;
}

bool isSafeNameForFixer(const std::wstring& name) {
    if (name.empty() || name.size() > 240) return false;
    if (name == L"." || name == L"..") return false;
    if (name.back() == L'.' || name.back() == L' ') return false;
    for (wchar_t c : name) {
        if (static_cast<uint16_t>(c) < 0x20 || c == 0x7F) return false;
        if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' ||
            c == L'\\' || c == L'|' || c == L'?' || c == L'*')
            return false;
    }
    return true;
}

} // namespace

bool Fixer::fixFileContent(const std::wstring& path, const std::wstring& display) {
    if (opt_.contentMode == TextEncoding::Off) return true;
    std::string bytes;
    bool larger = false;
    if (!readFileContents(path, kMaxTextBytes, bytes, larger)) {
        error(L"无法读取文件: " + display + L"（" + formatWinError(GetLastError()) + L"）");
        return false;
    }
    if (larger) {
        ++stats_.skipped;
        note(L"[跳过] " + display + L": 文件超过 64 MiB，未做内容转码");
        return true;
    }
    TextConvertResult converted = convertTextBytes(bytes, opt_.contentMode, opt_.addUtf8Bom);
    if (!converted.converted) return true;
    std::wstring desc = converted.sourceLabel +
                        (opt_.addUtf8Bom ? L" → UTF-8 BOM" : L" → UTF-8");
    if (opt_.dryRun) {
        action(L"[文本] " + display + L": " + desc);
        ++stats_.textFixed;
        return true;
    }
    std::wstring temp = newTempSibling(path);
    if (temp.empty()) {
        error(L"无法为文本文件创建临时文件: " + display);
        return false;
    }
    if (!writeFileBytes(temp, converted.utf8)) {
        DWORD e = GetLastError();
        std::wstring message = L"无法在目标目录创建转码临时文件: " + display + L"（" + formatWinError(e) + L"）";
        if (e == ERROR_ACCESS_DENIED) {
            message += L"\n提示: 目标目录不可写，或程序本身位于沙盒/受限目录（低完整性进程）。"
                       L"请把整个 w2lfix 文件夹复制到普通目录后重试，或用 -o 指定可写输出目录。";
        }
        error(message);
        return false;
    }
    if (!replaceFilePreservingMetadata(temp, path)) {
        DWORD e = GetLastError();
        DeleteFileW(temp.c_str());
        error(L"无法替换文本文件（文件可能被占用或只读）: " + display + L"（" + formatWinError(e) + L"）");
        return false;
    }
    action(L"[文本] " + display + L": " + desc);
    ++stats_.textFixed;
    return true;
}

bool Fixer::replaceFilePreservingMetadata(const std::wstring& tempPath,
                                           const std::wstring& targetPath) {
    WIN32_FILE_ATTRIBUTE_DATA old{};
    bool had = GetFileAttributesExW(targetPath.c_str(), GetFileExInfoStandard, &old) != FALSE;
    if (had) {
        SetFileAttributesW(tempPath.c_str(), FILE_ATTRIBUTE_NORMAL);
        setFileTimesFrom(tempPath, old, false);
    }
    bool clearedReadOnly = false;
    DWORD lastErr = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD curAttrs = GetFileAttributesW(targetPath.c_str());
        if (curAttrs != INVALID_FILE_ATTRIBUTES && (curAttrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(targetPath.c_str(), curAttrs & ~FILE_ATTRIBUTE_READONLY);
            clearedReadOnly = true;
        }
        if (had) {
            if (ReplaceFileW(targetPath.c_str(), tempPath.c_str(), nullptr,
                             REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) {
                SetFileAttributesW(targetPath.c_str(), old.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY);
                setFileTimesFrom(targetPath, old, false);
                return true;
            }
            lastErr = GetLastError();
            if (lastErr == ERROR_UNABLE_TO_MOVE_REPLACEMENT ||
                lastErr == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 ||
                lastErr == ERROR_UNABLE_TO_REMOVE_REPLACED) {
                Sleep(120 * (attempt + 1));
                continue;
            }
        }
        if (MoveFileExW(tempPath.c_str(), targetPath.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            if (had) {
                SetFileAttributesW(targetPath.c_str(), old.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY);
                setFileTimesFrom(targetPath, old, false);
            }
            return true;
        }
        lastErr = GetLastError();
        DWORD nowAttrs = GetFileAttributesW(targetPath.c_str());
        if (nowAttrs != INVALID_FILE_ATTRIBUTES && (nowAttrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(targetPath.c_str(), nowAttrs & ~FILE_ATTRIBUTE_READONLY);
            clearedReadOnly = true;
        }
        Sleep(120 * (attempt + 1));
    }
    if (had && clearedReadOnly) SetFileAttributesW(targetPath.c_str(), old.dwFileAttributes);
    SetLastError(lastErr);
    return false;
}

bool Fixer::maybeRename(std::wstring& path, const std::wstring& display, bool isDir) {
    if (!opt_.nameFix) return true;
    std::wstring oldName = baseName(path);
    if (oldName.empty()) return true;
    std::wstring fixedName = normalizeNfc(repairMojibakeName(oldName));
    if (fixedName == oldName) return true;
    if (!isSafeNameForFixer(fixedName)) {
        note(L"[名称] 保持原名（修复结果不是合法文件名）: " + display);
        return true;
    }
    std::wstring dir = dirName(path);
    std::wstring newPath = joinPath(dir, fixedName);
    bool caseOnly = false;
    if (pathExists(newPath)) {
        if (samePath(newPath, path)) {
            caseOnly = true;
        } else {
            newPath = uniqueSiblingPath(dir, fixedName, isDir, L"");
            if (newPath.empty()) {
                ++stats_.errors;
                writeStderr(L"[错误] 无法为改名生成不冲突的文件名: " + display + L"\n");
                return false;
            }
        }
    }
    std::wstring newName = baseName(newPath);
    if (newName == oldName) return true;
    if (opt_.dryRun) {
        action(L"[名称] " + display + L": " + oldName + L" → " + newName);
        ++stats_.namesFixed;
        path = newPath;
        return true;
    }
    if (caseOnly) {
        std::wstring temp = newTempSibling(path);
        if (temp.empty() || !MoveFileExW(path.c_str(), temp.c_str(), MOVEFILE_WRITE_THROUGH)) {
            DWORD e = GetLastError();
            error(L"大小写重命名失败: " + display + L"（" + formatWinError(e) + L"）");
            return false;
        }
        if (!MoveFileExW(temp.c_str(), newPath.c_str(), 0)) {
            DWORD e = GetLastError();
            MoveFileExW(temp.c_str(), path.c_str(), 0);
            error(L"大小写重命名失败: " + display + L"（" + formatWinError(e) + L"）");
            return false;
        }
    } else if (!MoveFileExW(path.c_str(), newPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        error(L"重命名失败: " + display + L" → " + newName + L"（" + formatWinError(e) + L"）");
        return false;
    }
    action(L"[名称] " + display + L": " + oldName + L" → " + newName);
    ++stats_.namesFixed;
    path = newPath;
    return true;
}

bool Fixer::copyTree(const std::wstring& src, const std::wstring& dst) {
    DWORD attrs = GetFileAttributesW(src.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE;
    }
    if (!CreateDirectoryW(dst.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(src, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES;
    }
    bool ok = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            warning(L"复制时跳过符号链接或重解析点: " + joinPath(src, fd.cFileName));
            continue;
        }
        std::wstring s = joinPath(src, fd.cFileName);
        std::wstring d = joinPath(dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copyTree(s, d)) ok = false;
        } else {
            if (!CopyFileW(s.c_str(), d.c_str(), FALSE)) ok = false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &info)) {
        setFileTimesFrom(dst, info, true);
    }
    return ok;
}

bool Fixer::looksLikeArchive(const std::wstring& path) {
    std::wstring ext = extensionLower(path);
    static const std::unordered_set<std::wstring> neverArchives = {
        L".exe", L".dll", L".sys", L".scr", L".com", L".msi", L".msp", L".msu"};
    static const std::unordered_set<std::wstring> documentsAndPackages = {
        L".docx", L".docm", L".dotx", L".dotm", L".xlsx", L".xlsm", L".xlsb",
        L".xltx", L".xltm", L".pptx", L".pptm", L".potx", L".potm", L".ppsx",
        L".ppsm", L".vsdx", L".vsdm", L".vssx", L".vssm", L".odt", L".ods",
        L".odp", L".odg", L".odf", L".ott", L".ots", L".otp", L".epub", L".jar",
        L".war", L".ear", L".aar", L".jmod", L".apk", L".apks", L".aab", L".ipa",
        L".usdz", L".pages", L".numbers", L".keynote", L".sketch", L".nupkg",
        L".vsix", L".appx", L".appxbundle", L".msix", L".msixbundle", L".xps",
        L".oxps", L".whl", L".egg", L".pyz", L".crx", L".xpi", L".kmz", L".love",
        L".sb3", L".mcpack", L".mcworld", L".mcaddon", L".3mf"};
    static const std::unordered_set<std::wstring> archiveExts = {
        L".zip", L".zipx", L".7z", L".rar", L".tar", L".gz", L".tgz", L".bz2",
        L".tbz", L".tbz2", L".xz", L".txz", L".lzma", L".cab", L".iso", L".img",
        L".udf", L".wim", L".swm", L".arj", L".lzh", L".lha", L".cpio", L".rpm",
        L".deb", L".dmg", L".hfs", L".vhd", L".vhdx", L".chm", L".xar", L".zst",
        L".tzst", L".z", L".taz"};
    if (neverArchives.count(ext)) return false;
    if (documentsAndPackages.count(ext) && !opt_.allArchives) return false;
    if (archiveExts.count(ext)) return true;

    std::string head;
    if (!readWholeHeader(path, 512, head)) return false;
    auto sig = [&](const char* s, size_t n) {
        return head.size() >= n && memcmp(head.data(), s, n) == 0;
    };
    if (sig("PK\x03\x04", 4) || sig("PK\x05\x06", 4) || sig("PK\x07\x08", 4) ||
        sig("PK\x06\x06", 4))
        return true;
    if (sig("7z\xBC\xAF\x27\x1C", 6)) return true;
    if (sig("Rar!\x1A\x07", 6)) return true;
    if (head.size() >= 2 && static_cast<unsigned char>(head[0]) == 0x1F &&
        static_cast<unsigned char>(head[1]) == 0x8B)
        return true;
    if (sig("BZh", 3) && head.size() >= 4 && head[3] >= '1' && head[3] <= '9') return true;
    if (sig("\xFD""7zXZ\x00", 6)) return true;
    if (sig("\x28\xB5\x2F\xFD", 4)) return true;
    if (sig("MSCF", 4)) return true;
    if (sig("!<arch>\n", 8)) return true;
    if (sig("070701", 6) || sig("070702", 6) || sig("070707", 6)) return true;
    if (sig("\xED\xAB\xEE\xDB", 4)) return true;
    if (head.size() >= 7 && head[2] == '-' && head[3] == 'l' && head[4] == 'h') return true;
    if (sig("MSWIM\x00\x00\x00", 8)) return true;
    if (sig("ITSF", 4)) return true;
    if (sig("xar!", 4)) return true;
    if (head.size() >= 262 && memcmp(head.data() + 257, "ustar", 5) == 0) return true;

    // ISO-9660: "CD001" at offset 0x8001 (32769).
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER off{};
        off.QuadPart = 32769;
        if (SetFilePointerEx(h, off, nullptr, FILE_BEGIN)) {
            char iso[5];
            DWORD got = 0;
            if (ReadFile(h, iso, 5, &got, nullptr) && got == 5 && memcmp(iso, "CD001", 5) == 0) {
                CloseHandle(h);
                return true;
            }
        }
        CloseHandle(h);
    }
    return false;
}

bool Fixer::processFile(std::wstring& path, const std::wstring& display, int depth) {
    ++stats_.scanned;
    if (looksLikeArchive(path)) {
        if (depth >= opt_.maxDepth) {
            warning(L"已超过最大嵌套层数，跳过压缩包: " + display);
            ++stats_.skipped;
            return true;
        }
        return processArchive(path, display, depth);
    }
    return fixFileContent(path, display);
}

bool Fixer::processArchive(std::wstring& path, const std::wstring& display, int depth) {
    if (sevenZip_.empty()) {
        error(L"发现压缩包但未找到 7z.exe；请将 7z.exe 和 7z.dll 放在程序目录: " + display);
        return false;
    }
    if (tempRoot_.empty()) {
        error(L"无法创建临时工作目录，不能处理压缩包: " + display);
        return false;
    }
    ArchiveInfo info = probeArchive(path);
    ArchiveKind kind = info.listed ? kindFromType(info.type) : fallbackKind(path);
    const bool hadPassword = !opt_.password.empty();
    auto archiveError = [&](const SevenZipResult& r, bool extraction) {
        std::wstring reason = extraction ? describeSevenZipFailure(r, hadPassword)
                                         : L"7-Zip 重新打包失败";
        error(L"压缩包处理失败: " + display + L" — " + reason);
        std::wstring detail = lastUsefulLine(r);
        if (opt_.verbose && !detail.empty()) note(L"7-Zip 输出: " + detail);
    };
    if (info.encrypted && !hadPassword) {
        error(L"压缩包处理失败: " + display +
              L" — 压缩包已加密，需要密码；请使用 -p/--password 或 --password-file");
        return false;
    }

    std::wstring stage = newTempSubdir(L"x");
    if (stage.empty()) {
        error(L"无法创建解包临时目录: " + display);
        return false;
    }
    DirCleanup cleanup{stage};

    std::vector<std::wstring> xargs = {L"x", L"-y", L"-aoa", L"-bd", L"-bso0",
                                        L"-bsp0", L"-bb0", L"-sccUTF-8"};
    if (hadPassword) xargs.push_back(L"-p" + opt_.password);
    if (info.codepage > 0 && (kind == ArchiveKind::Zip || kind == ArchiveKind::Tar))
        xargs.push_back(L"-mcp=" + std::to_wstring(info.codepage));
    xargs.push_back(L"-o" + stage);
    xargs.push_back(L"--");
    xargs.push_back(path);
    SevenZipResult xr = runSevenZip(xargs, L"", false);
    if (xr.exitCode != 0) {
        archiveError(xr, true);
        return false;
    }

    bool emptyOk = false;
    bool stageEmpty = directoryIsEmpty(stage, emptyOk);
    if (!emptyOk) {
        error(L"无法枚举解包后的临时目录: " + display);
        return false;
    }
    if (stageEmpty) {
        note(L"[压缩包] " + display + L": 空压缩包，无需重写");
        return true;
    }

    uint64_t errorsBefore = stats_.errors;
    processDirectory(stage, display + L"!", false, depth + 1, true);
    if (stats_.errors > errorsBefore) {
        warning(L"压缩包内部出现错误，原压缩包保持不变: " + display);
        return false;
    }

    std::wstring singleName;
    bool singleFileKind = (kind == ArchiveKind::Gzip || kind == ArchiveKind::Bzip2 ||
                           kind == ArchiveKind::Xz);
    if (singleFileKind && !getSingleRootFile(stage, singleName)) {
        kind = ArchiveKind::ConvertZip;
        singleFileKind = false;
    }

    bool convert = (kind == ArchiveKind::ConvertZip);
    std::wstring finalPath = path;
    if (convert) {
        std::wstring dir = dirName(path);
        std::wstring desired = nameStem(baseName(path)) + L".zip";
        finalPath = uniqueSiblingPath(dir, desired, false, L"");
        if (finalPath.empty()) {
            error(L"无法为转换为 ZIP 的压缩包生成不冲突的文件名: " + display);
            return false;
        }
    }

    bool outEncrypted = false;
    bool outZipCrypto = false;
    std::wstring what = std::wstring(L"重新打包为 ") + kindName(kind);
    if (kind == ArchiveKind::Zip || kind == ArchiveKind::ConvertZip) {
        what += L"，UTF-8 文件名";
        if (info.encrypted) {
            outEncrypted = true;
            outZipCrypto = (kind == ArchiveKind::Zip && info.zipcrypto && !info.aes);
            what += outZipCrypto ? L"，保留 ZipCrypto 加密" : L"，AES-256 加密";
        }
    } else if (kind == ArchiveKind::SevenZ && info.encrypted) {
        outEncrypted = true;
        what += L"，AES 加密";
    }
    if (convert) {
        std::wstring from = info.type.empty() ? std::wstring(L"原格式") : info.type;
        what += L"（" + from + L" → ZIP）";
    }
    std::wstring targetSuffix = (finalPath == path) ? L"" : (L" → " + baseName(finalPath));

    if (opt_.dryRun) {
        action(L"[压缩包] " + display + targetSuffix + L": " + what);
        ++stats_.archivesRepacked;
        path = finalPath;
        return true;
    }

    std::wstring outTemp = newTempSibling(path);
    if (outTemp.empty()) {
        error(L"无法为重新打包创建临时文件: " + display);
        return false;
    }
    std::vector<std::wstring> aargs = {L"a", std::wstring(L"-t") + sevenZipFormat(kind),
                                        L"-y", L"-bd", L"-bso0", L"-bsp0", L"-bb0",
                                        L"-sccUTF-8"};
    if (kind == ArchiveKind::Zip || kind == ArchiveKind::ConvertZip) {
        aargs.push_back(L"-mcu=on");
        if (outEncrypted) {
            if (kind == ArchiveKind::Zip) aargs.push_back(outZipCrypto ? L"-mem=ZipCrypto" : L"-mem=AES256");
            else aargs.push_back(L"-mem=AES256");
            aargs.push_back(L"-p" + opt_.password);
        }
    } else if (kind == ArchiveKind::SevenZ) {
        if (outEncrypted) {
            aargs.push_back(L"-p" + opt_.password);
            aargs.push_back(L"-mhe=on");
        }
    }
    aargs.push_back(outTemp);
    if (singleFileKind) {
        aargs.push_back(L"-spd");
        aargs.push_back(singleName);
    } else {
        aargs.push_back(L"*");
    }
    SevenZipResult ar = runSevenZip(aargs, stage, false);
    if (ar.exitCode != 0 || !pathExists(outTemp)) {
        archiveError(ar, false);
        DeleteFileW(outTemp.c_str());
        return false;
    }

    std::vector<std::wstring> targs = {L"t", L"-y", L"-bd", L"-bso0", L"-bsp0", L"-bb0",
                                        L"-sccUTF-8"};
    if (outEncrypted) targs.push_back(L"-p" + opt_.password);
    targs.push_back(L"--");
    targs.push_back(outTemp);
    SevenZipResult tr = runSevenZip(targs, L"", false);
    if (tr.exitCode != 0) {
        error(L"压缩包处理失败: " + display + L" — 重新打包后的压缩包未通过 7-Zip 自检，原文件未改动");
        std::wstring detail = lastUsefulLine(tr);
        if (opt_.verbose && !detail.empty()) note(L"7-Zip 输出: " + detail);
        DeleteFileW(outTemp.c_str());
        return false;
    }

    if (convert) {
        WIN32_FILE_ATTRIBUTE_DATA old{};
        bool hadInfo = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &old) != FALSE;
        if (!MoveFileExW(outTemp.c_str(), finalPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
            DWORD e = GetLastError();
            DeleteFileW(outTemp.c_str());
            error(L"无法写入转换后的 ZIP: " + finalPath + L"（" + formatWinError(e) + L"）");
            return false;
        }
        DWORD oldAttrs = GetFileAttributesW(path.c_str());
        if (oldAttrs != INVALID_FILE_ATTRIBUTES && (oldAttrs & FILE_ATTRIBUTE_READONLY))
            SetFileAttributesW(path.c_str(), oldAttrs & ~FILE_ATTRIBUTE_READONLY);
        if (!DeleteFileW(path.c_str())) {
            DWORD e = GetLastError();
            if (oldAttrs != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(path.c_str(), oldAttrs);
            DeleteFileW(finalPath.c_str());
            error(L"已生成 ZIP 但无法删除原压缩包，操作已回退: " + display + L"（" + formatWinError(e) + L"）");
            return false;
        }
        if (hadInfo) applyMetadata(finalPath, old);
    } else {
        if (!replaceFilePreservingMetadata(outTemp, path)) {
            DWORD e = GetLastError();
            DeleteFileW(outTemp.c_str());
            error(L"无法替换原压缩包（可能被占用或只读）: " + display + L"（" + formatWinError(e) + L"）");
            return false;
        }
    }
    action(L"[压缩包] " + display + targetSuffix + L": " + what);
    ++stats_.archivesRepacked;
    path = finalPath;
    return true;
}

bool Fixer::processDirectory(std::wstring dir, const std::wstring& display,
                             bool renameSelf, int depth, bool staging) {
    struct Entry {
        std::wstring path;
        std::wstring name;
        bool directory;
        bool reparse;
    };
    auto enumerate = [&](const std::wstring& d, std::vector<Entry>& entries) -> DWORD {
        entries.clear();
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(joinPath(d, L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return GetLastError();
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            entries.push_back({joinPath(d, fd.cFileName), fd.cFileName,
                               (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                               (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        return ERROR_SUCCESS;
    };

    bool ok = true;
    std::unordered_set<std::wstring> preparedPaths;
    const unsigned workers = resolveWorkerCount(opt_);

    // Plain-file content conversion and the independent per-file temp-write /
    // replace operations run in worker pools. Prepared data stays in memory
    // until its batch reaches the configured budget. Renames, archives,
    // logging, and statistics stay on this thread, which preserves collision
    // handling and the original sequential algorithm's observable ordering.
    if (workers > 1 && opt_.contentMode != TextEncoding::Off) {
        struct BatchJob {
            std::wstring path;
            std::wstring display;
            uint64_t bytes = 0;
            PreparedTextResult result;
        };
        std::vector<BatchJob> jobs;
        uint64_t bufferedBytes = 0;
        const uint64_t memoryMb =
            std::max<uint64_t>(1, std::min<uint64_t>(opt_.bufferMemoryMb, 65536));
        const uint64_t budget = memoryMb * 1024ull * 1024ull;

        auto prepareOne = [&](const std::wstring& path) -> PreparedTextResult {
            PreparedTextResult result;
            std::string bytes;
            bool larger = false;
            if (!readFileContents(path, kMaxTextBytes, bytes, larger)) {
                result.kind = PreparedTextResult::Kind::Error;
                result.errorCode = GetLastError();
                return result;
            }
            if (larger) {
                result.kind = PreparedTextResult::Kind::TooLarge;
                return result;
            }
            TextConvertResult converted = convertTextBytes(bytes, opt_.contentMode, opt_.addUtf8Bom);
            if (converted.converted) {
                result.kind = PreparedTextResult::Kind::Converted;
                result.utf8 = std::move(converted.utf8);
                result.sourceLabel = std::move(converted.sourceLabel);
            }
            return result;
        };

        auto commitBatch = [&]() -> bool {
            if (jobs.empty()) return true;
            std::vector<std::thread> pool;
            const size_t threadCount = std::min<size_t>(workers, jobs.size());
            if (threadCount > 1) {
                std::atomic<size_t> nextIndex{0};
                auto consume = [&]() {
                    for (;;) {
                        size_t index = nextIndex.fetch_add(1);
                        if (index >= jobs.size()) break;
                        jobs[index].result = prepareOne(jobs[index].path);
                    }
                };
                try {
                    for (size_t i = 1; i < threadCount; ++i) pool.emplace_back(consume);
                } catch (...) {
                    // If a worker cannot be created, still finish the queued
                    // work on the remaining threads and this thread.
                }
                consume();
                for (auto& t : pool) t.join();
            } else {
                for (auto& job : jobs) job.result = prepareOne(job.path);
            }

            if (opt_.verbose) {
                note(L"[内存批] 已准备 " + std::to_wstring(jobs.size()) + L" 个文本文件，输入合计 " +
                     std::to_wstring(bufferedBytes) + L" 字节");
            }

            // Converted plain files are independent (renames happen later in
            // the sequenced pass), so their temp-file writes and atomic
            // replacements can also run in parallel. Logging and stats stay
            // on this thread in original order.
            struct WriteOutcome {
                enum class Kind { None, Ok, TempNameError, WriteError, ReplaceError };
                Kind kind = Kind::None;
                DWORD errorCode = 0;
            };
            std::vector<WriteOutcome> outcomes(jobs.size());
            auto writeJob = [&](size_t index) {
                if (jobs[index].result.kind != PreparedTextResult::Kind::Converted) return;
                WriteOutcome outcome;
                std::wstring temp = newTempSibling(jobs[index].path);
                if (temp.empty()) {
                    outcome.kind = WriteOutcome::Kind::TempNameError;
                } else if (!writeFileBytes(temp, jobs[index].result.utf8)) {
                    outcome.kind = WriteOutcome::Kind::WriteError;
                    outcome.errorCode = GetLastError();
                } else if (!replaceFilePreservingMetadata(temp, jobs[index].path)) {
                    outcome.kind = WriteOutcome::Kind::ReplaceError;
                    outcome.errorCode = GetLastError();
                    DeleteFileW(temp.c_str());
                } else {
                    outcome.kind = WriteOutcome::Kind::Ok;
                }
                outcomes[index] = outcome;
            };
            if (!opt_.dryRun) {
                const size_t writeThreadCount = std::min<size_t>(workers, jobs.size());
                if (writeThreadCount > 1) {
                    std::vector<std::thread> writers;
                    std::atomic<size_t> nextWrite{0};
                    auto consumeWrite = [&]() {
                        for (;;) {
                            size_t index = nextWrite.fetch_add(1);
                            if (index >= jobs.size()) break;
                            writeJob(index);
                        }
                    };
                    try {
                        for (size_t i = 1; i < writeThreadCount; ++i) writers.emplace_back(consumeWrite);
                    } catch (...) {
                        // Thread creation failure is non-fatal; finish all
                        // queued writes on the remaining threads and this one.
                    }
                    consumeWrite();
                    for (auto& t : writers) t.join();
                } else {
                    for (size_t i = 0; i < jobs.size(); ++i) writeJob(i);
                }
            }

            bool batchOk = true;
            for (size_t index = 0; index < jobs.size(); ++index) {
                const BatchJob& job = jobs[index];
                ++stats_.scanned;
                preparedPaths.insert(job.path);
                const PreparedTextResult& result = job.result;
                bool fileOk = true;
                if (result.kind == PreparedTextResult::Kind::Error) {
                    error(L"无法读取文件: " + job.display + L"（" +
                          formatWinError(result.errorCode) + L"）");
                    fileOk = false;
                } else if (result.kind == PreparedTextResult::Kind::TooLarge) {
                    ++stats_.skipped;
                    note(L"[跳过] " + job.display + L": 文件超过 64 MiB，未做内容转码");
                } else if (result.kind == PreparedTextResult::Kind::Converted) {
                    std::wstring desc = result.sourceLabel +
                                        (opt_.addUtf8Bom ? L" → UTF-8 BOM" : L" → UTF-8");
                    if (opt_.dryRun) {
                        action(L"[文本] " + job.display + L": " + desc);
                        ++stats_.textFixed;
                    } else {
                        const WriteOutcome& outcome = outcomes[index];
                        if (outcome.kind == WriteOutcome::Kind::TempNameError) {
                            error(L"无法为文本文件创建临时文件: " + job.display);
                            fileOk = false;
                        } else if (outcome.kind == WriteOutcome::Kind::WriteError) {
                            DWORD e = outcome.errorCode;
                            std::wstring message = L"无法在目标目录创建转码临时文件: " + job.display +
                                                   L"（" + formatWinError(e) + L"）";
                            if (e == ERROR_ACCESS_DENIED) {
                                message += L"\n提示: 目标目录不可写，或程序本身位于沙盒/受限目录（低完整性进程）。"
                                           L"请把整个 w2lfix 文件夹复制到普通目录后重试，或用 -o 指定可写输出目录。";
                            }
                            error(message);
                            fileOk = false;
                        } else if (outcome.kind == WriteOutcome::Kind::ReplaceError) {
                            error(L"无法替换文本文件（文件可能被占用或只读）: " + job.display +
                                  L"（" + formatWinError(outcome.errorCode) + L"）");
                            fileOk = false;
                        } else if (outcome.kind == WriteOutcome::Kind::Ok) {
                            action(L"[文本] " + job.display + L": " + desc);
                            ++stats_.textFixed;
                        } else {
                            error(L"内部错误: 文本文件写入未完成: " + job.display);
                            fileOk = false;
                        }
                    }
                }
                if (!fileOk) batchOk = false;
            }
            jobs.clear();
            bufferedBytes = 0;
            return batchOk;
        };

        // First pass: locate plain files throughout this subtree and convert
        // their content in memory. Archives are left for the sequenced pass.
        auto collect = [&](auto&& self, const std::wstring& d,
                           const std::wstring& disp) -> bool {
            std::vector<Entry> entries;
            DWORD e = enumerate(d, entries);
            if (e != ERROR_SUCCESS) {
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) return true;
                // The sequenced pass will report the directory error.
                return false;
            }
            bool collectedOk = true;
            for (const Entry& entry : entries) {
                if (entry.reparse) continue;
                std::wstring childDisplay = displayJoin(disp, entry.name);
                if (entry.directory) {
                    if (!self(self, entry.path, childDisplay)) collectedOk = false;
                    continue;
                }
                if (looksLikeArchive(entry.path)) continue;
                uint64_t bytes = 0;
                WIN32_FILE_ATTRIBUTE_DATA info{};
                if (GetFileAttributesExW(entry.path.c_str(), GetFileExInfoStandard, &info)) {
                    bytes = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
                }
                if (!jobs.empty() &&
                    (bufferedBytes + bytes > budget || jobs.size() >= kMaxBufferedFiles)) {
                    if (!commitBatch()) collectedOk = false;
                }
                jobs.push_back({entry.path, childDisplay, bytes, PreparedTextResult{}});
                bufferedBytes += bytes;
                if (bufferedBytes >= budget || jobs.size() >= kMaxBufferedFiles) {
                    if (!commitBatch()) collectedOk = false;
                }
            }
            return collectedOk;
        };
        if (!collect(collect, dir, display)) ok = false;
        if (!jobs.empty() && !commitBatch()) ok = false;
    }

    // Second pass: walk in the original sorted order for archives and name
    // repairs. Files already converted in memory are skipped here.
    auto finish = [&](auto&& self, std::wstring d, const std::wstring& disp,
                      bool doRenameSelf, bool isStaging, int dep) -> bool {
        std::vector<Entry> entries;
        DWORD e = enumerate(d, entries);
        if (e != ERROR_SUCCESS) {
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) {
                if (doRenameSelf && opt_.nameFix) return maybeRename(d, disp, true);
                return true;
            }
            error(L"无法列出目录: " + disp + L"（" + formatWinError(e) + L"）");
            return false;
        }
        bool finishOk = true;
        for (const Entry& entry : entries) {
            std::wstring childDisplay = displayJoin(disp, entry.name);
            if (entry.reparse) {
                if (isStaging) {
                    error(L"压缩包内包含符号链接或其他重解析点，拒绝处理: " + childDisplay);
                    finishOk = false;
                } else {
                    warning(L"跳过符号链接或联接点: " + childDisplay);
                    ++stats_.skipped;
                }
                continue;
            }
            if (entry.directory) {
                if (!self(self, entry.path, childDisplay, true, isStaging, dep)) finishOk = false;
            } else {
                std::wstring current = entry.path;
                auto prepared = preparedPaths.find(entry.path);
                if (prepared != preparedPaths.end()) {
                    preparedPaths.erase(prepared);
                } else {
                    if (!processFile(current, childDisplay, dep)) finishOk = false;
                }
                if (opt_.nameFix && !maybeRename(current, childDisplay, false)) finishOk = false;
            }
        }
        if (doRenameSelf && opt_.nameFix && !maybeRename(d, disp, true)) finishOk = false;
        return finishOk;
    };
    if (!finish(finish, dir, display, renameSelf, staging, depth)) ok = false;
    return ok;
}

bool Fixer::prepareOutput(const std::wstring& outRoot,
                          const std::vector<std::wstring>& inputs,
                          std::vector<std::wstring>& copiedPaths) {
    bool allOk = true;
    for (const auto& input : inputs) {
        std::wstring dest = joinPath(outRoot, baseName(input));
        DWORD a = GetFileAttributesW(input.c_str());
        bool ok = false;
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            ok = copyTree(input, dest);
        } else {
            ok = CopyFileW(input.c_str(), dest.c_str(), FALSE) != FALSE;
        }
        if (!ok) {
            error(L"复制到输出目录失败: " + dest + L"（" + formatWinError(GetLastError()) + L"）");
            removeTree(dest);
            allOk = false;
            continue;
        }
        copiedPaths.push_back(dest);
    }
    return allOk;
}

int Fixer::run(const std::vector<std::wstring>& rawInputs) {
    locateSevenZip();
    if (!ensureTempRoot()) {
        error(L"无法在系统临时目录下创建工作目录");
    }
    if (opt_.verbose) {
        note(L"[并发] 线程模式=" + std::wstring(threadModeName(opt_.threadMode)) +
             L"，工作线程=" + std::to_wstring(resolveWorkerCount(opt_)) +
             L"，内存写缓冲=" + std::to_wstring(opt_.bufferMemoryMb) + L" MiB");
    }

    std::vector<std::wstring> inputs;
    for (const auto& raw : rawInputs) {
        std::wstring p = toAbsolute(raw);
        DWORD a = GetFileAttributesW(p.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            error(L"路径不存在或无法访问: " + raw + L"（" + formatWinError(GetLastError()) + L"）");
            continue;
        }
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
            error(L"不处理符号链接或联接点，请直接指定其目标路径: " + raw);
            continue;
        }
        inputs.push_back(p);
    }

    std::vector<std::wstring> workItems;
    bool haveOutput = !opt_.outputDir.empty() && !opt_.dryRun;
    if (haveOutput && !inputs.empty()) {
        uint64_t outputErrorsBefore = stats_.errors;
        std::wstring outRoot = toAbsolute(opt_.outputDir);
        for (const auto& input : inputs) {
            if (isSameOrInside(outRoot, input) || isSameOrInside(input, outRoot)) {
                error(L"输出目录不能与输入路径相同，也不能位于输入路径内部（反之亦然）: " + opt_.outputDir);
                inputs.clear();
                break;
            }
        }
        if (!inputs.empty()) {
            DWORD oa = GetFileAttributesW(outRoot.c_str());
            if (oa != INVALID_FILE_ATTRIBUTES && !(oa & FILE_ATTRIBUTE_DIRECTORY)) {
                error(L"输出路径已存在但不是文件夹: " + opt_.outputDir);
                inputs.clear();
            } else if (oa == INVALID_FILE_ATTRIBUTES) {
                std::error_code ec;
                if (!std::filesystem::create_directories(std::filesystem::path(outRoot), ec) && ec) {
                    error(L"无法创建输出目录: " + opt_.outputDir + L"（" + bytesToWideLoose(ec.message()) + L"）");
                    inputs.clear();
                }
            }
        }
        if (!inputs.empty()) {
            for (size_t i = 0; i < inputs.size(); ++i) {
                std::wstring name = baseName(inputs[i]);
                if (name.empty()) {
                    error(L"无法把驱动器根目录复制到输出目录: " + inputs[i]);
                    continue;
                }
                std::wstring dest = joinPath(outRoot, name);
                if (pathExists(dest)) {
                    error(L"输出目录中已存在同名项目，请先清空或换一个输出目录: " + dest);
                    continue;
                }
                for (size_t j = 0; j < i; ++j) {
                    if (_wcsicmp(baseName(inputs[j]).c_str(), name.c_str()) == 0) {
                        error(L"多个输入在输出目录中会产生同名项目: " + name);
                        break;
                    }
                }
            }
            if (stats_.errors > outputErrorsBefore) inputs.clear();
        }
        if (!inputs.empty()) {
            prepareOutput(outRoot, inputs, workItems);
        }
    } else {
        workItems = inputs;
    }

    for (const auto& item : workItems) {
        DWORD a = GetFileAttributesW(item.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) continue;
        if (a & FILE_ATTRIBUTE_DIRECTORY) {
            processDirectory(item, item, true, 0, false);
        } else {
            std::wstring current = item;
            processFile(current, item, 0);
            if (opt_.nameFix) maybeRename(current, item, false);
        }
    }

    if (!opt_.quiet) {
        std::wstring prefix = opt_.dryRun ? L"预览完成（未修改任何文件）：" : L"完成：";
        if (stats_.errors > 0) {
            prefix = opt_.dryRun ? L"预览完成（有错误，未修改任何文件）：" : L"完成（有错误）：";
        }
        writeStdout(prefix + L"扫描 " + std::to_wstring(stats_.scanned) + L" 个文件，文本转码 " +
                    std::to_wstring(stats_.textFixed) + L" 个，名称修复 " +
                    std::to_wstring(stats_.namesFixed) + L" 个，压缩包重打包 " +
                    std::to_wstring(stats_.archivesRepacked) + L" 个，跳过 " +
                    std::to_wstring(stats_.skipped) + L" 个，错误 " +
                    std::to_wstring(stats_.errors) + L" 个。\n");
    }
    if (!tempRoot_.empty()) {
        removeTree(tempRoot_);
        tempRoot_.clear();
    }
    return stats_.errors == 0 ? 0 : 1;
}
