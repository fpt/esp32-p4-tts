"""Compares the C engine of Kitten TTS 2 Pico with the float model (kitten_float.py), stage by stage, on sentences that the
converter hasn't seen.

    uv run tests/check_kitten.py german|spanish|french|italian [--wav folder]

Both get the same noise, and the float model the same fixed statistics in the vocoder. The vocoder is compared alone, on the
float model's F0 and decoder output, and then the engine as a whole.
"""
import argparse
import ctypes as C
import json
import sys
import wave
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "components/p4_tts/tools")]

import host                                 # noqa: E402
import models                               # noqa: E402
from convert_kitten import points           # noqa: E402
from kitten_float import RATE, Model        # noqa: E402

# dB, the least of any sentence; and how many frames a duration may be from the float model's, before that is rounded
LEAST = {"bert": 35, "f0": 30, "decoder": 25, "vocoder": 20}
MOST_FRAMES = .6


class Options(C.Structure):
    _fields_ = [("voice", C.c_int), ("speed", C.c_float), ("gain", C.c_float), ("seed", C.c_uint32)]


class Debug(C.Structure):
    _fields_ = [(name, C.c_void_p) for name in ("durations", "f0", "decoded", "use_f0", "use_decoded", "hidden")]


def tensors(data):
    count = np.frombuffer(data, "<u4", 1, 8)[0]
    head = np.frombuffer(data, [("name", "S40"), ("kind", "<u4"), ("rows", "<u4"), ("columns", "<u4"), ("offset", "<u4")],
                         count, 16 + 28)
    return {t["name"].decode(): t for t in head}


def statistics(data, voice, tokens):
    """What vocoder_begin() uses, as Model.fixed"""
    where = tensors(data)
    read = lambda name: np.frombuffer(data, "<f4", where[name]["rows"] * where[name]["columns"], where[name]["offset"]) \
        .reshape(where[name]["rows"], -1)
    lengths = read("lengths")[0]
    stats = read("stats").reshape(-1, len(lengths), 2, read("reach").shape[1])[voice]
    at = np.clip(tokens, lengths[0], lengths[-1])
    k = min(np.searchsorted(lengths, at, "right") - 1, len(lengths) - 2)
    part = (at - lengths[k]) / (lengths[k + 1] - lengths[k])
    mean, deviation = stats[k] + part * (stats[k + 1] - stats[k])
    fixed, start = {}, 0
    for name, channels in points():
        block = name.rsplit(".", 2)
        if name[:3] != "ups" and block[2] != "3" and block[1] != "3":
            fixed[f"decoder.generator.{block[0]}.adain{block[2]}.{block[1]}"] = (mean[start : start + channels],
                                                                                deviation[start : start + channels])
        start += channels
    return fixed


class Engine:
    def __init__(self, library, data):
        lib = self.lib = host.load(library)
        self.data = host.aligned(data)
        lib.kitten_tts_begin.argtypes = [C.c_void_p, C.c_char_p, C.c_int, C.POINTER(Options)]
        lib.kitten_tts_step.argtypes = [C.c_void_p, C.c_void_p]
        lib.host_debug_kitten.argtypes = [C.c_void_p, C.POINTER(Debug)]
        self.tts = lib.host_open_kitten(self.data.ctypes.data, len(self.data))
        if not self.tts:
            raise SystemExit("can't open the file")

    def speak(self, ids, options, **arrays):
        debug = Debug(**{k: v.ctypes.data for k, v in arrays.items()})
        self.lib.host_debug_kitten(self.tts, debug)
        made = self.lib.kitten_tts_begin(self.tts, bytes(ids), len(ids), options)
        if made < 0:
            raise RuntimeError(f"kitten_tts_begin gave {made}")
        pcm, at = np.zeros(made + 960, np.int16), 0
        while n := self.lib.kitten_tts_step(self.tts, pcm[at:].ctypes.data):
            if n < 0 or at + n > made:
                raise RuntimeError(f"kitten_tts_step gave {n} at {at} of {made}")
            at += n
        if at != made:
            raise RuntimeError(f"{at} samples instead of {made}")
        return pcm[:made]


