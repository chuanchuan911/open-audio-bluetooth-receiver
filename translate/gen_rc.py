#!/usr/bin/env python3
"""Compile all translate/source/*.po files into .ymo binaries and generate translate/generated/translate.rc."""
import pathlib
import sys
from po2ymo import po2ymo

# Ordered mapping of locale file stem -> Windows RC LANGUAGE directive
LANGUAGES = [
    ("zh_CN", "LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED"),
    ("zh_TW", "LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL"),
    ("ja_JP", "LANG_JAPANESE, SUBLANG_DEFAULT"),
    ("ko_KR", "LANG_KOREAN, SUBLANG_DEFAULT"),
    ("de_DE", "LANG_GERMAN, SUBLANG_GERMAN"),
    ("fr_FR", "LANG_FRENCH, SUBLANG_FRENCH"),
    ("es_ES", "LANG_SPANISH, SUBLANG_SPANISH_MODERN"),
    ("ru_RU", "LANG_RUSSIAN, SUBLANG_DEFAULT"),
]


def main() -> int:
    translate_dir = pathlib.Path(__file__).resolve().parent
    src_dir = translate_dir / "source"
    gen_dir = translate_dir / "generated"
    gen_dir.mkdir(parents=True, exist_ok=True)

    rc_lines = [
        '#include "../../targetver.h"',
        '#include "windows.h"',
        "",
    ]

    for code, win_lang in LANGUAGES:
        po_path = src_dir / f"{code}.po"
        ymo_path = gen_dir / f"{code}.ymo"
        if not po_path.exists():
            print(f"ERROR: missing translation file {po_path}", file=sys.stderr)
            return 1
        with open(po_path, "rb") as fin, open(ymo_path, "wb") as fout:
            po2ymo(fin, fout)
        print(f"  {code:<6} -> {ymo_path.stat().st_size} bytes")
        rc_lines.append(f"LANGUAGE {win_lang}")
        rc_lines.append(f'1 YMO "{code}.ymo"')

    rc_path = gen_dir / "translate.rc"
    rc_path.write_text("\n".join(rc_lines) + "\n", encoding="utf-8")
    print(f"  Generated {rc_path.name} ({len(LANGUAGES)} languages + built-in English)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
