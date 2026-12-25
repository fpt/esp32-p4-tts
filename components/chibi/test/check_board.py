"""Has the board read sentences.txt and compares its phonemes and pitch marks with the host's.

    uv run components/chibi/test/check_board.py PORT MODEL.bin
"""
import subprocess
import sys
from pathlib import Path

import host

HERE = Path(__file__).resolve().parent


def main():
    port, model = sys.argv[1:]
    sentences = (HERE / "sentences.txt").read_text().splitlines()
    reader = host.Reader(Path(model))
    out = subprocess.run([sys.executable, HERE.parents[2] / "tools/board.py", port, *(f"read {s}" for s in sentences)],
                         capture_output=True).stdout.decode("utf-8", "replace")
    board = [[line.split()[1] for line in part.splitlines() if line.startswith("symbols ")]
             for part in out.split("> read ")[1:]]
    if len(board) != len(sentences):
        sys.exit(f"the board read {len(board)} of {len(sentences)} sentences:\n{out[-500:]}")
    other = [s for s, got in zip(sentences, board)
             if got != ["".join(f"{i:02x}{p}" for i, p in zip(*u)) for u in reader.read(s)]]
    print(f"{len(sentences)} sentences, {len(other)} read otherwise by the board", *other, sep="\n  ")
    sys.exit(bool(other))


if __name__ == "__main__":
    main()
