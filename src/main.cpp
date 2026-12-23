#define NOMINMAX
#include <windows.h>

#include "fixer.h"

#include <cerrno>
#include <cwchar>
#include <sstream>
#include <string>
#include <vector>

namespace {

const wchar_t* kVersionText = L"w2lfix 1.1.1\n";

bool isLowIntegrityProcess() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD needed = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &needed);
    bool low = false;
    if (needed > 0) {
        std::vector<unsigned char> buffer(needed);
        if (GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), needed, &needed)) {
            auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data());
            if (label->Label.Sid) {
                DWORD count = *GetSidSubAuthorityCount(label->Label.Sid);
                if (count > 0) {
                    DWORD rid = *GetSidSubAuthority(label->Label.Sid, count - 1);
                    low = rid < SECURITY_MANDATORY_MEDIUM_RID;
                }
            }
        }
    }
    CloseHandle(token);
    return low;
}

const wchar_t* kHelpText = LR"HELP(w2lfix 1.1.1 — Windows → Linux 文件名与文本乱码修复工具

用法:
  w2lfix [选项] <文件或文件夹> [更多路径...]
  w2lfix -help                 显示本帮助与全部选项

长选项也接受单横线写法：-threads 8 等价于 --threads 8，-help 等价于 --help。

常用选项:
  -p, --password <密码>       压缩包密码（有密码时会保留可保留的加密）
      --password-file <文件>  从文本文件第一行读取密码（默认按 UTF-8 解析）
  -n, --dry-run               只预览，不修改任何文件（与 -o 同用时只预览原位置）
  -o, --output <目录>         复制到新目录后处理，原文件不动；输出目录不能与输入重叠
      --content <编码>        文本转码: auto（默认）、gb18030、big5、shift_jis、
                              euc-kr、cp1252、off
      --no-content            不转文本内容（只修文件名和压缩包）
      --bom                   输出 UTF-8 时写入 BOM（默认；Windows 自动识别）
      --no-bom                输出 UTF-8 时不写 BOM（适合只给 Linux 工具读取的文本）
      --no-name-fix           不修文件名，也不做 Unicode NFC 规范化
      --all-archives          把 ZIP 结构的文档也当压缩包（如 .docx/.xlsx/.jar）
      --archive-codepage <n>  旧压缩包/旧 ZIP 文件名的代码页，默认 936；0=自动
      --max-depth <n>         最大压缩包嵌套深度，默认 8；0=不解压
      --thread-mode <模式>    线程模式: auto（默认，自动）、single（单线程）、
                              fixed（使用固定数量的工作线程）
      --threads <n|auto>      并发工作线程数: n=1 单线程；n=2..64 固定线程数；
                              auto 自动。等价于设置线程模式并调整数量
      --buffer-memory-mb <n>  小文件文本的内存写缓冲预算，默认 64 MiB（1..65536）
                              （别名 --memory-limit-mb）
      --config <文件>         使用指定配置文件；未指定时自动读取程序目录的
                              w2lfix.conf（UTF-8，key = value，# 或 ; 为注释）
  -q, --quiet                 不显示处理明细与汇总，只显示错误
  -v, --verbose               显示更多诊断信息
  -h, --help                  显示本帮助；-help 也可用
  -V, --version               显示版本

