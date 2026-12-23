#pragma once

#include "encoding.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

enum class ThreadMode {
    Auto,
    Single,
    Fixed,
};

struct Options {
    bool dryRun = false;
    bool quiet = false;
    bool verbose = false;
    bool nameFix = true;
    bool allArchives = false;
    int maxDepth = 8;
    int archiveCodepage = 936;
    bool archiveCodepageExplicit = false;
    TextEncoding contentMode = TextEncoding::Auto;
    bool addUtf8Bom = true;
    std::wstring outputDir;
    std::wstring password;
    ThreadMode threadMode = ThreadMode::Auto;
    int workerThreads = 4;
    uint64_t bufferMemoryMb = 64;
};

struct Stats {
    uint64_t scanned = 0;
    uint64_t textFixed = 0;
    uint64_t namesFixed = 0;
    uint64_t archivesRepacked = 0;
    uint64_t skipped = 0;
    uint64_t errors = 0;
};

struct SevenZipResult {
    int exitCode = -1;
    std::string out;
    std::string err;
    bool launched = false;
};

struct ArchiveInfo {
    bool listed = false;
    std::wstring type;
    bool encrypted = false;
    bool aes = false;
    bool zipcrypto = false;
    unsigned codepage = 0;  // code page selected for listing/extraction (ZIP/TAR)
};

void writeStdout(const std::wstring& text);
void writeStderr(const std::wstring& text);

class Fixer {
public:
    Fixer(Options options, const std::wstring& exeDir);
    ~Fixer();

    // Returns a process exit code: 0 when all work succeeded, 1 if any error
    // was encountered.
    int run(const std::vector<std::wstring>& inputs);

private:
    Options opt_;
    Stats stats_;
    std::wstring exeDir_;
    std::wstring sevenZip_;
    std::wstring tempRoot_;
    std::atomic<uint64_t> counter_{0};

    bool ensureTempRoot();
    bool locateSevenZip();
    std::wstring newTempSubdir(const std::wstring& label);
    std::wstring newTempSibling(const std::wstring& target);

    void action(const std::wstring& message);
    void note(const std::wstring& message);
    void warning(const std::wstring& message);
    void error(const std::wstring& message);

    SevenZipResult runSevenZip(const std::vector<std::wstring>& args,
                               const std::wstring& cwd, bool listing);
    ArchiveInfo probeArchive(const std::wstring& path);
    bool looksLikeArchive(const std::wstring& path);
    bool processArchive(std::wstring& path, const std::wstring& display, int depth);
    bool processFile(std::wstring& path, const std::wstring& display, int depth);
    bool processDirectory(std::wstring dir, const std::wstring& display,
                          bool renameSelf, int depth, bool staging);
    bool fixFileContent(const std::wstring& path, const std::wstring& display);
    bool maybeRename(std::wstring& path, const std::wstring& display, bool isDir);

    bool replaceFilePreservingMetadata(const std::wstring& tempPath,
                                       const std::wstring& targetPath);
    bool copyTree(const std::wstring& src, const std::wstring& dst);
    bool prepareOutput(const std::wstring& outRoot,
                       const std::vector<std::wstring>& inputs,
                       std::vector<std::wstring>& copiedPaths);
};

namespace w2lfix_detail {
std::wstring quoteArg(const std::wstring& arg);
std::wstring readPasswordFile(const std::wstring& path, bool& ok, std::wstring& error);
}
