# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""Compares components/chibi's reader with PyTorch's stages, and the text rules with Python's.

    uv run components/chibi/test/check_yomi.py MODEL.bin DUMPS [--allow N] [-v]

DUMPS comes from tools/chibi_reference.py. Fails if more than N sentences get other phonemes or pitch marks, or a rule
differs.
"""
import argparse
import ctypes as C
import json
import sys
from pathlib import Path

import host
import numpy as np


class Debug(C.Structure):
    _fields_ = [(n, C.c_void_p) for n in ("encoded", "logits", "fall", "boundary", "long", "kana")]
    _fields_ += [(n, C.c_int) for n in ("characters", "moras", "kanas")]


def rules(lib, yomi, extras):
    """The number of texts whose NFKC or sentences differ"""
    bad = 0
    out = (C.c_uint32 * 4096)()
    for text, want in extras["normalized"]:
        got = "".join(map(chr, out[: lib.host_normalize(yomi, text.encode(), out, 4096)]))
        if got != want:
            bad += 1
            print(f"NFKC of {text!r}:\n  {got!r}\n  {want!r}")
    for text, want in extras["split"]:
        n = lib.host_sentences(text.encode(), out, 2000)
        got = [text[out[2 * i] : out[2 * i + 1]] for i in range(n)]
        if ["".join(g.split()) for g in got] != ["".join(w.split()) for w in want]:
            bad += 1
            print(f"sentences of {text!r}:\n  {got}\n  {want}")
    return bad


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("model", type=Path)
    parser.add_argument("dumps", type=Path)
    parser.add_argument("--allow", type=int, default=0)
    parser.add_argument("-v", action="store_true")
    args = parser.parse_args()
    lib = host.build()
    lib.chibi_yomi_read.argtypes = [C.c_void_p, C.c_char_p, C.c_void_p, C.c_void_p, C.c_int]
    lib.chibi_yomi_set_debug.argtypes = [C.c_void_p, C.POINTER(Debug)]
    lib.host_normalize.argtypes = [C.c_void_p, C.c_char_p, C.c_void_p, C.c_int]
    lib.host_sentences.argtypes = [C.c_char_p, C.c_void_p, C.c_int]
    model = host.aligned(args.model.read_bytes())
    yomi = lib.host_open_yomi(model.ctypes.data, len(model))
    if not yomi:
        sys.exit(f"{args.model} doesn't open")
    meta = json.loads((args.dumps / "meta.json").read_text())
    extras = json.loads((args.dumps / "extras.json").read_text())
    want = {n: np.load(args.dumps / f"{n}.npy") for n in ("encoded", "log_probs", "fall", "boundary", "long",
                                                           "char_offsets", "mora_offsets")}
    d, k, tokens = want["encoded"].shape[1], meta["k"], want["log_probs"].shape[1]
    got = {"encoded": np.zeros((512, d), np.float32), "logits": np.zeros((512 * k, tokens), np.float32),
           "fall": np.zeros((3072, 2), np.float32), "boundary": np.zeros((3072, 3), np.float32),
           "long": np.zeros((3072, 2), np.float32), "kana": np.zeros(3072, np.uint16)}
    debug = Debug(**{n: a.ctypes.data for n, a in got.items()})
    lib.chibi_yomi_set_debug(yomi, C.byref(debug))
    ids, pitch = np.zeros(8192, np.uint8), np.zeros(8192, np.uint8)
    other, kana_other, quality, compared = [], 0, [], 0
    for i, row in enumerate(meta["sentences"]):
        n = lib.chibi_yomi_read(yomi, row["text"].encode(), ids.ctypes.data, pitch.ctypes.data, len(ids))
        expected = extras["read"][i]
        if row["words"]:
            continue            # words with given readings: not in our port
        if expected is None:
            # The reference refuses what we read as far as possible; only its longest text must be refused.
            if (row["error"] or {}).get("in") == "char_ids" and n >= 0:
                other.append((row, "read, though too long"))
            continue
        compared += 1
        t0, t1 = want["char_offsets"][i : i + 2]
        kana = "".join(map(chr, got["kana"][: debug.kanas]))
        if debug.characters != t1 - t0:
            other.append((row, f"{debug.characters} characters, not {t1 - t0}"))
            continue
        quality.append(host.snr(got["encoded"][: t1 - t0], want["encoded"][t0:t1]))
        kana_other += kana != row["kana"]
        if n != len(expected[0]) or ids[:n].tolist() != expected[0] or pitch[:n].tolist() != expected[1]:
            other.append((row, f"kana {kana}" if kana != row["kana"] else "the same kana, other accents or symbols"))
    for row, why in other:
        print(f"{row['text'][:60]}\n  {why[:160]}\n  want {row['tokens'][:160]}")
        if args.v:
            print(f"  {ids[:n].tolist()}\n  {expected}")
    bad = rules(lib, yomi, extras)
    print(f"{compared} sentences: {len(other)} read otherwise, {kana_other} of them with other kana; the characters' vectors "
          f"{min(quality):.0f} to {max(quality):.0f} dB; {bad} texts with other rules")
    sys.exit(len(other) > args.allow or bad > 0)


if __name__ == "__main__":
    main()
