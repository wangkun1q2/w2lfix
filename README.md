# w2lfix 1.0.0（历史版本）

`w2lfix` 是一个 Windows x64 纯命令行 C++ 工具，用来批量修复文件从 Windows 传到 Linux 后出现的乱码：文件名、文本内容以及压缩包内的文件名和内容。

这是 **v1.0.0 的历史行为重建包**（以 v1.0.1 代码恢复 1.0.0 的默认行为和选项后重新编译）。它和 v1.0.1 的核心区别：

- v1.0.0 **默认把文本统一输出为无 BOM 的 UTF-8**。转换 GBK/GB18030、Big5、Shift_JIS、EUC-KR 等旧编码或带 BOM 的 UTF-16/UTF-32 时，结果都不写 UTF-8 BOM；已有的 UTF-8 BOM 会被移除，无 BOM 的合法 UTF-8 保持不变。
- v1.0.0 没有 `--bom` / `--no-bom` 选项。
- Windows 记事本、Windows PowerShell 5.1 的 `Get-Content` 等默认可能按系统 ANSI（如 GBK）打开无 BOM 的 UTF-8，从而仍显示乱码。若希望 Windows 默认读取为 UTF-8，请用 [v1.0.1](https://github.com/wangkun1q2/w2lfix/releases/tag/v1.0.1)。
- Linux 终端、现代编辑器等原生按 UTF-8 读取的工具可以直接查看 v1.0.0 的无 BOM 输出。

## 用法

```text
w2lfix.exe [选项] <文件或文件夹> [更多路径...]
```

先进入解压后的 `winlinux-fix` 目录：

```powershell
# 只预览，不改任何文件
.\w2lfix.exe -n "D:\接收\资料"

# 原地修复一个文件或整个文件夹
.\w2lfix.exe "D:\接收\资料"

# 输出到新目录，保留原件
.\w2lfix.exe -o "D:\已修复" "D:\接收\资料"

# 压缩包密码
.\w2lfix.exe -p "密码" "D:\接收\加密包.zip"
```

运行只需要同目录的 `w2lfix.exe`、`7z.exe`、`7z.dll`。源码位于 `src\`，构建脚本为 `build.ps1`。

## 选项

```text
-p, --password <密码>       压缩包密码（修复后保留可保留的加密）
    --password-file <文件>  从文本文件第一行读取密码
-n, --dry-run               只预览
-o, --output <目录>         复制到新目录处理，原文件不动
    --content <编码>        auto（默认）、gb18030、big5、shift_jis、euc-kr、cp1252、off
    --no-content            不转文本内容
    --no-name-fix           不修文件名
    --all-archives          把 .docx/.xlsx/.jar 等 ZIP 文档也当压缩包
    --archive-codepage <n>  旧 ZIP/TAR 文件名代码页，默认 936；0=自动
    --max-depth <n>         最大嵌套深度，默认 8
-q, --quiet                 只显示错误
-v, --verbose               更多诊断信息
-h, --help                  帮助
-V, --version               版本
```

## 功能

- **文件名**：修复 UTF-8 被误读为 CP1252/GBK、GBK 被误读为 CP1252 等乱码，并做 NFC 规范化；冲突时添加后缀。
- **内容**：根据字节内容识别文本并转换，不依赖扩展名；二进制文件保持逐字节不变。
- **压缩包**：递归解压、修复、重新打包；支持 ZIP、7Z、TAR、TAR.GZ、TAR.BZ2、TAR.XZ、单文件 GZ/BZ2/XZ 及 7-Zip 可读格式；不可原样重打包的格式转为 ZIP。ZIP/7z 的加密可保留。
- **安全**：默认原地处理；建议先 `-n` 预览，或用 `-o` 保留一份原件。

源码使用 C++17 与 Win32 API，压缩包处理由同目录的 7-Zip 26.00 完成（许可见 `7-Zip-License.txt`）。
