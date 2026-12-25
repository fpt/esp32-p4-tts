# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""Gives texts to the engines in random fragments, as p4_tts.c does, and compares what they would speak with the whole.

    uv run components/p4_tts/test/check_streaming.py

English needs managed_components/leokani, which the first build fetches, and models/leokani-text.bin; Japanese
models/chibi-yomi-q8.bin.
"""
import ctypes as C
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "components/chibi/test"))
import host  # noqa: E402

LEOKANI = ROOT / "managed_components/leokani/src/text"
CHUNK = C.CFUNCTYPE(C.c_int, C.c_void_p, C.POINTER(C.c_int16), C.c_int)
ENGLISH = [
    "Dr. Okafor paid $3.50 for it. No. 5 is e.g. the best, isn't it? Yes! \"Really?\" she asked.",
    "Hi. How are you? Fine. The meeting is at 7:45 a.m. in St. Paul; bring 1,250 copies: they will be needed.",
    "**Steps:**\n1. Open the lid.\n2. Pour 1.5 cups of water.\n\n> Don't spill it... Done!",
    "When the rain had stopped and the sun was out again over the wide old town, everyone went out, and the dogs barked.",
    "no marks at all just words", "OK.", "Wait...what? Visit example.com now. It's v2.0. Bye",
]
JAPANESE = [
    "今日は晴れです。明日は雨でしょう！本当？はい。", "「行こう！」と彼は言った。そうだね。えっ！？本当に…。まあいいか",
    "一行目\n二行目。\r\n\r\n三行目！１．５倍です。1.5倍です。", "😀 はじめ。 😀 つぎ。…！ (注：これは例です。)おわり",
    "Wi-Fiに接続しました。OK。Appleの新しいiPhoneは128 GBです。", "、".join(["とても長い文が続いていて"] * 14) + "終わります。はい。",
]


def pieces(data, complete, choose):
    """The pieces that p4_tts.c would hand to the engine"""
    pending, first = b"", True
    while data or pending:
        n = choose.choice([1, 2, 3, 5, 9, 20, 200])
        pending, data = pending + data[:n], data[n:]
        while pending and (n := complete(pending, first, False)):
            yield pending[:n]
            pending, first = pending[n:], False
        if not data and pending:
            yield pending
            return


def english(folder):
    library = Path(folder) / "english.so"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-w", "-shared", "-fPIC", "-I", LEOKANI, "-o", library,
                    LEOKANI / "lk_text.c", ROOT / "components/p4_tts/english_text.c", "-lm"], check=True)
    lib = C.CDLL(str(library))
    lib.english_complete.restype = C.c_size_t
    lib.english_complete.argtypes = [C.c_char_p, C.c_bool, C.c_bool]
    lib.lk_text_run.argtypes = [C.c_void_p, C.c_char_p, CHUNK, C.c_void_p]
    data = (ROOT / "models/leokani-text.bin").read_bytes()
    data = host.aligned(data[16:] if data[:4] == b"LKT1" else data)
    text = C.c_void_p()
    if lib.lk_text_open(C.byref(text), C.c_void_p(data.ctypes.data), C.c_size_t(len(data))) != 0:
        sys.exit("leokani-text.bin doesn't open")

    def speak(part):
        out = []
        assert lib.lk_text_run(text, part, CHUNK(lambda _, ids, n: out.append(ids[:n]) or 0), None) >= 0
        return out

    assert not lib.english_complete(b"It costs $3.", True, True) and not lib.english_complete(b"I saw Mr.", True, True)
    assert lib.english_complete(b"That is all.", True, True) == 12 and not lib.english_complete(b"That is all.", True, False)
    return speak, lib.english_complete


def main():
    choose = random.Random(11)
    app = (ROOT / "main/texts.h").read_text()
    quoted = ["".join(re.findall(r'"((?:[^"\\]|\\.)*)"', t)) for t in re.split(r",\n(?=    \")", app.split("TEXTS[] = {")[2])]
    reader = host.Reader(ROOT / "models/chibi-yomi-q8.bin")
    reader.lib.chibi_yomi_complete.restype = C.c_size_t
    reader.lib.chibi_yomi_complete.argtypes = [C.c_void_p, C.c_char_p, C.c_bool]
    assert reader.lib.chibi_yomi_complete(reader.yomi, "はい。".encode(), True) == 9
    assert reader.lib.chibi_yomi_complete(reader.yomi, "はい。".encode(), False) == 0
    lines = (ROOT / "components/chibi/test/sentences.txt").read_text().splitlines()
    japanese = JAPANESE + ["".join(lines[i : i + 3]) for i in range(0, len(lines), 9)]
    with tempfile.TemporaryDirectory() as folder:
        speak, complete = english(folder)
        for name, texts, speak, complete, times in (
                ("English", ENGLISH + [t for t in quoted if t] + [" ".join(ENGLISH[:2])], speak, complete, 40),
                ("Japanese", japanese, reader.read, lambda t, first, s: reader.lib.chibi_yomi_complete(reader.yomi, t, s), 3)):
            for text in texts:
                data = text.encode()
                whole = speak(data)
                for _ in range(times):
                    parts = list(pieces(data, complete, choose))
                    assert b"".join(parts) == data
                    got = [u for part in parts for u in speak(part)]
                    assert got == whole, f"{text}\n  {[p.decode() for p in parts]}\n  {got}\n  {whole}"
            print(f"{name}: {len(texts)} texts sound the same in fragments")


if __name__ == "__main__":
    main()
