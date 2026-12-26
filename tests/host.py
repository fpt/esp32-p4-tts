"""Builds the plain C engines for the host, for the checks beside it."""
import ctypes as C
import subprocess
import tempfile
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOTS = [HERE.parent / "components/p4_tts" / name for name in ("chibi", "kitten")]
_folder = tempfile.TemporaryDirectory()


def compile_engines(fast=False):
    """fast: the products without the sanitizer, which keeps the compiler from using SIMD"""
    library = Path(_folder.name) / f"engines{fast}.so"
    flags = ["-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare", "-fPIC"]
    flags += [f"-I{root / folder}" for root in ROOTS for folder in ("include", "src")]
    check = ["-O2", "-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
    jobs = []
    for source in [HERE / "host_port.c", *(f for root in ROOTS for f in sorted((root / "src").glob("*.c")))]:
        out = Path(_folder.name) / f"{source.stem}{fast}.o"
        options = ["-O3"] if fast and source.stem.endswith("_kernels") else check
        jobs.append((out, subprocess.Popen(["cc", *flags, *options, "-c", source, "-o", out])))
    if any([job.wait() for _, job in jobs]):
        raise SystemExit("the engines don't compile")
    subprocess.run(["cc", *check, "-shared", "-o", library, *(out for out, _ in jobs), "-lm"], check=True)
    return library


def load(library):
    lib = C.CDLL(str(library))
    for name in ("host_open_tts", "host_open_yomi", "host_open_kitten"):
        getattr(lib, name).restype = C.c_void_p
        getattr(lib, name).argtypes = [C.c_void_p, C.c_size_t]
    return lib


def build(fast=False):
    return load(compile_engines(fast))


def aligned(data):
    """The bytes at a 16-byte aligned address"""
    room = np.zeros(len(data) + 16, np.uint8)
    start = -room.ctypes.data % 16
    room[start : start + len(data)] = np.frombuffer(data, np.uint8)
    return room[start : start + len(data)]


def snr(got, want):
    return 10 * np.log10((want.astype(float) ** 2).sum() / max(((got.astype(float) - want) ** 2).sum(), 1e-30))


class Reader:
    """chibi_yomi.h"""

    def __init__(self, model):
        self.lib = build(fast=True)
        self.lib.chibi_yomi_start.argtypes = [C.c_void_p, C.c_char_p]
        self.lib.chibi_yomi_next.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p]
        self.lib.chibi_yomi_ahead.argtypes = [C.c_void_p, C.c_void_p, C.c_int]
        self.model = aligned(model.read_bytes())
        self.yomi = self.lib.host_open_yomi(self.model.ctypes.data, len(self.model))

    def ahead(self, most=8):
        """(characters to read, symbols) of the utterances to come"""
        out = (C.c_int * (2 * most))()
        n = self.lib.chibi_yomi_ahead(self.yomi, out, most)
        return [(out[2 * i], out[2 * i + 1]) for i in range(n)]

    def read(self, text, each=lambda: None):
        """The ids and pitch marks of each utterance; text may be bytes. Calls `each` after every one."""
        text = text if isinstance(text, bytes) else text.encode()
        ids, pitch, out = C.create_string_buffer(256), C.create_string_buffer(256), []
        n = self.lib.chibi_yomi_start(self.yomi, text)
        while n == 0 and (n := self.lib.chibi_yomi_next(self.yomi, ids, pitch)) > 0:
            out.append((ids.raw[:n], pitch.raw[:n]))
            each()
            n = 0
        if n < 0:
            raise RuntimeError(f"error {n} for {text!r}")
        return out
