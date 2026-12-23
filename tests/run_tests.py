# -*- coding: utf-8 -*-
"""Functional test-suite for w2lfix. Run with: python tests/run_tests.py"""
import bz2
import gzip
import hashlib
import io
import lzma
import os
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import time
import traceback
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "w2lfix.exe"
SEVEN = ROOT / "7z.exe"
WORK = Path(__file__).resolve().parent / "work" / "suite"
READONLY = getattr(stat, "FILE_ATTRIBUTE_READONLY", 1)
UTF8_BOM = b"\xef\xbb\xbf"


class Result:
    def __init__(self, cp, out, err, seconds):
        self.returncode = cp.returncode
        self.out = out.decode("utf-8", "replace")
        self.err = err.decode("utf-8", "replace")
        self.stdout_raw = out
        self.stderr_raw = err
        self.seconds = seconds

    def __repr__(self):
        return f"Result(rc={self.returncode}, out={self.out!r}, err={self.err!r})"


def run_tool(args, cwd=None, timeout=180, stdin=subprocess.DEVNULL, exe=EXE):
    start = time.time()
    cp = subprocess.run([str(exe), *[str(a) for a in args]], cwd=str(cwd or WORK),
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=stdin, timeout=timeout)
    return Result(cp, cp.stdout, cp.stderr, time.time() - start)


def run_7z(args, cwd=None, timeout=180, stdin=subprocess.DEVNULL):
    cp = subprocess.run([str(SEVEN), *[str(a) for a in args]], cwd=str(cwd or WORK),
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=stdin, timeout=timeout)
    return Result(cp, cp.stdout, cp.stderr, 0.0)


def rmtree_force(path):
    path = Path(path)
    if not path.exists():
        return
    for cur, dirs, files in os.walk(path, topdown=False):
        for n in files + dirs:
            p = Path(cur) / n
            try:
                os.chmod(p, 0o777)
            except OSError:
                pass
    shutil.rmtree(path, ignore_errors=False)


def newdir(name):
    d = WORK / name
    rmtree_force(d)
    d.mkdir(parents=True, exist_ok=True)
    return d


def wb(p, data):
    p = Path(p)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data)


def snapshot(root):
    root = Path(root)
    out = {}
    for cur, dirs, files in os.walk(root):
        dirs.sort()
        files.sort()
        for n in dirs + files:
            p = Path(cur) / n
            rel = p.relative_to(root).as_posix()
            if p.is_symlink():
                out[rel] = "SYMLINK"
            elif p.is_dir():
                out[rel] = "DIR"
            else:
                out[rel] = hashlib.sha256(p.read_bytes()).hexdigest()
    return out


def names_in(root):
    root = Path(root)
    return sorted(p.relative_to(root).as_posix() for p in root.rglob("*"))


def expect(cond, msg, result=None):
    if not cond:
        if result is not None:
            msg = msg + "\n" + repr(result)
        raise AssertionError(msg)


def expect_ok(r, msg=""):
    expect(r.returncode == 0, f"expected exit 0 {msg}", r)
    expect("错误 0 个" in r.out, f"summary should report zero errors {msg}", r)


def expect_utf8_bytes(raw, expected, msg="", bom=True):
    has_bom = raw.startswith(UTF8_BOM)
    expect(has_bom == bom, f"UTF-8 BOM mismatch: expected {bom}, raw={raw[:20]!r} {msg}")
    body = raw[len(UTF8_BOM):] if has_bom else raw
    try:
        text = body.decode("utf-8")
    except UnicodeDecodeError as e:
        raise AssertionError(f"not UTF-8: {e}; raw={raw[:80]!r} {msg}")
    expect(text == expected, f"UTF-8 content mismatch: got {text!r}, expected {expected!r} {msg}")


def expect_utf8(p, expected, msg="", bom=True):
    expect_utf8_bytes(Path(p).read_bytes(), expected, f"at {p} {msg}", bom)


def chmod_readonly(p):
    os.chmod(p, 0o444)
    expect(bool(os.stat(p).st_file_attributes & READONLY), f"failed to set readonly on {p}")


def no_temp_debris(root):
    bad = [n for n in names_in(root) if ".w2lfix-" in n]
    expect(not bad, f"temporary debris left in {root}: {bad}")


def zipinfo_list(path):
    with zipfile.ZipFile(path) as z:
        bad = z.testzip()
        expect(bad is None, f"bad zip member: {bad}")
        return [(i.filename, i.flag_bits, z.read(i)) for i in z.infolist()]


def make_legacy_zip(path, entries, comment=b""):
    """Create a classic ZIP with caller-supplied raw filename bytes and flags.
    entries: list of (name_bytes, data_bytes, utf8_flag_bool, is_dir_bool)."""
    out = bytearray()
    central = bytearray()
    for name, data, utf8_flag, is_dir in entries:
        flag = 0x800 if utf8_flag else 0
        method = 0
        dos_time, dos_date = 0, 0x21
        crc = zlib.crc32(data) & 0xFFFFFFFF
        offset = len(out)
        out += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flag, method, dos_time, dos_date,
                           crc, len(data), len(data), len(name), 0)
        out += name + data
        ext_attr = 0x10 if is_dir else 0
        central += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, flag, method,
                               dos_time, dos_date, crc, len(data), len(data), len(name), 0, 0, 0,
                               0, ext_attr, offset)
        central += name
    eocd = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(entries), len(entries),
                       len(central), len(out), len(comment)) + comment
    Path(path).write_bytes(bytes(out + central + eocd))


