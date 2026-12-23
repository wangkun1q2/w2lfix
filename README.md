# w2lfix 1.1.1

`w2lfix` 是一个 Windows x64 纯命令行 C++ 工具，用来批量修复文件从 Windows 传到 Linux 后出现的各种乱码：

- **文件名乱码**：如 `æµ‹è¯•.txt` → `测试.txt`、`ÖÐÎÄ.txt` → `中文.txt`、`娴嬭瘯.txt` → `测试.txt`，并做 Unicode NFC 规范化。
- **文件内容乱码**：不依赖扩展名，扫描每个文件的内容，把 GBK/GB18030、Big5、Shift_JIS、EUC-KR 等旧编码文本转为 UTF-8，并把无 BOM 的 UTF-8、带 BOM 的 UTF-16/UTF-32 统一输出为**带 BOM 的 UTF-8**。Windows 记事本、Windows PowerShell 5.1 等会据此自动识别为 UTF-8，无需手动选编码。
- **压缩包乱码**：自动递归解压 → 修复内部文件名和内容 → 重新打包；覆盖 ZIP、7Z、TAR、TAR.GZ、TAR.BZ2、TAR.XZ、单文件 GZ/BZ2/XZ，以及 7-Zip 能读取的更多格式（如 RAR、WIM、CAB 等）。
- **加密压缩包**：可用 `-p` / `--password` 或 `--password-file` 传入密码；修复后保留 ZIP/7z 的加密。
- **不改坏二进制**：自动模式下，二进制文件（图片、程序、数据库等）按字节保持原样。
- **多线程与内存写缓冲**：默认按 CPU 自动并行读取、识别、转码并写回独立的小文本文件；一批小文件先放在内存中，累计到预算或 4096 个文件后再统一写回。线程模式、工作线程数和内存预算可通过 `w2lfix.conf` 或命令行调整。

> 默认**原地修复**。第一次使用建议加 `-n` 预览，或用 `-o` 输出到新目录、保留原文件。
>
> **默认写 UTF-8 BOM**：Windows 记事本、Windows PowerShell 5.1 的 `Get-Content` 等默认读取方式会自动识别 UTF-8，不会再按 GBK 显示成乱码。只给 Linux 脚本/工具读取且不能接受 BOM 时，才需要加 `--no-bom`。

## 发布版本与下载