默认行为:
  文本: 无 BOM 的 GB18030/GBK、Big5、Shift_JIS、EUC-KR 文本在可严格往返时
        转为 UTF-8；UTF-16/32 带 BOM 的文本也转为 UTF-8。默认给文本加
        UTF-8 BOM，让 Windows 记事本和旧版 PowerShell 自动按 UTF-8 读取，
        无需手动选编码；已有 BOM 的合法 UTF-8 文本不再改写。二进制文件
        （含 NUL 等控制字节）保持逐字节不变。--no-bom 可关闭 BOM。
        安全第一：识别不准时不会乱猜。可用 --content 强制指定源编码。
  文件名: 修复 UTF-8 被误读为 CP1252/GBK、GBK 被误读为 CP1252 等典型乱码，
        并做 Unicode NFC 规范化；正常名字不被改动，冲突时加 " (fixed)"。
  压缩包: 自动识别 ZIP/7Z/RAR/TAR/GZ/BZ2/XZ 等；解压 → 递归处理 → 重压。
        ZIP 重压时写入 UTF-8 文件名标志；加密 ZIP/7Z 保留加密。
        RAR 等无法原样重压的格式转成 ZIP（加密包输出 AES-256 ZIP），原压缩包删除。
        旧 ZIP/旧 7Z 中的非 UTF-8 文件名用 --archive-codepage 解码（默认 936）。
        超深嵌套、分卷/多文件型及无法识别的压缩包会报错且不改动。
        Office 等 ZIP 结构文档默认不进入内部，--all-archives 可开启。
  安全: 默认原地处理；建议先 -n 预览，或用 -o 输出到新目录保留原件。
  并发/缓冲: 默认按 CPU 自动选工作线程。普通文本文件先并行完成读取、识别和
       转码并暂存在内存中，一批累计到缓冲预算或达到 4096 个文件后，再由
       线程池并行写回各自独立的临时文件并原子替换。改名、解压/重打包、
       日志与统计仍在主线程按原顺序进行，避免冲突。
        预算只约束这一批文本数据，文件路径与统计等簿记另有少量开销。
        配置文件支持 thread_mode、worker_threads、buffer_memory_mb；
        命令行选项覆盖配置文件。--threads 和 --thread-mode 以最后出现者为准。

依赖:
  处理压缩包需要 7z.exe 和 7z.dll。程序会在自身目录、PATH、已安装的
  7-Zip（Program Files）中查找，也可用环境变量 W2LFIX_7Z 指定 7z.exe。

退出码:
  0 成功；1 有错误或部分失败；2 命令行用法错误。

示例:
  w2lfix -n -p "mima" "D:\接收\资料"
  w2lfix --content gb18030 -o "D:\修复后" old.zip
  w2lfix --password-file pwd.txt "D:\下载\a.rar"
)HELP";

