"""Sharper text at large output sizes (runtime/sharp_text.c, sharp_text_draw.c): draws glyphs of the font the menu ships
(runtime/ui/fonts) through a stand-in for the game's glyph cache and compares the larger sheet with the game's.

    python tests/sharp_text_check.py --cc clang
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cc', default=shutil.which('clang') or r'C:\msys64\ucrt64\bin\clang.exe')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='sharp-text-') as temp:
        (Path(temp) / 'layout.h').write_text('#define MOD_MAIN_BASE 0x7100000000ull\n')   # gen.py writes the real one
        exe = Path(temp) / 'check.exe'
        subprocess.run([args.cc, '-O2', '-std=gnu11', '-march=x86-64-v3', '-Wall', '-Wextra', '-UNDEBUG',
                        '-I', str(ROOT / 'runtime'), '-I', temp,
                        str(Path(__file__).with_suffix('.c')), '-lm', '-o', str(exe)], check=True)
        subprocess.run([str(exe), str(ROOT / 'runtime/ui/fonts/Roboto-Medium.ttf')], check=True)


if __name__ == '__main__':
    main()