| 版本 | Release 页面 | 默认文本输出 | 说明 |
| --- | --- | --- | --- |
| **v1.1.1（当前版本）** | [GitHub Release v1.1.1](https://github.com/wangkun1q2/w2lfix/releases/tag/v1.1.1) | 带 UTF-8 BOM | 在 v1.1.0 基础上让 `-help`、`-threads` 等长选项支持单横线写法；自动测试 10 组 |
| v1.1.0 | [GitHub Release v1.1.0](https://github.com/wangkun1q2/w2lfix/releases/tag/v1.1.0) | 带 UTF-8 BOM | 新增多线程、内存写缓冲和 `w2lfix.conf` 配置 |
| v1.0.1 | [GitHub Release v1.0.1](https://github.com/wangkun1q2/w2lfix/releases/tag/v1.0.1) | 带 UTF-8 BOM | Windows 默认即可自动识别 UTF-8，支持 `--bom` / `--no-bom` |
| v1.0.0（历史版） | [GitHub Release v1.0.0](https://github.com/wangkun1q2/w2lfix/releases/tag/v1.0.0) | 无 UTF-8 BOM | 历史行为重建包，无 `--bom` / `--no-bom` |

每个版本对应独立的 Git 提交和 tag。Release 中的 `w2lfix-<版本>-win64.zip` 是编译好的 Windows x64 发布包，只包含运行所需文件（`w2lfix.exe`、`7z.exe`、`7z.dll`、配置样例、README 和许可证），**不包含源码、测试或构建脚本**。GitHub 自动生成的 **Source code (zip/tar.gz)** 是对应版本的纯源码快照，不包含可执行文件、发布包或其他版本。

## 目录内文件

运行只需要以下同目录文件：

| 文件 | 用途 |
| --- | --- |
| `w2lfix.exe` | 主程序 |
| `7z.exe`、`7z.dll` | 压缩包读取与重打包（可执行文件同目录自带） |
| `7-Zip-License.txt` | 7-Zip 的许可证 |
| `w2lfix.conf` | 可选的默认配置（v1.1.0 起随包提供）；不存在时使用内置默认值 |

发布包不含源码、测试和构建脚本；它们位于仓库对应版本的 **Source code** 中。运行时不依赖 Python。

## 用法

```text
w2lfix.exe [选项] <文件或文件夹> [更多路径...]
w2lfix.exe -help              查看全部选项
```

在 PowerShell 中先进入解压后的目录，例如：

```powershell
# 只预览，不改任何东西
.\w2lfix.exe -n "D:\接收\资料"

# 确认无误后，原地修复文件或整个文件夹（可一次传多个路径）
.\w2lfix.exe "D:\接收\资料" "D:\接收\另一个文件.pdf"

# 输出到新目录：原件完全不动
.\w2lfix.exe -o "D:\已修复" "D:\接收\资料"

# 带密码的压缩包
.\w2lfix.exe -p "压缩包密码" "D:\接收\资料.zip"

# 密码文件：第一行是密码，避开命令行中的明文密码
.\w2lfix.exe --password-file ".\pwd.txt" "D:\接收\资料.7z"

# 自动判断不准时，强制指定文本源编码
.\w2lfix.exe --content gb18030 "D:\接收\旧文本目录"
.\w2lfix.exe --content euc-kr "D:\接收\韩文.txt"

# 仅给 Linux 脚本/工具读取、明确不要 BOM 时
.\w2lfix.exe --no-bom "D:\接收\源码"

# 并行 4 线程处理，小文件文本的内存写缓冲预算 1 MiB
.\w2lfix.exe --threads 4 --buffer-memory-mb 1 "D:\接收\大量小文件"

# 强制单线程（排查识别、改名或权限问题时很有用）
.\w2lfix.exe --threads 1 "D:\接收\资料"

# 使用指定配置文件；命令行参数仍可覆盖配置
.\w2lfix.exe --config "D:\接收\my-w2lfix.conf" "D:\接收\资料"
```

命令行用法错误退出码为 `2`；处理出错或部分失败为 `1`；全部成功为 `0`。

## 选项

| 选项 | 说明 |
| --- | --- |
| `-p, --password <密码>` | 压缩包密码。密码不能为空，也不支持交互式输入。 |
| `--password-file <文件>` | 从文本文件第一行读取密码；支持 UTF-8（可带 BOM）和 UTF-16 LE BOM，自动去掉行尾 CR/LF。 |
| `-n, --dry-run` | 预览要做的修复，不修改任何文件。与 `-o` 同用时只在原位置预览，不创建输出目录。 |
| `-o, --output <目录>` | 先复制到新目录再修复；输出目录不能位于输入内（或包含输入），已存在同名项目时拒绝覆盖。 |
| `--content <编码>` | 文本源编码：`auto`（默认）、`gb18030`（含 GBK/GB2312）、`big5`、`shift_jis`、`euc-kr`（含 CP949）、`cp1252`、`off`。 |
| `--no-content` | 等价于 `--content off`：只修文件名和压缩包结构，不转换文本内容。 |
| `--bom` | 输出 UTF-8 时写入 BOM（默认）。Windows 记事本、旧版 PowerShell 等据此自动按 UTF-8 读取。 |
| `--no-bom` | 输出 UTF-8 时不写 BOM（已有 UTF-8 BOM 会移除）；适合只给 Linux 脚本/工具读取的文本。 |
| `--no-name-fix` | 不修文件名，也不做 NFC 规范化；仍可修文件内容与压缩包。 |
| `--all-archives` | 把 `.docx`、`.xlsx`、`.jar` 等 ZIP 结构文档也当压缩包进入处理。默认跳过它们，避免破坏 Office 文档。 |
| `--archive-codepage <n>` | 旧 ZIP/TAR 文件名的代码页，默认 `936`（GBK）；`0` 表示自动。只影响旧式文件名。 |
| `--max-depth <n>` | 压缩包递归层数上限，默认 `8`，允许 `0`–`64`。`0` 表示不解压（压缩包文件和名字仍可被修复），`1` 表示只处理最外层压缩包。 |
| `--thread-mode <模式>` | 线程模式：`auto`（默认，自动选择）、`single`（单线程）、`fixed`（固定数量，数量取 `worker_threads`，默认 4）。 |
| `--threads <n\|auto>` | 并发工作线程数：`auto` 或 `0` 自动；`1` 单线程；`2`–`64` 固定线程数。会同时设置线程模式；与 `--thread-mode` 以命令行中最后出现者为准。 |
| `--buffer-memory-mb <n>` | 小文件文本的内存写缓冲预算，单位 MiB，默认 `64`，范围 `1`–`65536`；别名 `--memory-limit-mb`。它不是整个进程的硬内存上限。 |
| `--config <文件>` | 使用指定配置文件。未指定时自动读取程序同目录的 `w2lfix.conf`（如果存在）。命令行选项优先于配置文件。 |
| `-q, --quiet` | 不输出正常明细与汇总，只输出错误。 |
| `-v, --verbose` | 输出更多细节。 |
| `-h, -help, --help` | 显示帮助和全部选项。 |
| `-V, --version` | 显示版本。 |

从 v1.1.1 起，所有长选项都支持单横线写法（如 `-help`、`-threads 8`、`-bom`）；也支持 `--选项=值` / `-选项=值` 形式。文件名以 `-` 开头时可先写 `--` 表示选项结束。

## 多线程、内存写缓冲与配置

- 默认 `thread_mode = auto`：自动模式使用 `min(逻辑 CPU 数, 32)` 个工作线程（获取失败时回退到 4）。`single` 使用原来的单线程顺序；`fixed` 使用 `worker_threads`（默认 4，范围 1–64）个线程。
- 并行部分针对普通文本文件的内容：读取 → 编码识别 → 转成 UTF-8，以及各文件独立临时文件的写入与原子替换。并行结果先放入内存批次，当输入体积累计达到 `buffer_memory_mb` 或文件数达到 4096 个时，由线程池写回。临时文件名使用原子序号，替换只针对各自的目标文件；文件名修复、压缩包解压/重打包、日志与统计仍在主线程按原顺序处理，避免改名和压缩包冲突。
- `buffer_memory_mb` 默认 64，范围 1–65536。预算按输入文件大小累计，只约束待写回的文本批次，不是整个进程的硬内存上限：单个大文件可能让该批暂时超过预算，路径和文件记录等也有少量开销。想进一步压低内存可加 `--threads 1`。
- 线程池只针对当前批次启动并在批次结束时回收。单线程和并行模式的功能结果一致；小文件多时并行更有效，单个超大文件不会因为多线程而变快。
- 默认自动读取程序同目录的 `w2lfix.conf`。配置文件为 UTF-8（可带 BOM；也支持 UTF-16 LE BOM），支持 `#` 或 `;` 行注释、`[section]` 段名和 `key = value`；可用 `--config <文件>` 指定另一份配置。命令行参数会覆盖配置文件，即使它写在 `--config` 前面。未知配置项或无效值会以退出码 `2` 报告。

随包提供的 `w2lfix.conf` 内容：

```ini
[w2lfix]
thread_mode = auto
worker_threads = 4
buffer_memory_mb = 64
```

支持的配置项：`thread_mode`（`auto` / `single` / `fixed`）、`worker_threads` / `threads`（1–64）、`buffer_memory_mb` / `buffer-memory-mb` / `memory_limit_mb`（1–65536）。

`--threads` 同时设置线程模式：`auto` 或 `0` 表示自动；`1` 表示单线程；`2`–`64` 表示固定线程数并写入 `worker_threads`。`--threads` 与 `--thread-mode` 同时出现时，以命令行中最后出现者为准。

## 具体行为

### 文件名

- UTF-8 字节被当成 CP1252/Latin-1 显示的典型名字（如 `æµ‹è¯•`）会被还原。
- GBK 被当成 CP1252 显示的典型名字（如 `ÖÐÎÄ`）会被还原；文件内容乱码而名字仍正常的，也会按内容规则修复。
- 正常的 Unicode 名字不会被改动；改名冲突时使用 ` (fixed)` 后缀，不会覆盖已有文件。
- 符号链接/联接点会跳过，不跟随。

### 文本内容

- 默认把文本统一保存为**带 BOM 的 UTF-8**：无 BOM 的合法 UTF-8 文本补上 BOM；无 BOM 的旧编码文本转码后加 BOM；带 BOM 的 UTF-16 LE/BE、UTF-32 LE/BE 转为 UTF-8 后加 BOM；已经带 BOM 的合法 UTF-8 不再改写（重复运行不会反复改文件）。
- **让 Windows 默认读取不再乱码**：带 UTF-8 BOM 时，记事本、Windows PowerShell 5.1 的 `Get-Content`（无需 `-Encoding UTF8`）、.NET `File.ReadAllText` 等会自动识别 UTF-8。没有 BOM 的 UTF-8 会被这些旧式默认设置当成 ANSI（中文系统为 CP936/GBK），中文就显示为 `鎴戞槸…` 之类的乱码。
- `--no-bom`：不写 BOM（已有 UTF-8 BOM 会移除），适合只给 Linux 脚本/工具读取，或格式明确禁止 BOM 的文本；部分脚本的 shebang、严格的 JSON 解析器可能不接受 BOM。`--no-content` / `--content off` 则完全不改内容，也不会加 BOM。
- 自动识别默认开启（`--content auto`）：根据内容和严格往返解码评分自动选择 GBK/GB18030、Big5、Shift_JIS、EUC-KR；只有当结果足够像对应语言文本时才转换。
- **不依赖扩展名**：`.bin`、`.dat`、未知后缀一样会被检查；反之 `.txt` 如果内容是二进制，也不会被强制转码。
- 含 NUL 等控制字节的二进制、空文件、解码/回编码不能严格往返的文件、超过 64 MiB 的文件不转内容（大文件会提示跳过）。
- 自动模式对很短或高度歧义的文本可能选择“不转换”，这是为了避免把正常文本改坏。此时用 `--content` 指定源编码，例如 `--content gb18030` 或 `--content euc-kr`。
- CP1252 只在显式 `--content cp1252` 时使用，不会在自动模式中猜。

### 压缩包

1. 按扩展名和文件头特征识别压缩包；文档类 ZIP 结构（`.docx` 等）默认不进入内部，除非加 `--all-archives`。
2. 解压到临时目录，递归修复目录名、文件名、普通文件内容和内层压缩包。
3. 按原格式重打包：ZIP 会写入 UTF-8 文件名标志；7z、TAR、GZ、BZ2、XZ 保持原类型。
4. 7-Zip 无法按原格式重打包的（如 WIM）或不能处理的，转为 `.zip`；只有成功后才删除原压缩包。
5. 加密 ZIP（AES-256 / ZipCrypto）和 7z（含仅加密文件头和加密文件名）会保留加密方式；不支持的加密格式转换为 AES-256 ZIP。
6. 所有压缩包共用同一个密码。密码错误或缺失时，对应压缩包保持原样并返回非零退出码；压缩包已加密时会提示需要密码。

旧 ZIP/TAR 的非 UTF-8 文件名按 `--archive-codepage` 处理（默认 936）；现代 UTF-8 名字会保留。TAR 自动模式下优先尝试 UTF-8，出现替换字符、私用区字符或异常控制字符时再回退到指定代码页。

### 安全与限制

- 默认原地处理；不放心时始终先用 `-n`，或用 `-o` 让原文件保持不动。
- `-p` 会把密码暴露在命令行/进程列表中，自动化场景建议用 `--password-file`；工具不会清空传入的密码文件。
- 一次只能提供一个密码，不支持“每个压缩包不同密码”的批量场景；不支持交互式密码输入。
- 不支持分卷压缩包、嵌套的符号链接、加密且需要硬件/特殊算法的压缩包；失败时会报错且不删除原压缩包。
- 带数字签名/宏的 Office 等文档默认不进入内部；`--all-archives` 可能使内部签名失效，请谨慎使用。
- 自动识别不是万能的：没有 BOM 的 UTF-16/32、非自描述的极短文本、某些短韩文可能与中文编码重叠而保持不转或判断错误；明确指定 `--content` 即可解决。

## 常见问题

### 转完后在 Windows 里仍显示乱码？

从 1.0.1 起，默认输出 UTF-8 **带 BOM**。先确认：

- 文件开头是否有 `EF BB BF`。旧版本产生的无 BOM UTF-8 文件，用 1.0.1 再运行一次就会补上 BOM。
- 用记事本或 Windows PowerShell 5.1 的 `Get-Content`（不加 `-Encoding`）直接打开应能正常显示中文。传到 Linux 后 `file` 显示 UTF-8，且文件开头多出不可见的 BOM 字节是正常的。
- `cmd.exe` 的 `type` 等只按控制台代码页输出、不识别 BOM 的旧工具仍可能显示乱码；请改用 Windows Terminal、PowerShell 7，或在该工具中把编码设为 UTF-8（`chcp 65001`）。
- 如果显式用了 `--no-bom`，Windows 旧式默认读取器可能仍不会自动按 UTF-8 读取；去掉 `--no-bom` 后重新运行即可。

### 文件不是只读，却提示“拒绝访问 (5)”或“无法在目标目录创建转码临时文件”

先看程序本身是否带有低完整性标签（某些沙盒或代理工作区里的目录会带这种标签）：

```powershell
icacls .\w2lfix.exe
```

如果输出中有 `Mandatory Label\Low Mandatory Level`，Windows 会禁止这个进程写入桌面、文档等普通目录。这不是编码或压缩包处理失败。任选一种方法：

1. 把整个 `winlinux-fix` 文件夹复制或解压到普通目录（如 `C:\Tools\winlinux-fix`）再运行；只复制 `w2lfix.exe` 而不带同目录的 `7z.exe`、`7z.dll` 将无法处理压缩包。
2. 把这个解压目录的标签改成普通级别：`icacls .\winlinux-fix /setintegritylevel "(OI)(CI)M"`，然后再运行。
3. 使用 `-o D:\可写目录` 把修复结果写到普通目录，原文件保持不动。

程序以低完整性运行时会在开始处打印提示；遇到错误 5 时也会在错误信息中给出同样的处理建议。

## 从源码构建

需要 Windows x64 和 MSYS2 UCRT64 的 `g++`（C++17；本版本用 GCC 16.2.0 构建）。Windows 自带运行库不满足时也不需要额外 DLL：可执行文件静态链接了 GCC 运行库。

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
# 或指定编译器
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Compiler C:\msys64\ucrt64\bin\g++.exe
```

脚本会以 `-std=c++17 -O2 -Wall -Wextra -Werror -municode -static` 编译 `src/main.cpp`、`src/fixer.cpp`、`src/encoding.cpp`，生成 `w2lfix.exe`。

### 测试

```powershell
python tests\run_tests.py                 # 全部测试（需要 Python 3.9+）
python tests\run_tests.py formats         # 只跑某组
```

测试会在 `tests/work` 下重新创建自己的临时夹具，结束后可以删除该目录。覆盖：CLI 参数、单横线长选项与 `-help`、默认 BOM 与 `--no-bom`、Windows PowerShell 5.1 / .NET 默认读取、原地/输出/预览、文件名修复、只读与时间戳、旧 ZIP/嵌套 ZIP、各压缩格式（7z、ZIP、TAR 及 GZ/BZ2/XZ、单文件流）、WIM→ZIP、AES/ZipCrypto/7z 加密与错误密码安全、多线程与单线程结果一致、内存批次分批写回、配置自动加载/显式指定/命令行覆盖/错误配置拒绝等。

### 韩文识别表的再生成（可选）

`src/korean_frequency_data.inc` 已随源码提供，运行时不需要 Python。若想重新生成：

```powershell
python -m pip install wordfreq
python tools\gen_korean_data.py --check
python tools\gen_korean_data.py
```

## 开源许可证

本项目自身代码采用 [MIT License](LICENSE)（Copyright (c) 2026 wangkun1q2）。

## 第三方组件

- 压缩包处理使用 [7-Zip](https://www.7-zip.org/) 26.00，许可证见同目录的 `7-Zip-License.txt`。
- 韩文音节/双音节频率表由可选的 `wordfreq` 在构建期生成，只把统计结果内嵌进程序，运行时不依赖它。