def fixture_smoke(root):
    root.mkdir(parents=True, exist_ok=True)
    wb(root / "中文正常.txt", "正常 UTF-8 文本。\n".encode("utf-8"))
    wb(root / "gbk_说明.bin", "这是 GBK 编码的中文文本。\n".encode("gbk"))
    wb(root / "ÖÐÎÄ.txt", "这是名字和内容都乱码的文本。\n".encode("gbk"))
    wb(root / "æµ‹è¯•.txt", b"caf\xe9 r\xe9sum\xe9\n")
    wb(root / "cafe\u0301.txt", b"plain ascii\n")
    wb(root / "utf8bom.txt", b"\xef\xbb\xbf" + "带 BOM 的 UTF-8\n".encode("utf-8"))
    wb(root / "utf16le.txt", b"\xff\xfe" + "UTF-16 文本\n".encode("utf-16-le"))
    wb(root / "utf32be.txt", b"\x00\x00\xfe\xff" + "UTF-32 文本\n".encode("utf-32-be"))
    wb(root / "binary.bin", b"\x00\x01\x02\xff\xfe\x89PNG\r\n\x1a\n")
    wb(root / "binary_no_nul.dat", b"\x01\x02\x03\x7f\x80\xff")
    wb(root / "plain_utf8.txt", "已经是 UTF-8 的中文文本。\n".encode("utf-8"))
    wb(root / "shiftjis.txt", "これは日本語のテキストです。\n".encode("cp932"))
    wb(root / "big5.txt", "這是繁體中文的測試文字。\n".encode("big5"))
    wb(root / "euckr.txt", "이것은 한국어 텍스트입니다.\n".encode("cp949"))
    wb(root / "sub" / "readonly_gbk.txt", "只读文件也应该能修复。\n".encode("gbk"))
    chmod_readonly(root / "sub" / "readonly_gbk.txt")
    os.utime(root / "gbk_说明.bin", (1700000000, 1700000000))
    wb(root / ("文档".encode("utf-8").decode("gbk") + ".txt"), b"hello from nested name\n")


def make_pwd_folder(src):
    src.mkdir(parents=True, exist_ok=True)
    wb(src / "说明.txt", "密码压缩包里的 GBK 文本。\n".encode("gbk"))
    wb(src / "readme.txt", "already utf-8 文本\n".encode("utf-8"))


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

def test_cli_basics():
    r = run_tool(["--version"])
    expect(r.returncode == 0 and "w2lfix 1.1.1" in r.out, "bad version output", r)
    r = run_tool(["--help"])
    all_options = ("--help", "--version", "--dry-run", "--quiet", "--verbose",
                   "--no-name-fix", "--all-archives", "--no-content", "--bom", "--no-bom",
                   "--content", "--password", "--password-file", "--output",
                   "--archive-codepage", "--max-depth", "--config", "--thread-mode",
                   "--threads", "--buffer-memory-mb", "--memory-limit-mb")
    expect(r.returncode == 0 and "用法:" in r.out and "-help" in r.out
           and all(opt in r.out for opt in all_options) and "w2lfix" in r.out,
           "bad help", r)
    for alias in ("-help", "-h"):
        rh = run_tool([alias])
        expect(rh.returncode == 0 and rh.out == r.out,
               f"{alias} did not print all usage identical to --help", rh)
    r = run_tool([])
    expect(r.returncode == 2 and "至少指定" in r.err, "no-arg usage error missing", r)
    r = run_tool(["--not-an-option", "x"])
    expect(r.returncode == 2 and "未知选项" in r.err, "unknown long option", r)
    r = run_tool(["-Z", "x"])
    expect(r.returncode == 2 and "未知选项" in r.err, "unknown short option", r)
    r = run_tool(["--content", "no-such-encoding", str(WORK)])
    expect(r.returncode == 2 and "未知的文本编码" in r.err, "bad encoding option", r)
    r = run_tool(["--max-depth", "abc", str(WORK)])
    expect(r.returncode == 2, "bad number accepted", r)
    r = run_tool(["--password-file", str(WORK / "no-such-pwd.txt"), str(WORK)])
    expect(r.returncode == 2 and "无法读取密码文件" in r.err, "missing password file", r)
    r = run_tool(["-p", "a", "--password-file", str(WORK / "x"), str(WORK)])
    expect(r.returncode == 2 and "只能使用一个" in r.err, "conflicting password options", r)
    r = run_tool(["--dry-run", str(WORK / "missing-path")])
    expect(r.returncode == 1 and "路径不存在" in r.err and "预览完成（有错误" in r.out, "missing path", r)
    r = run_tool(["--password=", "--help"])
    expect(r.returncode == 2 and "密码不能为空" in r.err, "empty password", r)


def test_single_dash_long_options():
    root = newdir("single_dash")
    wb(root / "single.txt", "中文内容。\n".encode("gbk"))
    before = snapshot(root)

    r = run_tool(["-dry-run", "-verbose", "-threads", "2", "-buffer-memory-mb", "1",
                  "-content", "gbk", root])
    expect_ok(r, "single-dash long options preview")
    for needle in ("线程模式=fixed", "工作线程=2", "内存写缓冲=1 MiB"):
        expect(needle in r.out, f"single-dash option not applied: {needle}", r)
    expect(snapshot(root) == before, "single-dash preview modified the input")

    out = WORK / "single_dash_out"
    rmtree_force(out)
    ro = run_tool(["-bom", "-threads", "3", "-buffer-memory-mb", "1", "-output", out, root])
    expect_ok(ro, "single-dash long options actual run")
    expect_utf8(out / "single_dash" / "single.txt", "中文内容。\n")
    expect(snapshot(root) == before, "single-dash -output modified the input")

    cfg = WORK / "single_dash.conf"
    cfg.write_text("thread_mode = single\nworker_threads = 9\nbuffer_memory_mb = 5\n",
                   encoding="utf-8")
    rc = run_tool(["-config", cfg, "-verbose", "-dry-run", root])
    expect_ok(rc, "single-dash -config")
    for needle in ("线程模式=single", "工作线程=1", "内存写缓冲=5 MiB"):
        expect(needle in rc.out, f"single-dash -config not applied: {needle}", rc)

    # After "--", a path literally named "-help" is still a path, not an option.
    literal = newdir("single_dash_literal")
    wb(literal / "-help", b"plain ascii\n")
    before_literal = snapshot(literal)
    rl = run_tool(["-dry-run", "--", "-help"], cwd=literal)
    expect_ok(rl, "literal -help path after --")
    expect(snapshot(literal) == before_literal, "literal -help path was modified")


