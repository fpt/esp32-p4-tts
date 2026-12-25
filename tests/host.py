"""Builds the Japanese engine for the host, for the checks beside it."""
import ctypes as C
import subprocess
import tempfile
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent / "components/p4_tts/chibi"
_folder = tempfile.TemporaryDirectory()


def build(fast=False):
    """fast: the products without the sanitizer, which keeps the compiler from using SIMD"""
    library, kernels = Path(_folder.name) / f"chibi{fast}.so", ROOT / "src/chibi_kernels.c"
    flags = ["-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare", "-fPIC", "-I", ROOT / "include",
             "-I", ROOT / "src"]
    check = ["-O2", "-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
    subprocess.run(["cc", *flags, *(["-O3"] if fast else check), "-c", kernels, "-o", f"{library}.o"], check=True)
    sources = [HERE / "host_port.c", *sorted(set((ROOT / "src").glob("*.c")) - {kernels})]
    subprocess.run(["cc", *flags, *check, "-shared", "-o", library, *sources, f"{library}.o", "-lm"], check=True)
    lib = C.CDLL(str(library))
    for name in ("host_open_tts", "host_open_yomi"):
        getattr(lib, name).restype = C.c_void_p
        getattr(lib, name).argtypes = [C.c_void_p, C.c_size_t]
    return lib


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
