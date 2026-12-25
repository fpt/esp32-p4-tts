"""Checks how language.c splits a text between the engines.

    uv run components/p4_tts/test/check_language.py
"""
import ctypes as C
import random
import subprocess
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent / "language.c"
EN, JA = 0, 1
CASES = [
    ("Hello there. How are you?", [(EN, "Hello there. How are you?")]),
    ("こんにちは。元気？", [(JA, "こんにちは。元気？")]),
    ("Good morning! おはようございます。 Have a nice day.",
     [(EN, "Good morning!"), (JA, " おはようございます。"), (EN, " Have a nice day.")]),
    ("今日は晴れです。\nIt is sunny today.\n明日は雨です。",
     [(JA, "今日は晴れです。\n"), (EN, "It is sunny today.\n"), (JA, "明日は雨です。")]),
    # English words and marks inside Japanese
    ("Wi-FiのパスワードをBluetoothで送ります。", [(JA, "Wi-FiのパスワードをBluetoothで送ります。")]),
    ("Yahoo!ニュースとnode.jsの話。", [(JA, "Yahoo!ニュースとnode.jsの話。")]),
    ("OK！今行くね。", [(JA, "OK！今行くね。")]),
    ("OK. 今行くね。", [(JA, "OK. 今行くね。")]),
    ("Dr. 田中は3.5kmを歩いた。", [(JA, "Dr. 田中は3.5kmを歩いた。")]),
    ("「Thank you so much!」と言った。", [(JA, "「Thank you so much!」と言った。")]),
    # Alone, what could be either is English.
    ("OK.", [(EN, "OK.")]), ("12:30", [(EN, "12:30")]), ("３，０００円", [(JA, "３，０００円")]),
    ("12:30. 会議です。", [(JA, "12:30. 会議です。")]),
    ("Dr. Okafor paid $3.50. \"Really?\" Yes.", [(EN, "Dr. Okafor paid $3.50. \"Really?\" Yes.")]),
    ("I don't know… \"Stop it!\" 止まって。", [(EN, "I don't know… \"Stop it!\""), (JA, " 止まって。")]),
    ("", []), (" \n ", [(EN, " \n ")]), ("😀", [(EN, "😀")]),
]


def main():
    with tempfile.TemporaryDirectory() as folder:
        library = Path(folder) / "language.so"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
                        "-fno-sanitize-recover=undefined", "-shared", "-fPIC", "-o", library, SOURCE], check=True)
        run = C.CDLL(str(library)).language_run
    run.argtypes, run.restype = [C.c_char_p, C.POINTER(C.c_int)], C.c_size_t

    def split(data):
        out, language = [], C.c_int()
        while n := run(data, C.byref(language)):
            assert n <= len(data)
            out.append((language.value, data[:n]))
            data = data[n:]
        assert not data
        return out

    for text, want in CASES:
        got = [(language, part.decode()) for language, part in split(text.encode())]
        assert got == want, f"{text!r}:\n  {got}\n  {want}"
    choose = random.Random(5)
    for _ in range(3000):       # damaged UTF-8: everything goes to an engine, and neighbours differ
        data = bytes(choose.choice(b"\xe3\x81\x82\xf0\xc3.!? \nab\xff\x80") for _ in range(choose.randrange(40)))
        parts = split(data)
        assert b"".join(p for _, p in parts) == data and all(a[0] != b[0] for a, b in zip(parts, parts[1:])), data
    print(f"{len(CASES)} texts split between the languages as expected")


if __name__ == "__main__":
    main()