def test_smoke_inplace():
    root = newdir("smoke")
    fixture_smoke(root)
    before = snapshot(root)
    r = run_tool(["--dry-run", root])
    expect_ok(r, "dry-run")
    expect("预览完成（未修改任何文件）" in r.out, "missing preview summary", r)
    expect(snapshot(root) == before, "dry-run modified files")
    for word in ("Big5", "Shift_JIS", "EUC-KR", "UTF-32 BE", "UTF-8 BOM", "UTF-16 LE", "GBK"):
        expect(word in r.out, f"preview missing conversion label {word}", r)
    expect("æµ‹è¯•.txt → 测试.txt" in r.out, "name repair preview missing", r)
    expect("二进制" not in r.out and "binary" not in r.out, "binary should not be listed", r)
    no_temp_debris(root)

    r = run_tool([root])
    expect_ok(r, "smoke actual")
    expect("文本转码 12 个" in r.out, "expected 12 text conversions", r)
    expect("名称修复 4 个" in r.out, "expected 4 name repairs", r)
    expect("压缩包重打包 0 个" in r.out, "archive count", r)
    expect(snapshot(root) != before, "repair did not change fixture")

    names = names_in(root)
    for n in ["中文正常.txt", "gbk_说明.bin", "中文.txt", "测试.txt", "café.txt",
              "utf8bom.txt", "utf16le.txt", "utf32be.txt", "binary.bin", "binary_no_nul.dat",
              "plain_utf8.txt", "shiftjis.txt", "big5.txt", "euckr.txt",
              "sub/readonly_gbk.txt", "文档.txt"]:
        expect(n in names, f"expected output name missing: {n!r}; got {names}")
    expect("ÖÐÎÄ.txt" not in names and "cafe\u0301.txt" not in names, "old names still present")
    expect_utf8(root / "中文正常.txt", "正常 UTF-8 文本。\n")
    expect_utf8(root / "gbk_说明.bin", "这是 GBK 编码的中文文本。\n")
    expect_utf8(root / "中文.txt", "这是名字和内容都乱码的文本。\n")
    expect_utf8(root / "café.txt", "plain ascii\n")
    expect_utf8(root / "utf8bom.txt", "带 BOM 的 UTF-8\n")
    expect_utf8(root / "utf16le.txt", "UTF-16 文本\n")
    expect_utf8(root / "utf32be.txt", "UTF-32 文本\n")
    expect_utf8(root / "shiftjis.txt", "これは日本語のテキストです。\n")
    expect_utf8(root / "big5.txt", "這是繁體中文的測試文字。\n")
    expect_utf8(root / "euckr.txt", "이것은 한국어 텍스트입니다.\n")
    expect_utf8(root / "sub" / "readonly_gbk.txt", "只读文件也应该能修复。\n")
    expect_utf8(root / "文档.txt", "hello from nested name\n")
    expect((root / "binary.bin").read_bytes() == b"\x00\x01\x02\xff\xfe\x89PNG\r\n\x1a\n", "binary changed")
    expect((root / "binary_no_nul.dat").read_bytes() == b"\x01\x02\x03\x7f\x80\xff", "control binary changed")
    # Auto mode must not treat Latin-1-looking text as a CJK encoding.
    expect((root / "测试.txt").read_bytes() == b"caf\xe9 r\xe9sum\xe9\n", "auto mode corrupted CP1252 Latin text")
    expect(bool(os.stat(root / "sub" / "readonly_gbk.txt").st_file_attributes & READONLY), "readonly attribute lost")
    expect(abs(os.stat(root / "gbk_说明.bin").st_mtime - 1700000000) < 2, "mtime not preserved")
    no_temp_debris(root)

    # Idempotence: a second pass changes nothing.
    after = snapshot(root)
    r = run_tool([root])
    expect_ok(r, "smoke second pass")
    expect(snapshot(root) == after, "second pass unexpectedly changed files")
    expect("文本转码 0 个，名称修复 0 个" in r.out, "second pass should be a no-op", r)

    # Forced CP1252 conversion works on 测试.txt whose content remained Latin-1.
    r = run_tool(["--content", "cp1252", root / "测试.txt"])
    expect_ok(r, "forced cp1252")
    expect_utf8(root / "测试.txt", "café résumé\n")
    r = run_tool([root])
    expect_ok(r, "post cp1252")
    expect("文本转码 0 个" in r.out and "名称修复 0 个" in r.out, "post cp1252 should be no-op", r)


def test_flags_and_output():
    # --no-content then default
    d = newdir("flags_no_content")
    wb(d / "ÖÐÎÄ.txt", "只修名字不修内容的文本。\n".encode("gbk"))
    wb(d / "keep_utf8.txt", "OK\n".encode())
    r = run_tool(["--no-content", d])
    expect_ok(r, "--no-content")
    expect((d / "中文.txt").exists() and not (d / "ÖÐÎÄ.txt").exists(), "--no-content did not rename")
    expect((d / "中文.txt").read_bytes() == "只修名字不修内容的文本。\n".encode("gbk"), "--no-content changed content")
    r = run_tool([d])
    expect_ok(r, "default after --no-content")
    expect_utf8(d / "中文.txt", "只修名字不修内容的文本。\n")

    # --no-name-fix
    d = newdir("flags_no_name")
    wb(d / "ÖÐÎÄ.txt", "只修内容不修名字的文本。\n".encode("gbk"))
    wb(d / "cafe\u0301.txt", b"plain\n")
    r = run_tool(["--no-name-fix", d])
    expect_ok(r, "--no-name-fix")
    expect((d / "ÖÐÎÄ.txt").exists() and (d / "cafe\u0301.txt").exists(), "--no-name-fix renamed something")
    expect_utf8(d / "ÖÐÎÄ.txt", "只修内容不修名字的文本。\n")

    # --quiet emits no normal output, errors remain on stderr
    d = newdir("flags_quiet")
    wb(d / "gbk.txt", "中文内容\n".encode("gbk"))
    r = run_tool(["-q", d])
    expect(r.returncode == 0 and r.out == "" and r.err == "", "quiet mode not quiet", r)
    expect_utf8(d / "gbk.txt", "中文内容\n")
    r = run_tool(["--quiet", d / "nope"])
    expect(r.returncode == 1 and r.out == "" and "路径不存在" in r.err, "quiet mode hides errors", r)

    # --content off / invalid value
    d = newdir("flags_content_off")
    wb(d / "gbk.txt", "中文内容\n".encode("gbk"))
    r = run_tool(["--content", "off", d])
    expect_ok(r, "--content off")
    expect((d / "gbk.txt").read_bytes() == "中文内容\n".encode("gbk"), "content off changed data")

    # Output directory: source untouched, output fixed.
    base = newdir("output_case")
    src = base / "src"
    src.mkdir()
    wb(src / "ÖÐÎÄ.txt", "输出目录测试。\n".encode("gbk"))
    wb(src / "cafe\u0301.txt", b"plain\n")
    out = base / "out"
    before = snapshot(src)
    r = run_tool(["-o", out, src])
    expect_ok(r, "output mode")
    expect(snapshot(src) == before, "output mode changed source")
    expect((src / "ÖÐÎÄ.txt").exists(), "source was renamed in output mode")
    expect_utf8(out / "src" / "中文.txt", "输出目录测试。\n")
    expect((out / "src" / "café.txt").exists(), "NFC name missing in output")
    out_after = snapshot(out)
    no_temp_debris(out)
    # Existing destination is refused, no overwrite.
    r = run_tool(["-o", out, src])
    expect(r.returncode == 1 and "已存在同名项目" in r.err, "output collision not refused", r)
    expect(snapshot(out) == out_after and snapshot(src) == before, "failed output overwrote files")
    # Output inside input is refused.
    r = run_tool(["-o", src / "subout", src])
    expect(r.returncode == 1 and "输出目录不能" in r.err, "overlapping output not refused", r)
    expect(not (src / "subout").exists(), "overlap created output dir")
    # Dry-run with -o does not create output and previews in place.
    out2 = base / "out2"
    r = run_tool(["-n", "-o", out2, src])
    expect_ok(r, "dry-run with output")
    expect(not out2.exists() and snapshot(src) == before, "dry-run -o had side effects")
    expect("预览完成（未修改任何文件）" in r.out, "dry-run -o summary", r)


