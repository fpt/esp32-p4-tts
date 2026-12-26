"""Checks how kitten_text.c turns text into symbols, and where it cuts a text that is still being written.

    uv run tests/check_kitten_text.py

kitten_text.json has sentences, what eSpeak NG says to the words between their marks, and the phonemes of the published code. The
symbols and the words of all languages are the same in every model file. Most sentences are from Tatoeba (tatoeba.org, CC BY 2.0 FR).
"""
import ctypes as C
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "components/p4_tts/tools")]

import host             # noqa: E402
import models           # noqa: E402

PHONEMIZER = C.CFUNCTYPE(C.c_bool, C.c_char_p, C.c_void_p, C.c_size_t, C.c_void_p)
PIECE = 600

# "|": where a text is cut. The last piece is only known to be one once the text has paused.
PIECES = """
Hallo! |Wie war dein Tag?
Am 3. Mai kommt Dr. Weber um 10.30 Uhr. |Gut.
Das kostet 3.50 Euro, z.B. im Laden, usw. |Ja.
¡Hola! |¿Qué tal? |Bien.
Le Sr. Ruiz... |está aquí.
Il a dit : « Viens ! » |Puis il est parti.
»Komm her!« |Sie ging.
« Oui. |Non. » |Bon.
Er kam. |»Nein!« |Gut.
Davvero?! |Non ci credo.
Eine Zeile
|Noch eine.
J. S. Bach war da. |Ja.
"""


class Text:
    def __init__(self, file):
        self.lib, self.data = host.load(host.compile_engines(True)), host.aligned(Path(file).read_bytes())
        self.lib.kitten_text_complete.argtypes = [C.c_char_p, C.c_bool]
        self.lib.kitten_text_complete.restype = C.c_size_t
        self.lib.host_kitten_symbols.argtypes = [C.c_void_p, C.c_char_p, PHONEMIZER, C.c_char_p]
        self.lib.kitten_tts_symbol.argtypes = [C.c_void_p, C.c_uint32]
        self.lib.kitten_text_cut.argtypes = [C.c_void_p, C.c_char_p, C.c_int]
        self.tts = self.lib.host_open_kitten(self.data.ctypes.data, len(self.data))

    def symbols(self, text, answer):
        def phonemizer(words, ipa, size, _):
            said = answer(words.decode())
            if said is None:
                return False
            said = said.encode()[: size - 1] + b"\0"
            C.memmove(ipa, said, len(said))
            return True
        out = C.create_string_buffer(2048)
        n = self.lib.host_kitten_symbols(self.tts, text.encode(), PHONEMIZER(phonemizer), out)
        return out.raw[:n] if n >= 0 else n

    def ids(self, phonemes):
        ids = [self.lib.kitten_tts_symbol(self.tts, ord(c)) for c in phonemes]
        return bytes(i for i in ids if i >= 0)

    def pieces(self, text, settled=True):
        """The first pieces, and what is left"""
        data, out = text.encode(), []
        while n := self.lib.kitten_text_complete(data, settled):
            out.append(data[:n])
            data = data[n:]
        return out, data


def main():
    bad = count = 0

    def expect(what, got, want):
        nonlocal bad, count
        count += 1
        if got != want:
            bad += 1
            print(f"{what}\n   got  {got!r}\n   want {want!r}")
    text = Text(models.kitten_file("german"))
    for language, cases in json.loads((HERE / "kitten_text.json").read_text()).items():
        names = {text.lib.kitten_tts_symbol(text.tts, ord(c)): c for case in cases for c in case["phonemes"]}
        for case in cases:
            missing = []
            got = text.symbols(case["text"], lambda words: case["heard"].get(words) or missing.append(words))
            show = lambda ids: ids if isinstance(ids, int) else "".join(names.get(i, "?") for i in ids)
            expect(f"{language}: {case['text']} (not in the file: {missing})", show(got), show(text.ids(case["phonemes"])))

    say = lambda words: words
    expect("decimals and abbreviations reach the phonemizer whole", text.symbols("a 3.5, z.B. b", lambda w: heard.append(w) or "x")
           if (heard := []) is not None else 0, text.ids("x, x. x"))
    expect("what it was asked", heard, ["a 3.5", "z.B", "b"])
    expect("a change of language", text.symbols("a", lambda _: "(en)k\u02c8a(de)"), text.ids("k\u02c8a"))
    expect("the same, asked with ties", text.symbols("a", lambda _: "(\u0361e\u0361n)k\u02c8a(^d^e) b"), text.ids("k\u02c8a b"))
    expect("both kinds of tie", text.symbols("a", lambda _: "t^s a\u0361\u026a n^t"), text.ids("\u02a6 I nt"))
    expect("only marks", text.symbols(" ... !", say), b"")
    expect("nothing", text.symbols("", say), b"")
    expect("a phonemizer that fails", text.symbols("a", lambda _: None), -3)
    expect("bytes that aren't UTF-8", text.lib.host_kitten_symbols(text.tts, b"a\xff\xc3", PHONEMIZER(lambda *_: True),
                                                                      C.create_string_buffer(2048)), 0)

    for line in PIECES.strip().replace("\n|", "\\n|").split("\n"):
        line = line.replace("\\n", "\n")
        want = [p.encode() for p in line.split("|")]
        got, rest = text.pieces(line.replace("|", ""))
        # A piece ends right after its marks; the space after them begins the next.
        expect(line, [p.strip() for p in got] + ([rest] if rest else []), [p.strip() for p in want])
        whole = line.replace("|", "").encode()
        for n in range(len(whole)):                 # letter by letter: no piece may come early
            done = text.lib.kitten_text_complete(whole[:n], False)
            if done:
                expect(f"{whole[:n]} so far", whole[:done].strip(), want[0].strip())
                break
    for long in ("wort " * 300, "w" * 2000, "." * 2000, "a" + "!" * 2000, "\u00fc" * 1000, "a\u201c" * 700,
                 " " * 700 + "a", "\n" * 700 + "a", "a." + " " * 700, "|" + " " * 700 + "| a |", "a." + " " * 700 + "\u00bb b",
                 "a" * 595 + "." + " " * 3 + "\u00bb b", "a" * 594 + ".\u201c\u00fcb"):
        got, rest = text.pieces(long)
        if rest:
            got.append(rest)
        expect(f"{long[:8]}...: pieces of {PIECE} bytes at most, nothing lost", (max(map(len, got)) <= PIECE, b"".join(got)),
               (True, long.encode()))
    symbols = text.ids(("ab" * 9 + " ") * 9 + "a, " + "bc d" * 50)
    n = text.lib.kitten_text_cut(text.tts, symbols, len(symbols))
    expect("a long sentence is cut after its comma", symbols[:n], text.ids(("ab" * 9 + " ") * 9 + "a,"))
    expect("one without spaces is cut", text.lib.kitten_text_cut(text.tts, b"\x05" * 500, 500), 197)
    print(f"{count - bad} of {count} as expected")
    raise SystemExit(1 if bad else 0)


if __name__ == "__main__":
    main()
