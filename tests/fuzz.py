# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "safetensors"]
# ///
"""Searches for texts that break what turns text into phonemes, with libFuzzer and the sanitizers (fuzz.c).

    uv run tests/fuzz.py TARGET [--seconds 60]      # english, japanese, japanese-rules or kitten
    uv run tests/fuzz.py TARGET INPUT...            # only these inputs, such as one that failed
    uv run tests/fuzz.py TARGET --sanitizer memory  # finds what is read before anything has set it: on Linux only

What it learns is kept in models/fuzz/TARGET, and an input that fails in fuzz-failures/. Once that is fixed, move it to
tests/fuzz_inputs/TARGET: every run begins with those. Needs a clang with libFuzzer (on a Mac: brew install llvm), or CLANG=<path>.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from sanitized import CHIBI, COMPONENT, KITTEN, ROOT, build, leokani_text

sys.path.insert(0, str(COMPONENT / "tools"))
import models           # noqa: E402

TARGETS = {     # the longest input that the fuzzer makes, in bytes: shorter ones run faster. Those below may be longer.
    "english": 1000,
    "japanese": 120,
    "japanese-rules": 2000,
    "kitten": 1000,
}
SEEDS = [
    "", "Hello there. How are you?", "Dr. Okafor (e.g.) paid $3.50 on 3/14 at 7:45 AM... \"Really?!\" she - the CEO's wife - asked.",
    "a" + "!" * 1000, "a" + ".,\u201d" * 200, "\u1680", "\u1680a\u1680 \u3002\u1680", "w" * 1500, "word " * 300, " " * 700 + "a.", "\n" * 50 + "|---|\n",
    "to abs or not", "We saw a am man. He was am again.", "to aap or not; the am is here, to acv or not",       # read with a later one of their alternates
    "\u3053\u3093\u306b\u3061\u306f\u3002\u4eca\u65e5\u306f\u6674\u308c\u3067\u3059\u3002", "Wi-Fi\u306b\u63a5\u7d9a\u3002128 GB\u30013kg\u3001\uff11\uff0e\uff15\u500d\uff01", "\u300c\u884c\u3053\u3046\uff01\u300d\u3068\uff08\u5f7c\uff09\u306f\u2026\u3002",
    "\uff8a\uff9f\uff8b\uff9f\u337b\u3314\u3322\u337f\u2460", "\u30fc\u30fc\u3063\u30f5\u30f6\u3041\u309b\u3099", "\U0001f600\U0001f469\u200d\U0001f4bb\U0001f1ef\U0001f1f5", "e\u0301\u0302\u0303 n\u0303\u0300", "\u05e9\u05dc\u05d5\u05dd \u0645\u0631\u062d\u0628\u0627 \u202eabc\u202c",
    "Il a dit : \u00ab Viens ! \u00bb Puis z.B. am 3. Mai, usw.", "h\u02c8alo\u02d0! t\u0361s a^\u026a (en)k\u02c8a(de) \u0361", "\u200b\ufeff\u2028\u00a0\u3000", "\ud55c\uad6d\uc5b4 \u4e2d\u6587",
]
PIECES = ["to abs or", " a am man", " tear", "Dr. ", "e.g.", "$3.50", "7:45", "1,250", "...", "?!", "\u1680", "\u3000", "\u00a0", "\u2028", "\ufeff", "\u0301", "\u0361", "\u3099", "\u309a", "\u3002", "\u3001", "\uff0e", "\uff01", "\u2026",
          "\u300c", "\u300d", "\u30fc", "\u3063", "\u30f6", "\uff76\uff9e", "\u337b", "kg", "GB", "Wi-Fi", "\u00ab", "\u00bb", "\u201e", "\u201c", "\u201d", "\u2014", "(en)", "^", "\n", "\r\n", "*", "|"]


def clang():
    for path in (os.environ.get("CLANG"), "/opt/homebrew/opt/llvm/bin/clang", "/usr/local/opt/llvm/bin/clang", shutil.which("clang")):
        if path and Path(path).exists():
            return path
    sys.exit("no clang")


def model(target):
    if target == "english":
        models.fetch("lk_text", "english")
        return models.MODELS / "leokani-text.bin"
    if target == "kitten":
        return models.kitten_file("german")
    file = models.MODELS / "chibi-yomi-q8.bin"
    models.chibi_yomi()
    return file


def compile_target(target, program, folder, sanitizer):
    sources = [ROOT / "tests/fuzz.c"]
    if target == "english":
        sources += [leokani_text(folder), COMPONENT / "src/english_text.c"]
    else:
        sources += [*(CHIBI / "src").glob("*.c"), *((KITTEN / "src").glob("*.c") if target == "kitten" else [])]

    def options(file):
        """The fuzzer looks for new paths in what handles text only: the networks don't branch on it."""
        text = file.stem.endswith(("_text", "_yomi")) or file.stem == "fuzz"
        return [f"-DTARGET={target.upper().replace('-', '_')}", "-Wno-unused", *(["-fsanitize=fuzzer-no-link"] if text else [])]
    build(program, sources, folder, clang(), options, ["-fsanitize=fuzzer"], sanitizer)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("target", choices=TARGETS)
    parser.add_argument("inputs", nargs="*", type=Path)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--sanitizer", choices=["address", "memory"], default="address")
    args = parser.parse_args()
    learned, failures = ROOT / "models/fuzz" / args.target, ROOT / "fuzz-failures"
    known = ROOT / "tests/fuzz_inputs" / args.target
    for folder in (learned, failures):
        folder.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "FUZZ_MODEL": str(model(args.target))}
    with tempfile.TemporaryDirectory() as folder:
        program, seeds = Path(folder) / "fuzz", Path(folder) / "seeds"
        compile_target(args.target, program, folder, args.sanitizer)
        seeds.mkdir()
        lines = (ROOT / "tests/sentences.txt").read_text().splitlines()[::6]
        for i, text in enumerate(SEEDS + lines):
            (seeds / str(i)).write_text(text)
        words = Path(folder) / "words"
        words.write_text("".join('"' + "".join(f"\\x{b:02X}" for b in piece.encode()) + '"\n' for piece in PIECES))
        command = [program, f"-artifact_prefix={failures}/{args.target}-", f"-max_len={TARGETS[args.target]}", "-timeout=25", "-rss_limit_mb=3000"]
        if args.inputs:
            sys.exit(1 if subprocess.run([*command, *args.inputs], env=env).returncode else 0)
        # First all that we have, whatever the time: what failed before must not fail again.
        first = [*(known.glob("*") if known.exists() else []), *seeds.iterdir()]
        result = subprocess.run([*command, *first], env=env, stderr=subprocess.PIPE, text=True, errors="replace")
        if result.returncode:       # libFuzzer keeps only inputs that it has made
            print(result.stderr[-8000:], file=sys.stderr)
            running = re.findall(r"^Running: (.*)$", result.stderr, re.M)
            if running:
                kept = failures / f"{args.target}-known-{Path(running[-1]).name}"
                shutil.copy(running[-1], kept)
                print(f"failed: {kept}", file=sys.stderr)
            sys.exit(1)
        folders = [learned, seeds, *([known] if known.exists() else [])]
        result = subprocess.run([*command, f"-max_total_time={args.seconds}", f"-dict={words}", "-print_final_stats=1", "-verbosity=1", *folders], env=env)
    sys.exit(1 if result.returncode else 0)


if __name__ == "__main__":
    main()