std::wstring lowerAscii(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

bool isLongOptionName(const std::wstring& name) {
    static const wchar_t* const kNames[] = {
        L"help", L"version", L"dry-run", L"quiet", L"verbose", L"no-name-fix",
        L"all-archives", L"no-content", L"bom", L"no-bom", L"content",
        L"password", L"password-file", L"output", L"archive-codepage", L"max-depth",
        L"config", L"thread-mode", L"threads", L"buffer-memory-mb", L"memory-limit-mb"
    };
    for (const wchar_t* candidate : kNames) {
        if (name == candidate) return true;
    }
    return false;
}

// Long options normally use "--name", but accept "-name" as well.  A single-
// dash argument that is not a known long option still falls through to the
// traditional short-option cluster (for example "-nq" or "-oDIR").
std::wstring normalizeSingleDashLongOption(const std::wstring& raw) {
    if (raw.size() <= 2 || raw[0] != L'-' || raw[1] == L'-') return raw;
    size_t eq = raw.find(L'=');
    std::wstring bare = raw.substr(1, eq == std::wstring::npos ? std::wstring::npos : eq - 1);
    return isLongOptionName(bare) ? L"-" + raw : raw;
}

bool parseEncoding(const std::wstring& raw, TextEncoding& result) {
    std::wstring v = lowerAscii(raw);
    if (v == L"auto" || v == L"自动") result = TextEncoding::Auto;
    else if (v == L"off" || v == L"none" || v == L"disable" || v == L"关闭")
        result = TextEncoding::Off;
    else if (v == L"gb18030" || v == L"gbk" || v == L"gb2312" || v == L"cp936")
        result = TextEncoding::GB18030;
    else if (v == L"big5" || v == L"cp950") result = TextEncoding::Big5;
    else if (v == L"shift_jis" || v == L"shift-jis" || v == L"sjis" || v == L"cp932")
        result = TextEncoding::ShiftJIS;
    else if (v == L"euc-kr" || v == L"euc_kr" || v == L"euckr" || v == L"cp949")
        result = TextEncoding::EUCKR;
    else if (v == L"cp1252" || v == L"windows-1252" || v == L"win1252")
        result = TextEncoding::CP1252;
    else
        return false;
    return true;
}

bool parseNumber(const std::wstring& s, int low, int high, int& out) {
    if (s.empty()) return false;
    errno = 0;
    wchar_t* end = nullptr;
    long long v = wcstoll(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != L'\0') return false;
    if (v < low || v > high) return false;
    out = static_cast<int>(v);
    return true;
}

bool parseThreadMode(const std::wstring& raw, ThreadMode& mode) {
    std::wstring v = lowerAscii(raw);
    if (v == L"auto" || v == L"自动") {
        mode = ThreadMode::Auto;
    } else if (v == L"single" || v == L"serial" || v == L"单线程") {
        mode = ThreadMode::Single;
    } else if (v == L"fixed" || v == L"固定") {
        mode = ThreadMode::Fixed;
    } else {
        return false;
    }
    return true;
}

std::wstring trimConfigSpace(const std::wstring& s) {
    size_t first = 0;
    while (first < s.size() && (s[first] == L' ' || s[first] == L'\t' ||
                                s[first] == L'\r' || s[first] == L'\n'))
        ++first;
    size_t last = s.size();
    while (last > first && (s[last - 1] == L' ' || s[last - 1] == L'\t' ||
                            s[last - 1] == L'\r' || s[last - 1] == L'\n'))
        --last;
    return s.substr(first, last - first);
}

std::wstring winErrorShort(DWORD e) {
    wchar_t* buffer = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring s;
    if (n && buffer) {
        s.assign(buffer, n);
        LocalFree(buffer);
    }
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ')) s.pop_back();
    if (s.empty()) s = L"Windows 错误";
    return s + L" (" + std::to_wstring(e) + L")";
}

bool loadConfigFile(const std::wstring& path, Options& opt, std::wstring& error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = L"无法读取配置文件: " + path + L"（" + winErrorShort(GetLastError()) + L"）";
        return false;
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0) {
        CloseHandle(h);
        error = L"无法获取配置文件大小: " + path;
        return false;
    }
    if (li.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        error = L"配置文件过大（最大 1 MiB）: " + path;
        return false;
    }
    std::string data(static_cast<size_t>(li.QuadPart), '\0');
    size_t done = 0;
    while (done < data.size()) {
        DWORD want = static_cast<DWORD>(data.size() - done);
        DWORD got = 0;
        if (!ReadFile(h, &data[done], want, &got, nullptr)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            error = L"读取配置文件失败: " + path + L"（" + winErrorShort(e) + L"）";
            return false;
        }
        if (got == 0) break;
        done += got;
    }
    CloseHandle(h);
    data.resize(done);

    std::wstring text;
    if (data.size() >= 2 && static_cast<unsigned char>(data[0]) == 0xFF &&
        static_cast<unsigned char>(data[1]) == 0xFE) {
        if ((data.size() - 2) % 2 != 0) {
            error = L"配置文件不是有效的 UTF-16 LE 文本: " + path;
            return false;
        }
        int n = MultiByteToWideChar(1200, MB_ERR_INVALID_CHARS, data.data() + 2,
                                    static_cast<int>(data.size() - 2), nullptr, 0);
        if (n <= 0) {
            error = L"配置文件不是有效的 UTF-16 LE 文本: " + path;
            return false;
        }
        text.resize(static_cast<size_t>(n));
        MultiByteToWideChar(1200, MB_ERR_INVALID_CHARS, data.data() + 2,
                            static_cast<int>(data.size() - 2), &text[0], n);
    } else {
        size_t off = 0;
        if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF &&
            static_cast<unsigned char>(data[1]) == 0xBB &&
            static_cast<unsigned char>(data[2]) == 0xBF)
            off = 3;
        if (!decodeCodePageStrict(data.substr(off), CP_UTF8, text)) {
            error = L"配置文件不是有效的 UTF-8 文本: " + path;
            return false;
        }
    }
    for (wchar_t& c : text) {
        if (c == L'\r') c = L'\n';
    }
    std::wstringstream stream(text);
    std::wstring line;
    int lineNo = 0;
    while (std::getline(stream, line)) {
        ++lineNo;
        size_t comment = line.find_first_of(L"#;");
        if (comment != std::wstring::npos) line.resize(comment);
        line = trimConfigSpace(line);
        if (line.empty()) continue;
        if (line.front() == L'[' && line.back() == L']') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) {
            error = L"配置文件第 " + std::to_wstring(lineNo) + L" 行缺少 '=': " + path;
            return false;
        }
        std::wstring key = lowerAscii(trimConfigSpace(line.substr(0, eq)));
        std::wstring value = trimConfigSpace(line.substr(eq + 1));
        if (value.size() >= 2 &&
            ((value.front() == L'"' && value.back() == L'"') ||
             (value.front() == L'\'' && value.back() == L'\''))) {
            value = value.substr(1, value.size() - 2);
        }
        if (key == L"thread_mode" || key == L"thread-mode") {
            if (!parseThreadMode(value, opt.threadMode)) {
                error = L"配置文件第 " + std::to_wstring(lineNo) +
                        L" 行 thread_mode 无效（可选 auto、single、fixed）: " + path;
                return false;
            }
        } else if (key == L"worker_threads" || key == L"threads") {
            int number = 0;
            if (!parseNumber(value, 1, 64, number)) {
                error = L"配置文件第 " + std::to_wstring(lineNo) +
                        L" 行 worker_threads 需要 1 到 64 的整数: " + path;
                return false;
            }
            opt.workerThreads = number;
        } else if (key == L"buffer_memory_mb" || key == L"buffer-memory-mb" ||
                   key == L"memory_limit_mb") {
            int number = 0;
            if (!parseNumber(value, 1, 65536, number)) {
                error = L"配置文件第 " + std::to_wstring(lineNo) +
                        L" 行 buffer_memory_mb 需要 1 到 65536 的整数: " + path;
                return false;
            }
            opt.bufferMemoryMb = static_cast<uint64_t>(number);
        } else {
            error = L"配置文件第 " + std::to_wstring(lineNo) + L" 行未知配置项 '" +
                    key + L"': " + path;
            return false;
        }
    }
    return true;
}