def test_bom_default():
    plain = "用默认方式读取 UTF-8 不应乱码。\n"
    plain_bytes = plain.encode("utf-8")
    gbk_bytes = "GBK 源文本。\n".encode("gbk")
    bom_bytes = UTF8_BOM + "已经有 BOM 的 UTF-8 文本。\n".encode("utf-8")
    binary = b"\x00\x01\x02\xff\xfe\x89PNG\r\n\x1a\n"

    d = newdir("bom_default")
    wb(d / "plain_utf8.txt", plain_bytes)
    wb(d / "gbk.txt", gbk_bytes)
    wb(d / "with_bom.txt", bom_bytes)
    wb(d / "ascii.txt", b"hello\n")
    wb(d / "binary.dat", binary)
    wb(d / "empty.txt", b"")
    before = snapshot(d)

    r = run_tool(["--dry-run", d])
    expect_ok(r, "BOM default dry-run")
    expect(snapshot(d) == before, "BOM default dry-run modified files")
    expect("文本转码 3 个" in r.out and "→ UTF-8 BOM" in r.out,
           "BOM preview lacks expected output", r)

    r = run_tool([d])
    expect_ok(r, "BOM default run")
    expect("文本转码 3 个" in r.out, "BOM default should convert three text files", r)
    expect_utf8(d / "plain_utf8.txt", plain)
    expect_utf8(d / "gbk.txt", "GBK 源文本。\n")
    expect_utf8(d / "with_bom.txt", "已经有 BOM 的 UTF-8 文本。\n")
    expect_utf8(d / "ascii.txt", "hello\n")
    expect((d / "binary.dat").read_bytes() == binary, "BOM default changed binary")
    expect((d / "empty.txt").read_bytes() == b"", "BOM default changed empty file")
    expect((d / "with_bom.txt").read_bytes() == bom_bytes,
           "existing UTF-8 BOM should not be rewritten")

    after = snapshot(d)
    r = run_tool([d])
    expect_ok(r, "BOM default second pass")
    expect("文本转码 0 个" in r.out and snapshot(d) == after,
           "BOM default second pass is not a no-op", r)

    # Windows PowerShell 5.1's Get-Content without -Encoding, and .NET's default
    # ReadAllText, must both auto-detect the UTF-8 BOM. This is the exact
    # "no manual encoding choice" behavior the default BOM is meant to provide.
    winps = (Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" /
             "WindowsPowerShell" / "v1.0" / "powershell.exe")
    if winps.exists():
        env = os.environ.copy()
        env["W2LFIX_READ_PATH"] = str(d / "plain_utf8.txt")
        env["W2LFIX_READ_EXPECT"] = plain
        script = (
            "$ErrorActionPreference='Stop';"
            "$a=Get-Content -Raw -LiteralPath $env:W2LFIX_READ_PATH;"
            "$b=[System.IO.File]::ReadAllText($env:W2LFIX_READ_PATH);"
            "if(($a -ceq $env:W2LFIX_READ_EXPECT) -and ($b -ceq $env:W2LFIX_READ_EXPECT))"
            "{[Console]::Out.Write('W2LFIX_DEFAULT_READ_OK')}"
            "else{[Console]::Out.Write('W2LFIX_DEFAULT_READ_BAD')}"
        )
        cp = subprocess.run([str(winps), "-NoLogo", "-NoProfile", "-NonInteractive",
                             "-Command", script], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=30, env=env)
        expect(cp.returncode == 0 and b"W2LFIX_DEFAULT_READ_OK" in cp.stdout,
               f"Windows default reader did not auto-detect UTF-8 BOM: "
               f"{cp.stdout!r} {cp.stderr!r}", r)

    # --no-bom: legacy input becomes UTF-8 without BOM, an existing BOM is
    # removed, already valid BOM-less UTF-8 stays untouched, and binaries stay
    # byte-identical. A second pass remains a no-op.
    nd = newdir("bom_disabled")
    wb(nd / "plain_utf8.txt", plain_bytes)
    wb(nd / "gbk.txt", gbk_bytes)
    wb(nd / "with_bom.txt", bom_bytes)
    wb(nd / "ascii.txt", b"hello\n")
    wb(nd / "binary.dat", binary)
    r = run_tool(["--no-bom", nd])
    expect_ok(r, "--no-bom run")
    expect("文本转码 2 个" in r.out, "--no-bom expected two conversions", r)
    expect_utf8(nd / "plain_utf8.txt", plain, bom=False)
    expect_utf8(nd / "gbk.txt", "GBK 源文本。\n", bom=False)
    expect_utf8(nd / "with_bom.txt", "已经有 BOM 的 UTF-8 文本。\n", bom=False)
    expect_utf8(nd / "ascii.txt", "hello\n", bom=False)
    expect((nd / "binary.dat").read_bytes() == binary, "--no-bom changed binary")
    after = snapshot(nd)
    r = run_tool(["--no-bom", nd])
    expect_ok(r, "--no-bom second pass")
    expect("文本转码 0 个" in r.out and snapshot(nd) == after,
           "--no-bom second pass is not a no-op", r)

    # Explicit --bom restores the default: every BOM-less UTF-8 text gets one.
    r = run_tool(["--bom", nd])
    expect_ok(r, "--bom run")
    expect("文本转码 4 个" in r.out, "--bom should add BOM to all four text files", r)
    for name, expected in (("plain_utf8.txt", plain), ("gbk.txt", "GBK 源文本。\n"),
                           ("with_bom.txt", "已经有 BOM 的 UTF-8 文本。\n"),
                           ("ascii.txt", "hello\n")):
        expect_utf8(nd / name, expected)
    expect((nd / "binary.dat").read_bytes() == binary, "--bom changed binary")

    # Disabling content processing disables BOM insertion as well.
    cd = newdir("bom_no_content")
    wb(cd / "plain_utf8.txt", plain_bytes)
    r = run_tool(["--no-content", cd])
    expect_ok(r, "--no-content with BOM default")
    expect("文本转码 0 个" in r.out and (cd / "plain_utf8.txt").read_bytes() == plain_bytes,
           "--no-content added a BOM", r)
    no_temp_debris(d)


