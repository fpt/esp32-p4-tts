# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""Reads odd texts through chibi_yomi_start() and chibi_yomi_next(), with the undefined behaviour sanitizer.

    uv run components/chibi/test/check_queue.py MODEL.bin
"""
import itertools
import random
import sys
from pathlib import Path

import host

BOS, EOS, SP, PAUSE = 1, 2, 3, 5


def main():
    reader = host.Reader(Path(sys.argv[1]))
    lines = (Path(__file__).parent / "sentences.txt").read_text().splitlines()
    choose = random.Random(3)
    texts = ["", " \n\r\n ", "。", "😀", "ーーー。", "ヵヶ。", "ッッッ", "a", "The quick brown fox jumps over the lazy dog.",
             "あ" * 700, "東京都" * 150, "ー" * 300, "、" * 300, "one two three four five " * 30, "「" * 200 + "はい。",
             "Hello world " * 5 + "こんにちは。" * 8, "12kV" * 60, "㍻㌔㌢㍿" * 60, "ﾊﾟﾋﾟﾌﾟ" * 80,
             b"\xe3\x81", b"\xff\xfe\x80abc\xe3\x81\x82\xf0\x9f", "\n".join(lines[:10])]
    pool = "".join(lines) + "ァィゥー゛゜ABCabc 0129.,!?「」()\n😀é한ｶﾞ①㌔"
    texts += ["".join(choose.choice(pool) for _ in range(choose.randrange(1, 160))) for _ in range(60)]
    utterances = 0
    for text in texts:
        for ids, pitch in reader.read(text):
            utterances += 1
            assert ids[0] == BOS and ids[-1] == EOS and 3 <= len(ids) <= 256, text
            assert all((p > 0) == (i >= 8) and p <= 3 and i < 53 for i, p in zip(ids, pitch)), text
            assert not {BOS, EOS} & set(ids[1:-1]) and ids[1] != SP, text
    # A long sentence comes in parts, cut only at pauses.
    parts = reader.read("明日の会議は午前十時から始まりますので、五分前までに集まってください。")
    assert len(parts) == 2 and parts[0][0][-2] == PAUSE, parts
    # What chibi_yomi_ahead() foretells: exact in the sentence that has been read, close in the others.
    guessed = came = 0
    for i in range(0, len(lines), 4):
        foretold = []
        parts = reader.read("\n".join(lines[i : i + 4]), lambda: foretold.append(reader.ahead(64)))
        assert foretold[-1] == [], lines[i]
        for k, ahead in enumerate(foretold):
            known = [symbols for characters, symbols in itertools.takewhile(lambda a: a[0] == 0, ahead)]
            assert known == [len(ids) for ids, _ in parts[k + 1 : k + 1 + len(known)]], lines[i]
        guessed += sum(symbols for _, symbols in foretold[0])
        came += sum(len(ids) for ids, _ in parts[1:])
        assert abs(len(foretold[0]) - len(parts) + 1) <= 2, lines[i]
    assert abs(guessed / came - 1) < 0.1, (guessed, came)
    # A new text drops the rest of the one before.
    whole = reader.read(lines[0])
    reader.lib.chibi_yomi_start(reader.yomi, "\n".join(lines[5:9]).encode())
    assert reader.read(lines[0]) == whole
    print(f"{len(texts)} odd texts, {utterances} utterances; {guessed} symbols foretold, {came} came")


if __name__ == "__main__":
    main()
