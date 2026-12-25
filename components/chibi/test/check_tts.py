# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""Builds components/chibi for the host and compares it with PyTorch's stages.

    uv run components/chibi/test/check_tts.py MODEL.bin DUMPS [--min-snr DB] [--wav FOLDER]

DUMPS comes from chibi-runtime's reference/tts/dump.py (tools/chibi_reference.py). The later stages and the audio are
made with PyTorch's durations, noise and F0: a waveform's SNR falls with the slightest drift of the pitch. The
spectral distance is of the audio made with the F0 found here. Fails if a token's frames differ or the audio is under
--min-snr.
"""
import argparse
import ctypes as C
import json
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ["chibi_tts.c", "chibi_vocoder.c", "chibi_kernels.c"]


class Options(C.Structure):
    _fields_ = [("voice", C.c_int), ("speed", C.c_float), ("pitch_shift", C.c_float), ("pitch_range", C.c_float),
                ("seed", C.c_uint32)]


class Debug(C.Structure):
    _fields_ = [(n, C.c_void_p) for n in ("white", "phase_white", "durations", "vocoder_f0", "hidden", "predicted", "own_durations",
                                          "prosody", "f0", "acoustic", "audio")]


def build(folder):
    library = Path(folder) / "chibi.so"
    subprocess.run(["cc", "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare", "-shared", "-fPIC",
                    "-fsanitize=undefined", "-fno-sanitize-recover=undefined", "-I", ROOT / "include", "-I", ROOT / "src",
                    "-o", library, ROOT / "test/host_port.c", *(ROOT / "src" / s for s in SOURCES), "-lm"], check=True)
    lib = C.CDLL(str(library))
    lib.host_open.restype = C.c_void_p
    lib.host_open.argtypes = [C.c_void_p, C.c_size_t]
    lib.chibi_tts_begin.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_int, C.POINTER(Options)]
    lib.chibi_tts_step.argtypes = [C.c_void_p, C.c_void_p, C.c_int]
    lib.chibi_tts_set_debug.argtypes = [C.c_void_p, C.POINTER(Debug)]
    return lib


def aligned(data):
    """The bytes at a 16-byte aligned address"""
    room = np.zeros(len(data) + 16, np.uint8)
    start = -room.ctypes.data % 16
    room[start : start + len(data)] = np.frombuffer(data, np.uint8)
    return room[start : start + len(data)]


def snr(got, want):
    return 10 * np.log10((want.astype(float) ** 2).sum() / max(((got.astype(float) - want) ** 2).sum(), 1e-30))


def spectral_distance(got, want):
    """The mean difference of the log spectra in 40 mel-like bands, in dB, where there is speech"""
    def bands(x):
        frames = np.lib.stride_tricks.sliding_window_view(x.astype(float), 1024)[::256] * np.hanning(1024)
        power = np.abs(np.fft.rfft(frames)) ** 2
        edges = np.unique(np.geomspace(4, 512, 41).astype(int))
        return np.add.reduceat(power, edges[:-1], 1)
    a, b = bands(got), bands(want)
    return np.abs(10 * np.log10((a + 1e-3) / (b + 1e-3)))[b.sum(1) > b.sum(1).max() * 1e-4].mean()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("model", type=Path)
    parser.add_argument("dumps", type=Path)
    parser.add_argument("--min-snr", type=float, default=0)
    parser.add_argument("--wav", type=Path)
    args = parser.parse_args()
    ok = True
    with tempfile.TemporaryDirectory() as folder:
        lib = build(folder)
        model = aligned(args.model.read_bytes())
        tts = lib.host_open(model.ctypes.data, len(model))
        if not tts:
            sys.exit(f"{args.model} doesn't open")
        for dump in sorted(p.parent for p in args.dumps.glob("*/meta.json")):
            meta = json.loads((dump / "meta.json").read_text())
            want = {p.stem: np.load(p) for p in dump.glob("*.npy")}
            tokens, frames = len(want["ids"]), len(want["f0"])
            got = {n: np.zeros(want[n].shape, np.float32) for n in ("hidden", "predicted", "prosody", "f0", "acoustic",
                                                                     "audio")}
            own = np.zeros(tokens, np.int32)
            # The noise of a few frames past the end is read too.
            white = np.concatenate([want["noise"], np.zeros(1024, np.float32)])
            phase = want.get("phase_white")
            f0 = want["f0"].astype(np.float32)
            debug = Debug(white=white.ctypes.data, phase_white=None if phase is None else phase.ctypes.data,
                          durations=want["durations"].ctypes.data, own_durations=own.ctypes.data,
                          **{n: a.ctypes.data for n, a in got.items()})
            lib.chibi_tts_set_debug(tts, C.byref(debug))
            options = Options(meta["voice_index"], meta["speed"], meta["pitch_shift"], meta["pitch_range"], meta["seed"])
            pcm = np.zeros(frames * 256, np.int16)

            def speak():
                made = lib.chibi_tts_begin(tts, bytes(want["ids"].astype(np.uint8)),
                                           bytes(want["stress"].astype(np.uint8)), tokens, C.byref(options))
                if made != frames:
                    sys.exit(f"{dump.name}: chibi_tts_begin gave {made}, expected {frames}")
                at = 0
                while n := lib.chibi_tts_step(tts, pcm[at:].ctypes.data, 7):
                    at += n
                assert at == len(pcm)

            speak()
            distance = spectral_distance(got["audio"], want["audio"])
            debug.vocoder_f0 = f0.ctypes.data
            lib.chibi_tts_set_debug(tts, C.byref(debug))
            speak()
            same = int((own == want["durations"]).sum())
            ratio = snr(got["audio"], want["audio"])
            stages = " ".join(f"{n} {snr(got[n], want[n]):.0f}" for n in ("hidden", "predicted", "prosody", "f0", "acoustic"))
            print(f"{dump.name:<13} durations {same}/{tokens}  audio {ratio:5.1f} dB  spectra {distance:.2f} dB apart  | dB: {stages}")
            ok &= same == tokens and ratio >= args.min_snr
            if args.wav:
                args.wav.mkdir(parents=True, exist_ok=True)
                with wave.open(str(args.wav / f"{dump.name}.wav"), "wb") as file:
                    file.setparams((1, 2, 24000, 0, "NONE", ""))
                    file.writeframes(pcm.tobytes())
    sys.exit(not ok)


if __name__ == "__main__":
    main()