def test_legacy_zip():
    d = newdir("legacy_zip")
    arc = d / "legacy_gbk.zip"
    gbk = lambda s: s.encode("gbk")
    utf8_name = "测试文件.txt".encode("utf-8")  # deliberately no UTF-8 flag
    entries = [
        (gbk("中文说明.txt"), gbk("这是旧 ZIP 里的 GBK 文本。\n"), False, False),
        (gbk("嵌套目录/"), b"", False, True),
        (gbk("嵌套目录/内容.txt"), gbk("嵌套目录里的文本。\n"), False, False),
        (gbk("data.bin"), gbk("扩展名不是 txt 也要转码。\n"), False, False),
        (gbk("子目录/说明.txt"), gbk("子目录下的说明。\n"), False, False),
        (utf8_name, "UTF-8 文件名但没有 UTF-8 标志位，需要按 GBK 读出后再修复。\n".encode("utf-8"), False, False),
        (gbk("二进制.dat"), b"\x00\x01\x02\xff\xfe\x89PNG\r\n\x1a\n", False, False),
    ]
    make_legacy_zip(arc, entries)
    # sanity: Python itself cannot decode the raw non-UTF8 filename consistently
    with zipfile.ZipFile(arc) as z:
        expect(any(not (i.flag_bits & 0x800) for i in z.infolist()), "fixture should lack UTF-8 flags")
    before = arc.read_bytes()
    r = run_tool(["--dry-run", d])
    expect_ok(r, "legacy zip dry-run")
    expect(arc.read_bytes() == before and names_in(d) == ["legacy_gbk.zip"], "legacy zip dry-run changed files")
    expect("[压缩包]" in r.out and "UTF-8 文件名" in r.out and "压缩包重打包 1 个" in r.out, "preview lacks archive info", r)

    r = run_tool([d])
    expect_ok(r, "legacy zip actual")
    expect("压缩包重打包 1 个" in r.out, "archive count not 1", r)
    expect("legacy_gbk.zip" in names_in(d), "zip name should stay in place", )
    infos = zipinfo_list(arc)
    got = {nm: (flags, data) for nm, flags, data in infos}
    for want in ["中文说明.txt", "嵌套目录/", "嵌套目录/内容.txt", "data.bin", "子目录/说明.txt",
                 "测试文件.txt", "二进制.dat"]:
        expect(want in got, f"repaired ZIP missing {want!r}; got {list(got)}")
    for want in ["中文说明.txt", "嵌套目录/", "嵌套目录/内容.txt", "子目录/说明.txt", "测试文件.txt"]:
        expect(bool(got[want][0] & 0x800), f"ZIP entry lacks UTF-8 flag: {want!r}")
    for want, text in [("中文说明.txt", "这是旧 ZIP 里的 GBK 文本。\n"),
                       ("嵌套目录/内容.txt", "嵌套目录里的文本。\n"),
                       ("data.bin", "扩展名不是 txt 也要转码。\n"),
                       ("子目录/说明.txt", "子目录下的说明。\n"),
                       ("测试文件.txt", "UTF-8 文件名但没有 UTF-8 标志位，需要按 GBK 读出后再修复。\n")]:
        raw = got[want][1]
        expect_utf8_bytes(raw, text, f"ZIP member {want}")
    expect(got["二进制.dat"][1] == b"\x00\x01\x02\xff\xfe\x89PNG\r\n\x1a\n", "binary ZIP member changed")
    no_temp_debris(d)

    # Nested legacy archives: outer(old->UTF-8) contains inner(old->UTF-8).
    nd = newdir("nested_zip")
    # Build a fresh inner legacy zip, then embed its raw bytes in an outer legacy zip.
    idir = WORK / "_inner_build"
    rmtree_force(idir); idir.mkdir(parents=True)
    inner_arc = idir / "inner.zip"
    make_legacy_zip(inner_arc, [(gbk("内层说明.txt"), gbk("内层 GBK 内容。\n"), False, False),
                                 (gbk("内层二进制.bin"), b"\x00\x01\xff\xfe", False, False)])
    idata = inner_arc.read_bytes()
    outer = nd / "outer.zip"
    make_legacy_zip(outer, [
        (gbk("内层.zip"), idata, False, False),
        (gbk("外层说明.txt"), gbk("外层 GBK 内容。\n"), False, False),
    ])
    r = run_tool([nd])
    expect_ok(r, "nested zip")
    expect("压缩包重打包 2 个" in r.out, "expected two nested archives repacked", r)
    outer_infos = {nm: (flags, data) for nm, flags, data in zipinfo_list(outer)}
    expect("内层.zip" in outer_infos and "外层说明.txt" in outer_infos, f"outer entries wrong: {list(outer_infos)}")
    expect_utf8_bytes(outer_infos["外层说明.txt"][1], "外层 GBK 内容。\n", "outer text wrong")
    inner_out = nd / "_extracted_inner.zip"
    inner_out.write_bytes(outer_infos["内层.zip"][1])
    inner_infos = {nm: (flags, data) for nm, flags, data in zipinfo_list(inner_out)}
    expect("内层说明.txt" in inner_infos and bool(inner_infos["内层说明.txt"][0] & 0x800), f"inner names wrong: {list(inner_infos)}")
    expect_utf8_bytes(inner_infos["内层说明.txt"][1], "内层 GBK 内容。\n", "inner text wrong")
    expect(inner_infos["内层二进制.bin"][1] == b"\x00\x01\xff\xfe", "inner binary changed")
    inner_out.unlink()

    # max-depth 1: outer gets repacked, inner remains legacy and untouched.
    md = newdir("maxdepth_zip")
    md_outer = md / "outer.zip"
    make_legacy_zip(md_outer, [(gbk("内层.zip"), idata, False, False),
                                (gbk("外层说明.txt"), gbk("外层 GBK 内容。\n"), False, False)])
    r = run_tool(["--max-depth", "1", md])
    expect_ok(r, "max-depth 1")
    expect("压缩包重打包 1 个" in r.out, "max-depth 1 archive count", r)
    got = {nm: data for nm, flags, data in zipinfo_list(md_outer)}
    expect_utf8_bytes(got["外层说明.txt"], "外层 GBK 内容。\n", "outer text not fixed at depth 1")
    expect(got["内层.zip"] == idata, "inner archive should not be decompressed/repacked at max depth 1")


