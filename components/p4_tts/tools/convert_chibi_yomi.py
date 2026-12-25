"""Converts the chibi-yomi checkpoint and its English dictionary to the file the Japanese engine reads.

    uv run --with numpy --with safetensors tools/convert_chibi_yomi.py models/chibi-yomi models/chibi-yomi-f32.bin --weights f32

models.py makes the int8 file for the board by itself. The format is in chibi_file.py; the tables are those of
chibi/src/chibi_text.h and chibi_yomi.c.
"""
import argparse
import json
import re
import unicodedata
from pathlib import Path

import numpy as np
from safetensors.numpy import load_file

from chibi_file import matrix, pack, table

INTS = ["d", "emb", "layers", "slot_layers", "heads", "ff", "k", "max_chars", "accent_layers", "accent_ff",
        "accent_max_moras"]
# Tensor names of the checkpoint, shortened: the file has room for 39 characters.
NAMES = [(r"^accent\.decoder\.layers\.", "decoder."), (r"^slot_encoder\.layers\.", "slots."), (r"^encoder\.layers\.", "encoder."),
         (r"^(decoder\.\d\.)norm2\.", r"\1cross_norm."), (r"^(decoder\.\d\.)norm3\.", r"\1ff_norm."),
         (r"^((?:slots|encoder)\.\d\.)norm2\.", r"\1ff_norm."),
         (r"\.self_attn\.", ".attn."), (r"\.multihead_attn\.", ".cross."), (r"\.in_proj_", ".qkv."), (r"\.out_proj\.", ".out."),
         (r"\.linear([12])\.", r".ff\1."), (r"^embed\.0\.", "embed."), (r"^embed\.1\.", "widen."), (r"^pos\.", "position."),
         (r"^accent\.embed\.", "mora_embed."), (r"^accent\.pos\.", "mora_position."), (r"^accent\.norm\.", "accent_norm."),
         (r"^accent\.", "")]


def short(name):
    for pattern, new in NAMES:
        name = re.sub(pattern, new, name)
    return name


def normalization():
    """NFKC by character, and the pairs of a letter and a mark it joins"""
    codes, at, text = [], [0], []
    for code in range(0xA0, 0x30000):
        if 0xD800 <= code < 0xE000 or 0xAC00 <= code < 0xD7A4:
            continue
        if (form := unicodedata.normalize("NFKC", chr(code))) != chr(code):
            codes.append(code)
            text += map(ord, form)
            at.append(len(text))
    pairs = []
    for code in range(0xA0, 0x30000):
        parts = unicodedata.decomposition(chr(code)).split()
        if len(parts) == 2 and not parts[0].startswith("<"):
            first, second = (int(p, 16) for p in parts)
            if unicodedata.normalize("NFKC", chr(first) + chr(second)) == chr(code):
                pairs.append((first, second, code))
    return [table("nfkc_codes", codes, "<u4"), table("nfkc_at", at, "<u2"), table("nfkc_text", text, "<u4"),
            table("compose", sorted(pairs), "<u4")]


def dictionary(tsv):
    first, *lines = tsv.splitlines()
    if first != "chibi-yomi-words 2":
        raise SystemExit("not a dictionary of English words without accents")
    words = {}
    for line in lines:
        word, kana = unicodedata.normalize("NFKC", line).split("\t")
        assert re.fullmatch("[A-Za-z]+( [A-Za-z]+)*", word) and len(word) < 63 and all(0x30A1 <= ord(k) <= 0x30FC for k in kana), line
        words[word.lower()] = kana
    at, text = [0], b""
    for word in sorted(words):
        text += word.encode() + b"\0" + bytes(ord(k) - 0x3000 for k in words[word])
        at.append(len(text))
    return max(w.count(" ") + 1 for w in words), [table("words_at", at, "<u4"), table("words_text", list(text), "u1")]


def convert(checkpoint, weights="q8"):
    """The file's bytes, from a folder with config.json, model.safetensors and words.tsv"""
    config = json.loads((checkpoint / "config.json").read_text())
    if (config["model"], config["format"], config["activation"], config["layout"]) != ("chibi-yomi", 2, "relu", "ja-l1-1"):
        raise SystemExit("not a chibi-yomi checkpoint of format 2")
    if config["layer_norm_eps"] != 1e-5 or config["boundaries"] != ["", "/", "_"] or config["tokens"][0] != "<blank>":
        raise SystemExit("this checkpoint has other constants than chibi_yomi.c")
    if config["chars"][:2] != ["<pad>", "<unk>"] or config["moras"][:2] != ["<pad>", "<unk>"]:
        raise SystemExit("this checkpoint numbers <pad> and <unk> otherwise than chibi_yomi.c")
    chars = sorted((ord(c), i) for i, c in enumerate(config["chars"]) if i > 1)
    longest, words = dictionary((checkpoint / "words.tsv").read_text(encoding="utf-8"))
    entries = [
        table("char_codes", [c for c, _ in chars], "<u4"), table("char_ids", [i for _, i in chars], "<u2"),
        table("token_kana", [0] + [ord(t) for t in config["tokens"][1:]], "<u2"),
        table("mora_kana", [[0, 0]] * 2 + [[ord(m[0]), ord(m[1]) if m[1:] else 0] for m in config["moras"][2:]], "<u2"),
        *normalization(), *words]
    for name, array in sorted(load_file(checkpoint / "model.safetensors").items()):
        entries.append(matrix(short(name), array, weights if array.ndim == 2 else "f32"))
    return pack(b"CHY1", [config[k] for k in INTS] + [longest], [], entries)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--weights", choices=["q8", "f32"], default="q8")
    args = parser.parse_args()
    args.out.write_bytes(convert(args.checkpoint, args.weights))


if __name__ == "__main__":
    main()
