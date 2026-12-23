#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Regenerate src/korean_frequency_data.inc for the EUC-KR detector.

The application embeds a small frequency table in its executable, so it does
not need Python or wordfreq at runtime.  This development-time helper uses the
optional third-party ``wordfreq`` package to rebuild that table:

    python -m pip install wordfreq
    python tools/gen_korean_data.py            # overwrite src/korean_frequency_data.inc
    python tools/gen_korean_data.py --check    # verify the checked-in table

The generated statistics are hints for telling natural Korean apart from the
coincidental Hangul produced when GBK Chinese bytes are decoded as EUC-KR.
"""
from __future__ import annotations

import argparse
import sys
from collections import Counter
from pathlib import Path

WORD_COUNT = 50_000
SYLLABLE_COUNT = 300
BIGRAM_COUNT = 8_000
WRAP = 50
HERE = Path(__file__).resolve().parent
DEFAULT_OUTPUT = HERE.parent / "src" / "korean_frequency_data.inc"


def build_table() -> tuple[str, str, str]:
    try:
        from importlib.metadata import version
        from wordfreq import top_n_list
    except ImportError as exc:
        raise SystemExit(
            "缺少开发依赖 wordfreq。请先运行: python -m pip install wordfreq"
        ) from exc

    words = top_n_list("ko", WORD_COUNT)
    if not words:
        raise SystemExit("wordfreq 没有返回韩语词频数据，无法生成表。")

    syllable_weights: Counter[str] = Counter()
    bigram_weights: Counter[tuple[str, str]] = Counter()
    for rank, word in enumerate(words):
        # Diminishing weight keeps common words dominant without letting the
        # long tail of rare words distort the tables.
        weight = 1.0 / (rank + 10)
        run: list[str] = []
        for ch in word + " ":
            if "\uac00" <= ch <= "\ud7a3":
                run.append(ch)
                syllable_weights[ch] += weight
                if len(run) >= 2:
                    bigram_weights[(run[-2], run[-1])] += weight
            else:
                run = []

    syllables = "".join(ch for ch, _ in syllable_weights.most_common(SYLLABLE_COUNT))
    bigrams = "".join(a + b for (a, b), _ in bigram_weights.most_common(BIGRAM_COUNT))
    if len(syllables) != SYLLABLE_COUNT or len(bigrams) != BIGRAM_COUNT * 2:
        raise SystemExit(
            f"wordfreq 返回的数据不足: 音节 {len(syllables)}, 双音节字符 {len(bigrams)}"
        )
    return version("wordfreq"), syllables, bigrams


def render_array(name: str, value: str) -> list[str]:
    lines = [f"static const wchar_t {name}[] ="]
    chunks = [value[i : i + WRAP] for i in range(0, len(value), WRAP)]
    for i, chunk in enumerate(chunks):
        ending = ";" if i == len(chunks) - 1 else ""
        lines.append(f'    L"{chunk}"{ending}')
    return lines


def render_table(version_text: str, syllables: str, bigrams: str) -> str:
    lines = [
        f"// Generated from wordfreq {version_text} Korean top_n_list(50000), weighted by (rank+10)^-1.",
        "// The first table holds the 300 most frequent Hangul syllables; the second",
        "// holds the 8000 most frequent adjacent syllable pairs within words.",
        "// These are statistical language hints, not a dictionary or a hard lexicon.",
        "// Regenerate with tools/gen_korean_data.py (requires the optional wordfreq package).",
    ]
    lines += render_array("kFrequentKoreanSyllables", syllables)
    lines.append("")
    lines += render_array("kFrequentKoreanBigrams", bigrams)
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT,
                        help="output path (default: src/korean_frequency_data.inc)")
    parser.add_argument("--check", action="store_true",
                        help="compare the generated table with the output file without writing")
    args = parser.parse_args()
    output = args.output.resolve()
    content = render_table(*build_table())
    if args.check:
        if not output.exists():
            print(f"missing file: {output}", file=sys.stderr)
            return 1
        current = output.read_text(encoding="utf-8")
        if current != content:
            print(f"Korean frequency table is out of date: {output}", file=sys.stderr)
            return 1
        print(f"Korean frequency table is up to date: {output}")
        return 0
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(content, encoding="utf-8", newline="\n")
    print(f"wrote {output} ({len(content.encode('utf-8'))} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