def test_nested_markers_and_collision():
    # Two names collapse to the same target: collision suffix must be used.
    d = newdir("collision")
    wb(d / "æµ‹è¯•.txt", b"first payload\n")
    wb(d / "测试.txt", b"second payload\n")
    r = run_tool([d])
    expect_ok(r, "collision")
    expect("æµ‹è¯•.txt" not in names_in(d), "bad name not renamed")
    payloads = sorted(p.read_bytes() for p in d.iterdir())
    expect(payloads == [UTF8_BOM + b"first payload\n", UTF8_BOM + b"second payload\n"],
           f"collision lost content or BOM: {payloads}")
    expect((d / "测试 (fixed).txt").exists() and (d / "测试.txt").exists(), f"collision suffix names wrong: {names_in(d)}")
    # Running again must not keep renaming: collision file's old name now normal and no further candidates.
    snap = snapshot(d)
    r = run_tool([d])
    expect_ok(r, "collision second run")
    expect(snapshot(d) == snap and "名称修复 0 个" in r.out, "collision rename is not stable", r)


def test_archive_formats():
    """Exercise every repackable archive kind, including recursive TAR streams."""
    d = newdir("formats")
    src = newdir("formats_src")
    wb(src / "说明.txt", "中文内容。\n".encode("gbk"))
    wb(src / "子目录" / "数据.txt", "压缩包内层数据。\n".encode("gbk"))
    wb(src / "笔记.txt", "单文件文本。\n".encode("gbk"))

    for ext in ("7z", "zip", "tar"):
        arc = d / f"资料.{ext}"
        r = run_7z(["a", "-y", f"-t{ext}", arc, "说明.txt", "子目录"], cwd=src)
        expect(r.returncode == 0 and arc.exists(), f"failed to build {ext} fixture", r)

    for suffix, mode in (("gz", "w:gz"), ("bz2", "w:bz2"), ("xz", "w:xz")):
        with tarfile.open(d / f"资料.tar.{suffix}", mode) as tf:
            tf.add(src / "说明.txt", arcname="说明.txt")
            tf.add(src / "子目录", arcname="子目录")

    for suffix, flag in (("gz", "-tgzip"), ("bz2", "-tbzip2"), ("xz", "-txz")):
        arc = d / f"笔记.txt.{suffix}"
        r = run_7z(["a", flag, arc, "笔记.txt"], cwd=src)
        expect(r.returncode == 0 and arc.exists(), f"failed to build {suffix} fixture", r)

    r = run_tool(["--verbose", d])
    expect_ok(r, "all archive formats")
    expect("扫描 27 个文件，文本转码 15 个，名称修复 0 个，压缩包重打包 12 个，"
           "跳过 0 个，错误 0 个" in r.out, "unexpected archive-format totals", r)
    expected_names = ["资料.7z", "资料.zip", "资料.tar", "资料.tar.gz", "资料.tar.bz2",
                      "资料.tar.xz", "笔记.txt.gz", "笔记.txt.bz2", "笔记.txt.xz"]
    expect(names_in(d) == sorted(expected_names), f"unexpected files left after repack: {names_in(d)}")
    no_temp_debris(d)

    # ZIP must carry UTF-8 name flags after repacking.
    with zipfile.ZipFile(d / "资料.zip") as z:
        infos = {i.filename.rstrip("/"): i for i in z.infolist()}
        expect("说明.txt" in infos and "子目录/数据.txt" in infos, f"ZIP entries missing: {list(infos)}")
        for name in ("说明.txt", "子目录", "子目录/数据.txt"):
            if name in infos:
                expect(bool(infos[name].flag_bits & 0x800), f"ZIP entry lacks UTF-8 flag: {name}")
        expect_utf8_bytes(z.read("说明.txt"), "中文内容。\n", "ZIP root text wrong")
        expect_utf8_bytes(z.read("子目录/数据.txt"), "压缩包内层数据。\n", "ZIP nested text wrong")

    # All TAR variants, including ones produced by w2lfix's recursive gzip/bzip2/xz pass.
    for name in ("资料.tar", "资料.tar.gz", "资料.tar.bz2", "资料.tar.xz"):
        with tarfile.open(d / name, "r:*") as tf:
            files = {m.name.rstrip("/"): m for m in tf.getmembers() if m.isfile()}
            expect("说明.txt" in files and "子目录/数据.txt" in files, f"{name} entries missing: {list(files)}")
            for fn, want in (("说明.txt", "中文内容。\n"), ("子目录/数据.txt", "压缩包内层数据。\n")):
                data = tf.extractfile(files[fn]).read()
                expect_utf8_bytes(data, want, f"{name} member {fn}")

    out7 = newdir("formats_7z_out")
    r = run_7z(["x", "-y", f"-o{out7}", d / "资料.7z"])
    expect(r.returncode == 0, "failed to extract repacked 7z", r)
    expect_utf8(out7 / "说明.txt", "中文内容。\n")
    expect_utf8(out7 / "子目录" / "数据.txt", "压缩包内层数据。\n")

    # Single-file gzip/bzip2/xz streams remain valid single-file streams.
    want_single = UTF8_BOM + "单文件文本。\n".encode("utf-8")
    expect(gzip.decompress((d / "笔记.txt.gz").read_bytes()) == want_single, "gzip payload wrong")
    expect(bz2.decompress((d / "笔记.txt.bz2").read_bytes()) == want_single, "bzip2 payload wrong")
    expect(lzma.decompress((d / "笔记.txt.xz").read_bytes()) == want_single, "xz payload wrong")

    # WIM cannot be rebuilt natively by 7-Zip: it must become a UTF-8-flagged ZIP,
    # with the original removed only after a successful repack.
    wim = newdir("wim_convert")
    wim_src = newdir("wim_convert_src")
    wb(wim_src / "说明.txt", "WIM 里的 GBK 内容。\n".encode("gbk"))
    wb(wim_src / "子目录" / "数据.txt", "WIM 子目录内容。\n".encode("gbk"))
    old = wim / "资料.wim"
    r = run_7z(["a", "-twim", old, "说明.txt", "子目录"], cwd=wim_src)
    expect(r.returncode == 0 and old.exists(), "failed to build WIM fixture", r)
    r = run_tool(["--verbose", wim])
    expect_ok(r, "WIM conversion")
    expect(not old.exists() and (wim / "资料.zip").exists(), f"WIM not converted safely: {names_in(wim)}")
    expect("压缩包重打包 1 个" in r.out, "WIM conversion not counted", r)
    with zipfile.ZipFile(wim / "资料.zip") as z:
        infos = {i.filename.rstrip("/"): i for i in z.infolist() if not i.is_dir()}
        expect(set(infos) == {"说明.txt", "子目录/数据.txt"}, f"converted ZIP entries wrong: {list(infos)}")
        for name, info in infos.items():
            expect(bool(info.flag_bits & 0x800), f"converted ZIP entry lacks UTF-8 flag: {name}")
        expect_utf8_bytes(z.read("说明.txt"), "WIM 里的 GBK 内容。\n", "converted ZIP root text wrong")
        expect_utf8_bytes(z.read("子目录/数据.txt"), "WIM 子目录内容。\n", "converted ZIP nested text wrong")
    no_temp_debris(wim)