bool readPasswordFileImpl(const std::wstring& path, std::wstring& password, std::wstring& error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        error = L"无法读取密码文件: " + path + L"（" + winErrorShort(e) + L"）";
        return false;
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0) {
        CloseHandle(h);
        error = L"无法获取密码文件大小: " + path;
        return false;
    }
    if (li.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        error = L"密码文件过大（最大 1 MiB）: " + path;
        return false;
    }
    std::string data(static_cast<size_t>(li.QuadPart), '\0');
    size_t done = 0;
    while (done < data.size()) {
        DWORD want = static_cast<DWORD>(data.size() - done);
        DWORD got = 0;
        if (!ReadFile(h, &data[done], want, &got, nullptr)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            error = L"读取密码文件失败: " + path + L"（" + winErrorShort(e) + L"）";
            return false;
        }
        if (got == 0) break;
        done += got;
    }
    CloseHandle(h);
    data.resize(done);

    std::wstring text;
    if (data.size() >= 2 && static_cast<unsigned char>(data[0]) == 0xFF &&
        static_cast<unsigned char>(data[1]) == 0xFE) {
        if ((data.size() - 2) % 2 != 0) {
            error = L"密码文件不是有效的 UTF-16 LE 文本: " + path;
            return false;
        }
        int n = MultiByteToWideChar(1200, MB_ERR_INVALID_CHARS, data.data() + 2,
                                    static_cast<int>(data.size() - 2), nullptr, 0);
        if (n <= 0) {
            error = L"密码文件不是有效的 UTF-16 LE 文本: " + path;
            return false;
        }
        text.resize(static_cast<size_t>(n));
        MultiByteToWideChar(1200, MB_ERR_INVALID_CHARS, data.data() + 2,
                            static_cast<int>(data.size() - 2), &text[0], n);
    } else {
        size_t off = 0;
        if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF &&
            static_cast<unsigned char>(data[1]) == 0xBB &&
            static_cast<unsigned char>(data[2]) == 0xBF)
            off = 3;
        std::string body = data.substr(off);
        if (!decodeCodePageStrict(body, CP_UTF8, text)) {
            text.clear();
            if (!body.empty()) {
                int n = MultiByteToWideChar(CP_ACP, 0, body.data(), static_cast<int>(body.size()),
                                            nullptr, 0);
                if (n > 0) {
                    text.resize(static_cast<size_t>(n));
                    MultiByteToWideChar(CP_ACP, 0, body.data(), static_cast<int>(body.size()),
                                        &text[0], n);
                }
            }
        }
    }
    size_t lineEnd = text.find_first_of(L"\r\n");
    if (lineEnd != std::wstring::npos) text.resize(lineEnd);
    if (text.empty()) {
        error = L"密码文件第一行为空: " + path;
        return false;
    }
    password = text;
    return true;
}

} // namespace

