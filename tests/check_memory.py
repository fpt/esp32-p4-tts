# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "safetensors"]
# ///
"""Builds check_memory.c with the address sanitizer and runs it: odd texts, and memory that runs out.

    uv run tests/check_memory.py english|japanese|german [memory]

With "memory" it is the memory sanitizer, which finds what is read before anything has set it: on Linux only, with clang (CLANG=<path>).

A program of its own, since the sanitizer can't be loaded into Python. Needs the models that make check fetches.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from sanitized import CHIBI, COMPONENT, KITTEN, ROOT, build, leokani_text

sys.path.insert(0, str(COMPONENT / "tools"))
import models           # noqa: E402

MODELS = {"english": ["leokani-text.bin"], "japanese": ["chibi-yomi-q8.bin", "chibi-tts-q8.bin"]}


def main():
    language, sanitizer = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "address"
    cc = "cc" if sanitizer == "address" else os.environ.get("CLANG", "clang")
    with tempfile.TemporaryDirectory() as folder:
        program = Path(folder) / "check_memory"
        build(program, [ROOT / "tests/check_memory.c", leokani_text(folder), *(CHIBI / "src").glob("*.c"), *(KITTEN / "src").glob("*.c")], folder,
              cc, sanitizer=sanitizer)
        files = [ROOT / "models" / name for name in MODELS[language]] if language in MODELS else [models.kitten_file(language)]
        result = subprocess.run([program, language, *files])
    sys.exit(1 if result.returncode else 0)


if __name__ == "__main__":
    main()