def test_encrypted_archives():
    """Password handling, wrong-password safety, and encryption preservation."""
    password = "P@ss-42!"
    wrong = "wrong-password-77"
    base = newdir("encryption")
    src = newdir("encryption_src")
    files = ["说明.txt", "子目录", "二进制.bin"]
    wb(src / "说明.txt", "秘密的中文内容。\n".encode("gbk"))
    wb(src / "子目录" / "数据.txt", "子目录秘密内容。\n".encode("gbk"))
    binary = b"\x00\x01\x02\xff\xfeABC"
    wb(src / "二进制.bin", binary)

    aes_zip = base / "aes.zip"
    crypt_zip = base / "zipcrypt.zip"
    seven = base / "enc.7z"
    commands = [
        ("AES-ZIP", ["a", "-tzip", "-p" + password, "-mem=AES256", aes_zip, *files]),
        ("ZipCrypto-ZIP", ["a", "-tzip", "-p" + password, "-mem=ZipCrypto", crypt_zip, *files]),
        ("7zAES", ["a", "-t7z", "-p" + password, "-mhe=on", seven, *files]),
    ]
    for label, args in commands:
        r = run_7z(args, cwd=src)
        expect(r.returncode == 0, f"failed to create {label} fixture", r)

    backup = newdir("encryption_original")
    for p in (aes_zip, crypt_zip, seven):
        shutil.copy2(p, backup / p.name)
    before = snapshot(base)

    # Dry-run must not touch encrypted archives, even with the correct password.
    r = run_tool(["--dry-run", "-p", password, base])
    expect_ok(r, "encrypted dry-run")
    expect(snapshot(base) == before, "encrypted dry-run modified archives")

    password_file = WORK / "password_bom_crlf.txt"
    wb(password_file, b"\xef\xbb\xbf" + password.encode("utf-8") + b"\r\nthis line is ignored\r\n")
    r = run_tool(["--password-file", password_file, base])
    expect_ok(r, "encrypted password-file run")
    expect("文本转码 6 个" in r.out and "压缩包重打包 3 个" in r.out, "encryption counts wrong", r)
    expect(names_in(base) == ["aes.zip", "enc.7z", "zipcrypt.zip"], f"encrypted archive names changed: {names_in(base)}")

    def check_listing(arc, need_method):
        lr = run_7z(["l", "-slt", "-sccUTF-8", "-p" + password, arc])
        expect(lr.returncode == 0 and need_method in lr.out,
               f"encryption/method not preserved in {arc.name}: wanted {need_method!r}", lr)

    check_listing(aes_zip, "AES-256")
    check_listing(crypt_zip, "ZipCrypto")
    check_listing(seven, "7zAES")

    for arc in (aes_zip, crypt_zip, seven):
        t = run_7z(["t", "-p" + password, arc])
        expect(t.returncode == 0, f"archive integrity check failed with password: {arc.name}", t)
        t = run_7z(["t", arc])
        expect(t.returncode != 0, f"archive should still require password: {arc.name}", t)
        out = newdir("encryption_extract_" + arc.suffix[1:])
        x = run_7z(["x", "-y", "-p" + password, f"-o{out}", arc])
        expect(x.returncode == 0, f"cannot extract encrypted {arc.name}", x)
        expect_utf8(out / "说明.txt", "秘密的中文内容。\n", arc.name)
        expect_utf8(out / "子目录" / "数据.txt", "子目录秘密内容。\n", arc.name)
        expect((out / "二进制.bin").read_bytes() == binary, f"binary changed in encrypted {arc.name}")

    for arc in (aes_zip, crypt_zip):
        with zipfile.ZipFile(arc) as z:
            infos = {i.filename.rstrip("/"): i for i in z.infolist()}
            expect("说明.txt" in infos and "子目录/数据.txt" in infos, f"encrypted ZIP entries wrong: {list(infos)}")
            for name, info in infos.items():
                expect(bool(info.flag_bits & 0x800), f"encrypted ZIP entry lacks UTF-8 flag: {name}")
                # Directory entries are stored unencrypted; file payloads must stay encrypted.
                if not info.is_dir():
                    expect(bool(info.flag_bits & 0x1), f"encrypted ZIP entry is not marked encrypted: {name}")
    no_temp_debris(base)

    # The short -p option must work too, on fresh copies.
    short_dir = newdir("encryption_short_p")
    for p in (backup / "aes.zip", backup / "enc.7z"):
        shutil.copy2(p, short_dir / p.name)
    r = run_tool(["-p", password, short_dir])
    expect_ok(r, "encrypted short -p run")
    expect("压缩包重打包 2 个" in r.out, "short -p did not repack encrypted archives", r)

    # Wrong or missing password: non-zero, actionable error, originals byte-identical.
    wrong_dir = newdir("encryption_wrong")
    for p in (backup / "aes.zip", backup / "zipcrypt.zip", backup / "enc.7z"):
        shutil.copy2(p, wrong_dir / p.name)
    wrong_before = snapshot(wrong_dir)
    r = run_tool(["-p", wrong, wrong_dir])
    expect(r.returncode == 1 and "错误 3 个" in r.out, "wrong password should fail for all 3 archives", r)
    expect("密码错误" in r.err or "无法解密" in r.err, "wrong-password error is not actionable", r)
    expect(snapshot(wrong_dir) == wrong_before, "wrong password modified an archive")
    no_temp_debris(wrong_dir)

    nopwd_dir = newdir("encryption_no_password")
    shutil.copy2(backup / "enc.7z", nopwd_dir / "enc.7z")
    nopwd_before = snapshot(nopwd_dir)
    r = run_tool([nopwd_dir])
    expect(r.returncode == 1 and "已加密，需要密码" in r.err, "missing password error is not actionable", r)
    expect(snapshot(nopwd_dir) == nopwd_before, "missing password modified an archive")
    no_temp_debris(nopwd_dir)