namespace w2lfix_detail {
std::wstring readPasswordFile(const std::wstring& path, bool& ok, std::wstring& error) {
    std::wstring password;
    ok = readPasswordFileImpl(path, password, error);
    return password;
}
} // namespace w2lfix_detail

int wmain(int argc, wchar_t** argv) {
    Options opt;
    std::vector<std::wstring> paths;
    std::wstring passwordFile;
    bool passwordSet = false;
    bool passwordFileSet = false;
    bool help = false;
    bool version = false;
    bool endOptions = false;
    std::wstring parseError;

    std::wstring exeDir = L".";
    std::vector<wchar_t> modulePath(32768);
    DWORD moduleLength = GetModuleFileNameW(nullptr, modulePath.data(),
                                            static_cast<DWORD>(modulePath.size()));
    if (moduleLength > 0 && moduleLength < modulePath.size()) {
        std::wstring full(modulePath.data(), moduleLength);
        size_t slash = full.find_last_of(L"\\/");
        if (slash != std::wstring::npos) exeDir = full.substr(0, slash);
    }

    // Locate the configuration before parsing normal options so that command
    // line flags can override it regardless of their relative order.
    std::wstring configPath;
    bool configExplicit = false;
    auto longOptionConsumesNext = [](const std::wstring& name) {
        return name == L"--content" || name == L"--password" ||
               name == L"--password-file" || name == L"--output" ||
               name == L"--archive-codepage" || name == L"--max-depth" ||
               name == L"--thread-mode" || name == L"--threads" ||
               name == L"--buffer-memory-mb" || name == L"--memory-limit-mb" ||
               name == L"--config";
    };
    for (int i = 1; i < argc;) {
        std::wstring arg = normalizeSingleDashLongOption(argv[i]);
        if (arg == L"--") break;
        if (arg.size() > 2 && arg[0] == L'-' && arg[1] == L'-') {
            size_t eq = arg.find(L'=');
            std::wstring name = (eq == std::wstring::npos) ? arg : arg.substr(0, eq);
            if (name == L"--config") {
                if (eq == std::wstring::npos) {
                    if (i + 1 >= argc) {
                        parseError = L"选项 --config 需要一个参数";
                        break;
                    }
                    configPath = argv[i + 1];
                    i += 2;
                } else {
                    configPath = arg.substr(eq + 1);
                    ++i;
                }
                if (configPath.empty()) {
                    parseError = L"--config 的路径不能为空";
                    break;
                }
                configExplicit = true;
                continue;
            }
            if (eq == std::wstring::npos && longOptionConsumesNext(name)) ++i;
            ++i;
            continue;
        }
        if (arg.size() > 1 && arg[0] == L'-') {
            bool consumesNext = false;
            for (size_t pos = 1; pos < arg.size(); ++pos) {
                wchar_t c = arg[pos];
                if (c == L'p' || c == L'o') {
                    if (pos + 1 >= arg.size()) consumesNext = true;
                    break;
                }
                if (c != L'h' && c != L'V' && c != L'n' && c != L'q' && c != L'v') break;
            }
            if (consumesNext && i + 1 < argc) ++i;
        }
        ++i;
    }
    if (parseError.empty()) {
        bool shouldLoad = configExplicit;
        std::wstring actualConfig = configPath;
        if (!configExplicit) {
            actualConfig = exeDir;
            if (!actualConfig.empty() && actualConfig.back() != L'\\' &&
                actualConfig.back() != L'/')
                actualConfig += L"\\";
            actualConfig += L"w2lfix.conf";
            shouldLoad = GetFileAttributesW(actualConfig.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
        if (shouldLoad) {
            DWORD configAttrs = GetFileAttributesW(actualConfig.c_str());
            if (configAttrs == INVALID_FILE_ATTRIBUTES) {
                parseError = L"配置文件不存在或无法访问: " + actualConfig + L"（" +
                             winErrorShort(GetLastError()) + L"）";
            } else if (!loadConfigFile(actualConfig, opt, parseError)) {
                // loadConfigFile already filled parseError.
            }
        }
    }

    auto needValue = [&](const std::wstring& optName, int& i, const wchar_t* arg,
                         bool hasInline, const std::wstring& inlineValue, std::wstring& value) -> bool {
        (void)arg;
        if (hasInline) {
            value = inlineValue;
            return true;
        }
        if (i + 1 < argc) {
            value = argv[++i];
            return true;
        }
        parseError = L"选项 " + optName + L" 需要一个参数";
        return false;
    };

    for (int i = 1; i < argc && parseError.empty(); ++i) {
        std::wstring arg = argv[i];
        if (!endOptions) arg = normalizeSingleDashLongOption(arg);
        if (!endOptions && arg == L"--") {
            endOptions = true;
            continue;
        }
        if (!endOptions && arg.size() > 2 && arg[0] == L'-' && arg[1] == L'-') {
            size_t eq = arg.find(L'=');
            std::wstring name = (eq == std::wstring::npos) ? arg : arg.substr(0, eq);
            bool inlineVal = eq != std::wstring::npos;
            std::wstring value = inlineVal ? arg.substr(eq + 1) : L"";
            auto noValue = [&]() -> bool {
                if (inlineVal) {
                    parseError = L"选项 " + name + L" 不接受参数";
                    return false;
                }
                return true;
            };
            if (name == L"--help") {
                if (noValue()) help = true;
            } else if (name == L"--version") {
                if (noValue()) version = true;
            } else if (name == L"--dry-run") {
                if (noValue()) opt.dryRun = true;
            } else if (name == L"--quiet") {
                if (noValue()) opt.quiet = true;
            } else if (name == L"--verbose") {
                if (noValue()) opt.verbose = true;
            } else if (name == L"--no-name-fix") {
                if (noValue()) opt.nameFix = false;
            } else if (name == L"--all-archives") {
                if (noValue()) opt.allArchives = true;
            } else if (name == L"--no-content") {
                if (noValue()) opt.contentMode = TextEncoding::Off;
            } else if (name == L"--bom") {
                if (noValue()) opt.addUtf8Bom = true;
            } else if (name == L"--no-bom") {
                if (noValue()) opt.addUtf8Bom = false;
            } else if (name == L"--content") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (!parseEncoding(v, opt.contentMode)) {
                    parseError = L"未知的文本编码 '" + v + L"'（可选 auto、gb18030、big5、shift_jis、euc-kr、cp1252、off）";
                }
            } else if (name == L"--password") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (v.empty()) {
                    parseError = L"密码不能为空";
                } else {
                    opt.password = v;
                    passwordSet = true;
                }
            } else if (name == L"--password-file") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (v.empty()) {
                    parseError = L"--password-file 的路径不能为空";
                } else {
                    passwordFile = v;
                    passwordFileSet = true;
                }
            } else if (name == L"--output") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (v.empty()) parseError = L"--output 的路径不能为空";
                else opt.outputDir = v;
            } else if (name == L"--archive-codepage") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                int number = 0;
                if (!parseNumber(v, 0, 65535, number)) {
                    parseError = L"--archive-codepage 需要一个 0 到 65535 的整数";
                } else {
                    opt.archiveCodepage = number;
                    opt.archiveCodepageExplicit = true;
                }
            } else if (name == L"--max-depth") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                int number = 0;
                if (!parseNumber(v, 0, 64, number)) {
                    parseError = L"--max-depth 需要一个 0 到 64 的整数";
                } else {
                    opt.maxDepth = number;
                }
            } else if (name == L"--config") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (v.empty()) parseError = L"--config 的路径不能为空";
            } else if (name == L"--thread-mode") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                if (!parseThreadMode(v, opt.threadMode)) {
                    parseError = L"未知的线程模式 '" + v + L"'（可选 auto、single、fixed）";
                }
            } else if (name == L"--threads") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                std::wstring mode = lowerAscii(v);
                if (mode == L"auto" || v == L"自动" || v == L"0") {
                    opt.threadMode = ThreadMode::Auto;
                } else if (v == L"1") {
                    opt.threadMode = ThreadMode::Single;
                    opt.workerThreads = 1;
                } else {
                    int number = 0;
                    if (!parseNumber(v, 1, 64, number)) {
                        parseError = L"--threads 需要 auto 或 1 到 64 的整数";
                    } else {
                        opt.threadMode = ThreadMode::Fixed;
                        opt.workerThreads = number;
                    }
                }
            } else if (name == L"--buffer-memory-mb" || name == L"--memory-limit-mb") {
                std::wstring v;
                if (!needValue(name, i, argv[i], inlineVal, value, v)) break;
                int number = 0;
                if (!parseNumber(v, 1, 65536, number)) {
                    parseError = name + L" 需要 1 到 65536 的整数（MiB）";
                } else {
                    opt.bufferMemoryMb = static_cast<uint64_t>(number);
                }
            } else {
                parseError = L"未知选项: " + name;
            }
            continue;
        }
        if (!endOptions && arg.size() > 1 && arg[0] == L'-') {
            for (size_t pos = 1; pos < arg.size() && parseError.empty(); ++pos) {
                wchar_t c = arg[pos];
                auto shortValue = [&](const wchar_t* optName, std::wstring& value) -> bool {
                    if (pos + 1 < arg.size()) {
                        value = arg.substr(pos + 1);
                        pos = arg.size();
                        return true;
                    }
                    if (i + 1 < argc) {
                        value = argv[++i];
                        pos = arg.size();
                        return true;
                    }
                    parseError = std::wstring(L"选项 ") + optName + L" 需要一个参数";
                    return false;
                };
                if (c == L'h') {
                    help = true;
                } else if (c == L'V') {
                    version = true;
                } else if (c == L'n') {
                    opt.dryRun = true;
                } else if (c == L'q') {
                    opt.quiet = true;
                } else if (c == L'v') {
                    opt.verbose = true;
                } else if (c == L'p') {
                    std::wstring v;
                    if (!shortValue(L"-p", v)) break;
                    if (v.empty()) parseError = L"密码不能为空";
                    else {
                        opt.password = v;
                        passwordSet = true;
                    }
                } else if (c == L'o') {
                    std::wstring v;
                    if (!shortValue(L"-o", v)) break;
                    if (v.empty()) parseError = L"-o 的路径不能为空";
                    else opt.outputDir = v;
                } else {
                    parseError = std::wstring(L"未知选项: -") + c;
                    break;
                }
            }
            continue;
        }
        paths.push_back(arg);
    }

    if (help) {
        writeStdout(kHelpText);
        return 0;
    }
    if (version) {
        writeStdout(kVersionText);
        return 0;
    }
    if (!parseError.empty()) {
        writeStderr(L"[错误] " + parseError + L"\n使用 --help 查看用法。\n");
        return 2;
    }
    if (passwordSet && passwordFileSet) {
        writeStderr(L"[错误] --password 与 --password-file 只能使用一个。\n");
        return 2;
    }
    if (passwordFileSet) {
        bool ok = false;
        std::wstring error;
        opt.password = w2lfix_detail::readPasswordFile(passwordFile, ok, error);
        if (!ok) {
            writeStderr(L"[错误] " + error + L"\n");
            return 2;
        }
    }
    if (paths.empty()) {
        writeStderr(L"[错误] 请至少指定一个文件或文件夹路径。\n使用 --help 查看用法。\n");
        return 2;
    }

    if (!opt.quiet && isLowIntegrityProcess()) {
        writeStderr(L"[提示] w2lfix.exe 正以低完整性级别运行，通常是因为它直接位于沙盒或受限目录。\n"
                    L"       写入桌面、文档等普通目录可能被 Windows 拒绝（错误 5）。\n"
                    L"       请把整个 w2lfix 文件夹复制到普通目录后重试，或用 -o 指定可写输出目录。\n");
    }

    Fixer fixer(opt, exeDir);
    return fixer.run(paths);
}
