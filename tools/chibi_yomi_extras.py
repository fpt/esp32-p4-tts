"""Adds to the dumps of the reader what chibi-tts makes of its readings. chibi_reference.py runs it in the environment of
chibi-runtime's reference/tts.

    python chibi_yomi_extras.py models/reference/yomi

Writes extras.json: for each sentence of meta.json the ids and pitch that the voice reads (null where there are none);
normalized: texts and their NFKC; split: texts and their sentences.
"""
import json
import random
import sys
import unicodedata
from pathlib import Path

from chibi_tts import text

SPLIT = [
    "今日は晴れです。明日は雨でしょう！本当？",
    "「行こう！」と彼は言った。そうだね。",
    "えっ！？本当に…。まあいいか",
    "一行目\n二行目。\r\n\r\n三行目！",
    "１．５倍です。1.5倍です．次の文。",
    "（注：これは例です。）本文はここから。終わり！！！ 😀",
    "😀 はじめ。…！ つぎ。",
    "「閉じない括弧。次の文。\n次の行。",
    "  空白　 の  多い 文。  ",
    "すごい(本当に!)ね。『本。』を読む。",
    "", "…", "。。。",
]


def main():
    folder = Path(sys.argv[1])
    meta = json.loads((folder / "meta.json").read_text())
    read = []
    for row in meta["sentences"]:
        if row["symbols"]:
            _, ids, pitch = text.model_input(row["symbols"], row["pitch"])
            read.append([list(ids), list(pitch)])
        else:
            read.append(None)
    # Characters and pairs of all kinds but Korean letters, which our port leaves apart: full and half width, marks on letters, compatibility forms
    choose = random.Random(1)
    pool = [chr(c) for a, b in ((0x20, 0x7F), (0xA0, 0x250), (0x2000, 0x2070), (0x2100, 0x2200), (0x2460, 0x2500),
                                (0x3000, 0x3130), (0x3190, 0x3200), (0x3220, 0x3260), (0x3280, 0x3400), (0x4E00, 0x4F00), (0xF900, 0xFB00), (0xFF00, 0xFFA0), (0xFFE0, 0xFFF0), (0x1F100, 0x1F200))
            for c in range(a, b)]
    marks = ["ﾞ", "ﾟ", "\u3099", "\u309a", "\u0301", "\u0308"]
    texts = ["".join(choose.choice(pool) for _ in range(30)) for _ in range(300)]
    texts += ["".join(choose.choice("ｶｷｸﾊﾋﾌカハうウワﾜaeou") + choose.choice(marks) for _ in range(20)) for _ in range(50)]
    extras = {"read": read, "normalized": [[t, unicodedata.normalize("NFKC", t)] for t in texts],
              "split": [[t, text.sentences(t)] for t in SPLIT]}
    (folder / "extras.json").write_text(json.dumps(extras, ensure_ascii=False))


if __name__ == "__main__":
    main()