def test_concurrency_and_config():
    base = newdir("concurrency_base")
    fixture_smoke(base)
    for i in range(24):
        line = f"ASCII bulk file #{i:02d} for buffered conversion.\n".encode("ascii")
        wb(base / "bulk" / f"bulk_{i:02d}.txt", line * 2500)

    single = newdir("concurrency_single")
    multi = newdir("concurrency_multi")
    shutil.copytree(base, single, dirs_exist_ok=True)
    shutil.copytree(base, multi, dirs_exist_ok=True)

    r1 = run_tool(["--threads", "1", "--verbose", single], timeout=120)
    r4 = run_tool(["--threads", "4", "--buffer-memory-mb", "1", "--verbose", multi], timeout=120)
    expect_ok(r1, "single-thread run")
    expect_ok(r4, "four-thread buffered run")
    expect("线程模式=single" in r1.out and "工作线程=1" in r1.out, "wrong single-thread diagnostics", r1)
    expect("线程模式=fixed" in r4.out and "工作线程=4" in r4.out
           and "内存写缓冲=1 MiB" in r4.out, "wrong fixed-thread diagnostics", r4)
    expect("内存批" not in r1.out + r1.err, "single-thread path unexpectedly used batching", r1)
    expect((r4.out + r4.err).count("内存批") >= 2,
           "small buffer should have flushed at least two batches", r4)
    expect(snapshot(single) == snapshot(multi),
           "four-thread buffered output differs from single-thread output")
    expect("扫描 40 个文件，文本转码 36 个，名称修复 4 个，压缩包重打包 0 个，跳过 0 个，错误 0 个" in r4.out,
           "unexpected multi-thread summary", r4)
    no_temp_debris(multi)

    # A w2lfix.conf beside the executable is loaded automatically.
    app = newdir("config_auto_exe")
    app_exe = app / "w2lfix.exe"
    shutil.copy2(EXE, app_exe)
    (app / "w2lfix.conf").write_text(
        "[w2lfix]\n# auto-loaded test config\nthread_mode = fixed\n"
        "worker_threads = 2\nbuffer_memory_mb = 3\n", encoding="utf-8")
    ra = run_tool(["--verbose", "--dry-run", base], exe=app_exe)
    expect_ok(ra, "auto config load")
    for needle in ("线程模式=fixed", "工作线程=2", "内存写缓冲=3 MiB"):
        expect(needle in ra.out, f"auto-loaded config not reflected: {needle}", ra)

    # Command line wins over the config even when it appears before --config.
    rext = newdir("config_external")
    ext = rext / "custom.conf"
    ext.write_text(
        "\ufeff[w2lfix]\n; explicit UTF-8 BOM config\nthread_mode = single\n"
        "worker_threads = 9\nbuffer_memory_mb = 5\n", encoding="utf-8")
    re = run_tool(["--verbose", "--dry-run", "--config", ext, base])
    expect_ok(re, "explicit config load")
    for needle in ("线程模式=single", "工作线程=1", "内存写缓冲=5 MiB"):
        expect(needle in re.out, f"explicit config not reflected: {needle}", re)

    ro = run_tool(["--threads", "3", "--buffer-memory-mb", "4", "--verbose", "--dry-run",
                   "--config", ext, base])
    expect_ok(ro, "command line config override")
    for needle in ("线程模式=fixed", "工作线程=3", "内存写缓冲=4 MiB"):
        expect(needle in ro.out, f"command line did not override config: {needle}", ro)

    rc = run_tool(["--thread-mode", "single", "--verbose", "--dry-run", base], exe=app_exe)
    expect_ok(rc, "command line thread-mode overrides auto config")
    expect("线程模式=single" in rc.out and "工作线程=1" in rc.out
           and "内存写缓冲=3 MiB" in rc.out, "thread-mode override did not keep other config", rc)

    # Bad or missing config files must fail before touching any input.
    bad = rext / "bad.conf"
    bad.write_text("thread_mode = warp\n", encoding="utf-8")
    rb = run_tool(["--config", bad, "--dry-run", base])
    expect(rb.returncode == 2 and "thread_mode 无效" in rb.err, "invalid config was not rejected", rb)
    missing = rext / "missing.conf"
    rm = run_tool(["--config", missing, "--dry-run", base])
    expect(rm.returncode == 2 and "配置文件不存在或无法访问" in rm.err, "missing config not reported", rm)
    badnum = rext / "badnum.conf"
    badnum.write_text("worker_threads = 0\n", encoding="utf-8")
    rn = run_tool(["--config", badnum, "--dry-run", base])
    expect(rn.returncode == 2 and "worker_threads" in rn.err, "out-of-range worker_threads accepted", rn)
    for opt, value in (("--threads", "65"), ("--thread-mode", "nonsense"), ("--buffer-memory-mb", "0")):
        rr = run_tool([opt, value, "--dry-run", base])
        expect(rr.returncode == 2 and ("需要" in rr.err or "未知的线程模式" in rr.err),
               f"invalid {opt} value accepted", rr)


def main():
    rmtree_force(WORK)
    WORK.mkdir(parents=True)
    tests = {
        "cli": test_cli_basics,
        "single_dash": test_single_dash_long_options,
        "smoke": test_smoke_inplace,
        "flags": test_flags_and_output,
        "bom": test_bom_default,
        "legacy_zip": test_legacy_zip,
        "collision": test_nested_markers_and_collision,
        "formats": test_archive_formats,
        "encryption": test_encrypted_archives,
        "concurrency": test_concurrency_and_config,
    }
    wanted = sys.argv[1:] or list(tests)
    failed = 0
    for name in wanted:
        if name not in tests:
            print(f"unknown test {name}; available: {list(tests)}")
            return 2
        print(f"== {name} ==", flush=True)
        t0 = time.time()
        try:
            tests[name]()
            print(f"PASS {name} ({time.time()-t0:.1f}s)", flush=True)
        except Exception:
            failed += 1
            print(f"FAIL {name} ({time.time()-t0:.1f}s)", flush=True)
            traceback.print_exc()
    print(f"RESULT: {len(wanted)-failed}/{len(wanted)} passed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
