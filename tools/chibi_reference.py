"""Writes PyTorch's stages of chibi-tts and chibi-yomi to models/reference/{tts,yomi}, for tests/.

    uv run tools/chibi_reference.py [--header tests/chibi_app/main/utterances.h]

Runs reference/*/dump.py of a pinned chibi-runtime in its own environments (a PyTorch download the first time).
--header writes the utterances as C, for tests/chibi_app.
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "components/p4_tts/tools"))
import models  # noqa: E402

REPOSITORY = "https://github.com/simulacra-inc/chibi-runtime"
COMMIT = "5108208f8384fe90f5bcc4cec58a6d9a9b08fb5d"
models.MODELS = ROOT / "models"
CLONE = models.MODELS / "chibi-runtime"
DUMPS = models.MODELS / "reference" / "tts"
YOMI = models.MODELS / "reference" / "yomi"
SENTENCES = ROOT / "tests/sentences.txt"
EXTRAS = ROOT / "tools/chibi_yomi_extras.py"


def run(*command, cwd):
    subprocess.run(command, cwd=cwd, check=True)


def dump():
    models.chibi_tts()
    models.chibi_yomi()
    models.fetch("lk_text", "english")
    if not (CLONE / ".git").exists():
        CLONE.mkdir(parents=True, exist_ok=True)
        run("git", "init", "-q", cwd=CLONE)
        run("git", "fetch", "-q", "--depth", "1", REPOSITORY, COMMIT, cwd=CLONE)
        run("git", "checkout", "-q", "FETCH_HEAD", cwd=CLONE)
    if len(list(DUMPS.glob("*/meta.json"))) < 6:
        DUMPS.mkdir(parents=True, exist_ok=True)
        run("uv", "run", "python", "dump.py", models.MODELS / "chibi-tts-small", DUMPS, cwd=CLONE / "reference" / "tts")
    done = YOMI / "extras.json"
    if not done.exists() or done.stat().st_mtime < max(f.stat().st_mtime for f in (SENTENCES, EXTRAS)):
        yomi = models.MODELS / "chibi-yomi"
        run("uv", "run", "python", "dump.py", yomi, YOMI, SENTENCES, "--words", yomi / "words.tsv",
            cwd=CLONE / "reference" / "yomi")
        run("uv", "run", "python", EXTRAS, YOMI, cwd=CLONE / "reference" / "tts")


def header():
    rows = []
    for folder in sorted(DUMPS.glob("*/")):
        meta = json.loads((folder / "meta.json").read_text())
        ids, pitch = (np.load(folder / f"{name}.npy").tolist() for name in ("ids", "stress"))
        rows.append((folder.name, ids, pitch, meta))
    # A longer one: the attention's work grows with the square of the length.
    plain = {"voice_index": 0, "speed": 1.0, "pitch_shift": 0.0, "pitch_range": 1.0}
    parts = [rows[4], rows[2], rows[1]]
    ids = parts[0][1][:-1] + parts[1][1][1:-1] + parts[2][1][1:]
    pitch = parts[0][2][:-1] + parts[1][2][1:-1] + parts[2][2][1:]
    rows.append(("6-long", ids, pitch, plain))
    lines = ["/* Made by tools/chibi_reference.py --header: phoneme ids and pitch marks from chibi-runtime's",
             " * reference/tts/dump.py (Apache-2.0). */", "static const utterance_t UTTERANCES[] = {"]
    for name, ids, pitch, meta in rows:
        lines += [f'    {{ "{name}", {len(ids)},', f"      {{ {', '.join(map(str, ids))} }},",
                  f"      {{ {', '.join(map(str, pitch))} }},",
                  f"      {{ {meta['voice_index']}, {meta['speed']}f, {meta['pitch_shift']}f, {meta['pitch_range']}f, 0, 1.0f }} }},"]
    return "\n".join([*lines, "};", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--header", type=Path)
    args = parser.parse_args()
    dump()
    if args.header:
        args.header.write_text(header())


if __name__ == "__main__":
    main()