def check(job):
    library, folder, file, language, voice, phonemes, seed = job
    model, data = Model(folder, language), Path(file).read_bytes()
    engine = Engine(library, data)
    ids = model.tokens(phonemes)
    name = list(model.voices)[voice]
    style = model.style(name, len(ids))
    got = {"durations": np.zeros(len(ids), np.int32), "f0": np.zeros(2000, np.float32), "decoded": np.zeros((2000, 128), np.float32),
           "hidden": np.zeros((len(ids), 384), np.float32)}
    options = Options(voice, 1, 1, seed)
    whole = engine.speak(ids, options, **got)
    # The float model, with the engine's durations: else one frame more would move all that follows.
    durations, long = got["durations"], []
    model.watch = lambda name, x: name == "durations" and long.append(x[:, 0])
    hidden = model.bert(ids)
    _, f0, energy = model.prosody(hidden, style[128:], durations=durations)
    decoded = model.decoder(np.repeat(model.text(ids), durations, 0), f0, energy, style[:128])
    first, last = 2 * (durations[0] - 1), 2 * (durations.sum() - durations[-1] + 1)
    model.fixed = statistics(data, voice, len(ids))
    gain = np.frombuffer(data, "<f4", 4, tensors(data)["gains"]["offset"])[voice]
    want = np.clip(model.generator(decoded[first:last], f0[first:last], style[:128], seed) * 32767 * gain, -32768, 32767)     # loud voices do
    want *= np.clip(np.minimum(np.arange(len(want)), np.arange(len(want))[::-1]) / 120, 0, 1)                    # the fades
    n = len(f0)
    alone = engine.speak(ids, options, use_f0=f0.astype(np.float32), use_decoded=np.ascontiguousarray(decoded, np.float32))
    result = {"tokens": len(ids), "seconds": len(want) / RATE, "duration": float(np.abs(durations - np.maximum(long[0], 1)).max()),
              "bert": host.snr(got["hidden"], hidden), "f0": host.snr(got["f0"][:n], f0),
              "decoder": host.snr(got["decoded"][:n], decoded), "vocoder": host.snr(alone, want), "all": host.snr(whole, want)}
    return result, whole, want


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("language", choices=models.KITTEN_LANGUAGES)
    parser.add_argument("--file", type=Path, help="this instead of what models.py makes")
    parser.add_argument("--wav", type=Path, help="write what both say here")
    parser.add_argument("--only", type=int, help="this sentence")
    args = parser.parse_args()
    code, file = models.KITTEN_LANGUAGES[args.language][0], args.file or models.kitten_file(args.language)
    sentences = json.loads((HERE / "kitten_phonemes.json").read_text())[code]
    library = host.compile_engines(fast=True)
    jobs = [(library, models.MODELS / "kitten-tts-2-pico", file, code, i % 4, p, i) for i, p in enumerate(sentences) if args.only in (None, i)]
    bad = 0
    with ProcessPoolExecutor() as pool:
        for job, (result, whole, want) in zip(jobs, pool.map(check, jobs)):
            low = [k for k, least in LEAST.items() if result.get(k, 99) < least]
            bad += bool(low or result["duration"] > MOST_FRAMES)
            print(" ".join(f"{k} {v:.1f}" if k not in ("tokens", "duration") else f"{k} {v:.2f}" if k == "duration" else f"{k} {v}" for k, v in result.items()),
                  "FAILED: " + ", ".join(low) if low else "", flush=True)
            for kind, x in (("c", whole), ("float", want)) if args.wav else ():
                with wave.open(str(args.wav / f"{code}_{job[6]}_{kind}.wav"), "wb") as out:
                    out.setparams((1, 2, RATE, 0, "NONE", ""))
                    out.writeframes(x.astype("<i2").tobytes())
    if bad:
        raise SystemExit(f"{bad} of {len(jobs)} sentences are too far off")


if __name__ == "__main__":
    main()
