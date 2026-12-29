# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "safetensors"]
# ///
"""Builds check_memory.c with the address sanitizer and runs it: odd texts, and memory that runs out.

    uv run tests/check_memory.py english|japanese|german

A program of its own, since the sanitizer can't be loaded into Python. Needs the models that make check fetches.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPONENT = ROOT / "components/p4_tts"
LEOKANI, CHIBI, KITTEN = COMPONENT / "third_party/leokani/src/text", COMPONENT / "chibi", COMPONENT / "kitten"
MODELS = {"english": ["leokani-text.bin"], "japanese": ["chibi-yomi-q8.bin", "chibi-tts-q8.bin"]}
sys.path.insert(0, str(COMPONENT / "tools"))
import models           # noqa: E402


def main():
    language = sys.argv[1]
    # A variable that nothing has set is a wild pointer, not what the stack happens to hold.
    check = ["-O1", "-fno-omit-frame-pointer", "-ftrivial-auto-var-init=pattern", "-fsanitize=address,undefined",
             "-fno-sanitize-recover=undefined"]
    flags = ["-std=gnu11", "-g", "-I", LEOKANI,
             *(part for root in (CHIBI, KITTEN) for folder in ("include", "src") for part in ("-I", root / folder))]
    ours = ["-Wall", "-Wextra", "-Werror", "-Wno-sign-compare"]
    sources = [(ROOT / "tests/check_memory.c", ours), (LEOKANI / "lk_text.c", [f"-D{f}=test_{f}" for f in ("malloc", "calloc", "realloc")])]
    sources += [(file, ours) for file in [*(CHIBI / "src").glob("*.c"), *(KITTEN / "src").glob("*.c")]]
    with tempfile.TemporaryDirectory() as folder:
        jobs = [(Path(folder) / f"{file.stem}.o", file, more) for file, more in sources]
        # The products don't depend on the text, and are most of the work.
        options = lambda file: ["-O3"] if file.stem.endswith("_kernels") else check
        building = [subprocess.Popen(["cc", *flags, *options(file), *more, "-c", file, "-o", out]) for out, file, more in jobs]
        if any([job.wait() for job in building]):
            sys.exit("doesn't compile")
        program = Path(folder) / "check_memory"
        subprocess.run(["cc", *check, "-o", program, *(out for out, _, _ in jobs), "-lm"], check=True)
        files = [ROOT / "models" / name for name in MODELS[language]] if language in MODELS else [models.kitten_file(language)]
        result = subprocess.run([program, language, *files])
    sys.exit(1 if result.returncode else 0)


if __name__ == "__main__":
    main()
