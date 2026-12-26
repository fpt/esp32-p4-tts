"""Converts Kitten TTS 2 Pico, one language of it, to the file its engine reads (kitten/src/kitten_file.h).

    uv run --with numpy --with safetensors tools/convert_kitten.py models/kitten-tts-2-pico de out.bin

models.py does this by itself and keeps the result. Weights become int8 with a scale a row. The engine calculates in 16-bit integers and normalises
the vocoder's signals with statistics that are known before: both need to know what the signals look like. So the converter
runs the float model (kitten_float.py) over the sentences of kitten_phonemes.json, about a minute.
"""
import argparse
import json
import multiprocessing
import os
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

from chibi_file import BYTES, F32, matrix, pack, table
from kitten_float import BLOCKS, HOP, Model

HEADROOM = 1.2                      # above the largest value seen
LOUDNESS = 10 ** (-23.5 / 20)       # of every voice, as the English one: they differ by 12 dB
MAX_TOKENS = 200                    # an utterance, KITTEN_MAX_TOKENS
WIDTH, INNER, HEADS, HEAD = 384, 1024, 6, 64
RENAME = (("predictor.text_encoder.lstms.", "pred.dur."), ("predictor.duration_proj.linear_layer", "pred.duration"),
          ("text_encoder.", "text."), ("predictor.", "pred."), ("decoder.generator.", "gen."), ("decoder.", "dec."),
          ("_embeddings.weight", ""), ("encoder.embedding_hidden_mapping_in", "input"), (".weight_", ".w_"), (".bias_", ".b_"), ("_l0", ""))
MADE_BY = ("convert_kitten.py", "kitten_float.py", "chibi_file.py", "kitten_phonemes.json")      # what the result depends on
SENTENCES = Path(__file__).resolve().parent / "kitten_phonemes.json"
CHANNELS = [64, 64, 64, 32, 32, 32]                 # of BLOCKS
_model = None


def short(name):
    for old, new in RENAME:
        name = name.replace(old, new)
    return name


def points():
    """The signals of the vocoder that need statistics, in the order of the file: name, channels"""
    out = [(f"{block}.{j}.{part}", c) for block, c in zip(BLOCKS, CHANNELS) for j, part in
           [(j, p) for j in range(3) for p in (1, 2, 3)] + [(3, 1)]]
    return out + [("ups0.out", 64), ("ups1.out", 32)]


def _open(folder, language):
    global _model
    _model = Model(folder, language)


def _listen(job):
    """What one sentence looks like in one voice: mean, deviation, least and most of each point; the largest value of the others"""
    voice, phonemes = job
    stats, most, spectrum, har = {}, {}, [], []

    def watch(name, x):
        if name in wanted:
            stats[name] = np.stack([x.mean(0), np.sqrt(x.var(0) + 1e-5), x.min(0), x.max(0)])
        elif name == "har":
            har.append(np.abs(x).max(0))
        elif name == "spectrum":
            spectrum.append(np.stack([x.min(0), x.max(0)]))
        else:
            most[name] = max(most.get(name, 0), float(np.abs(x).max()))
    wanted = {name for name, _ in points()}
    _model.watch = watch
    ids = _model.tokens(phonemes)
    wave, durations = _model.speak(ids, _model.style(voice, len(ids)))
    speech = wave[(durations[0] - 1) * HOP : len(wave) - (durations[-1] - 1) * HOP]
    return np.concatenate([stats[name] for name, _ in points()], 1), most, spectrum[0], har[0], float((speech**2).mean())


def calibrate(folder, language, workers=None):
    model, text = Model(folder, language), json.loads(SENTENCES.read_text())
    jobs = [(voice, p) for voice in model.voices for group in text[language] for p in group]
    for name in ("OPENBLAS_NUM_THREADS", "VECLIB_MAXIMUM_THREADS", "OMP_NUM_THREADS"):       # the processes are the parallel part
        os.environ.setdefault(name, "1")
    with ProcessPoolExecutor(workers, multiprocessing.get_context("spawn"), initializer=_open, initargs=(folder, language)) as pool:
        seen = list(pool.map(_listen, jobs, chunksize=4))
    lengths, each = text["lengths"], len(text[language][0])
    raw = np.stack([s[0] for s in seen]).reshape(len(model.voices), len(lengths), each, 4, -1)
    mean = raw[:, :, :, 0].mean(2)
    deviation = np.exp(np.log(raw[:, :, :, 1]).mean(2))
    least = ((raw[:, :, :, 2] - mean[:, :, None]) / deviation[:, :, None]).min((0, 1, 2))
    most = ((raw[:, :, :, 3] - mean[:, :, None]) / deviation[:, :, None]).max((0, 1, 2))
    largest = {k: max(s[1][k] for s in seen) for k in seen[0][1]}
    spectrum = np.stack([np.min([s[2][0] for s in seen], 0), np.max([s[2][1] for s in seen], 0)])
    har = np.max([s[3] for s in seen], 0)
    gains = LOUDNESS / np.sqrt(np.array([s[4] for s in seen]).reshape(len(model.voices), -1).mean(1))
    return model, lengths, np.stack([mean, deviation], 2), np.stack([least, most]), largest, spectrum, har, gains


def s16(a):
    a = np.rint(np.asarray(a, np.float64))
    assert np.abs(a).max() <= 32768, np.abs(a).max()
    return np.minimum(a, 32767).astype("<i2")


def curve(function, end, unit, degree):
    """curve_t: a polynomial for [0, end], where 1 is `unit`, in fixed point. Returns its 13 values and a shift."""
    t = np.cos(np.pi * (np.arange(400) + .5) / 400)
    fit = np.polynomial.chebyshev.chebfit(t, function(end * (t + 1) / 2), degree)
    c = np.polynomial.chebyshev.cheb2poly(fit)[::-1]
    gain = max(np.abs(np.polyval(c[:i], t)).max() for i in range(1, len(c) + 1)) / .98       # the largest value on the way
    half = int(end / unit / 2)
    shift = min(15, int(np.floor(np.log2(half))))
    return [2 * half, half, min(32767, 32767 / half * 2**shift)], shift, c, gain


def bert(model, largest):
    """The entries for kitten_bert.c: a table (bert_tables_t) and the weights in the order of use"""
    p = "bert.encoder.albert_layer_groups.0.albert_layers.0."
    s = {k[5:]: HEADROOM * v / 32767 for k, v in largest.items() if k.startswith("bert.")}
    s["f"] = max(s["f"], 4 / 32767)
    s["t0"], s["t1"] = max(s["t0"], s["x"]), max(s["t1"], s["m"])       # norm() takes both as they are
    out, weights, scores, exp_shifts, mix, curves = [], [], [], [], [], []

    def rows(name, first, last, scale_in, scale_out):
        w, bias = model.w[p + name + ".weight"][first:last].astype(np.float64), model.w[p + name + ".bias"][first:last]
        scale = np.abs(w).max(1) / 127
        weights.append(np.rint(w / scale[:, None]).astype(np.int8))
        factor = scale * scale_in / scale_out * 2.0**32
        assert factor.max() < 2**31 and np.abs(weights[-1].astype(int)).sum(1).max() * 32767 < 2**33
        out.append(np.stack([np.rint(factor), np.floor(bias / scale_out + .5)], 1).astype("<i4"))

    for h in range(HEADS):
        a, b = 64 * h, 64 * h + 64
        q, k = s[f"q{h}"], s[f"k{h}"]
        score = HEADROOM * largest[f"bert.s{h}"]
        wide = max(1, np.sqrt(score / (q * k) / 2**31))         # their products have to fit in 32 bits
        q, k = q * wide, k * wide
        rows("attention.query", a, b, s["x"], q)
        rows("attention.key", a, b, s["x"], k)
        rows("attention.value", a, b, s["x"], s[f"v{h}"])
        shift = max(0, int(np.ceil(np.log2(max(score, 12.01 * 8) / (q * k) / 32767))))         # and exp's cut at 12 in 16
        head, at, c, _ = curve(lambda u: np.exp(-u / 8), 12, q * k * 2.0**shift / 8, 4)
        scores.append(shift)
        exp_shifts.append(at)
        curves.append(head + [0] * 4 + list(np.minimum(c * 32768, 32767)) + [0])
        mix.append(2.0**40 * s[f"v{h}"] / s["a"])
    from kitten_float import gelu
    rows("attention.dense", 0, WIDTH, s["a"], s["t0"])
    rows("ffn", 0, INNER, s["m"], s["f"])
    rows("ffn_output", 0, WIDTH, s["f"], s["t1"])
    head, gelu_shift, c, gain = curve(lambda u: u - gelu(u), 4, s["f"], 8)
    curves.append(head + list(c / gain * 32767) + [gain / s["f"]])
    z_bits = int(np.floor(np.log2(32767 / (HEADROOM * largest["bert.z"]))))
    norm_shifts, norms, residual = [], [], []
    for i, (name, to, came) in enumerate((("attention.LayerNorm", "m", "x"), ("full_layer_layer_norm", "x", "m"))):
        factor = model.w[p + name + ".weight"] / 2.0**z_bits / s[to]
        shift = min(15, int(np.floor(np.log2(32767 / np.abs(factor).max()))))
        norm_shifts.append(shift)
        norms.append(np.stack([s16(factor * 2.0**shift).reshape(-1, 8),
                               s16(model.w[p + name + ".bias"] / s[to] + .5).reshape(-1, 8)], 1).reshape(-1))
        residual.append(s[came] / s[f"t{i}"] * 32768)
    eight = lambda values: np.repeat(s16(values), 8)            # SIMD registers hold each constant 8 times
    head = np.array([z_bits, *scores, *exp_shifts, gelu_shift, *norm_shifts], "<i4").tobytes()
    head += np.array(mix + [s["x"]], "<f4").tobytes()
    head += bytes(-len(head) % 16)
    body = b"".join(eight(c).tobytes() for c in curves) + eight(residual).tobytes()
    data = head + body + b"".join(n.tobytes() for n in norms) + np.concatenate(out).tobytes()
    weights = b"".join(w.tobytes() for w in weights)
    return [("bert.tables", BYTES, (1, len(data)), data), ("bert.weights", BYTES, (1, len(weights)), weights)]


def taps(w):
    """[out, in, taps] -> [out, (tap, in)], the inputs padded to 16: frames are stored so"""
    w = np.pad(w, ((0, 0), (0, -w.shape[1] % 16 if w.shape[2] > 1 else 0), (0, 0)))
    return w.transpose(0, 2, 1).reshape(len(w), -1)


def phases(w, stride):
    """A transposed convolution [in, out, 2 * stride] -> [(phase, out), (the input before, the input)]"""
    return np.concatenate([np.concatenate([w[:, :, p + stride].T, w[:, :, p].T], 1) for p in range(stride)])


def convert(folder, language, workers=None):
    """The file's bytes, from a folder with the published files"""
    model, lengths, stats, reach, largest, spectrum, har, gains = calibrate(folder, language, workers)
    har = HEADROOM * np.maximum(har, har.max() / 1000) / 32767         # a unit a band: they are of very different sizes
    entries = bert(model, largest)
    for name, w in model.w.items():
        if name.startswith("bert.encoder.albert") or name.startswith("bert.pooler") or name.endswith("token_type_embeddings.weight"):
            continue
        new = short(name)
        kind = "f32"
        if name == "bert.embeddings.position_embeddings.weight":
            w = w[:MAX_TOKENS] + model.w["bert.embeddings.token_type_embeddings.weight"][0]
        elif name.endswith("embeddings.weight") or name.endswith("embedding.weight"):
            pass
        elif name.startswith("decoder.generator.ups.") and w.ndim == 3:
            w, kind = phases(w, w.shape[2] // 2), "q8"
        elif name.startswith("decoder.generator.noise_convs.") and w.ndim == 3:         # rows of 24, as frames are stored
            w, kind = np.pad(w * har[:, None], ((0, 0), (0, 2), (0, 0))).transpose(0, 2, 1).reshape(len(w), -1), "q8"
        elif ".pool.weight" in name:
            w = w[:, 0].T
        elif w.ndim == 3 and w.shape[1] > 1 and w.shape[0] > 1:
            w, kind = taps(w), "q8"
        elif w.ndim == 2 and min(w.shape) > 9:
            kind = "q8"
        elif w.ndim > 2:
            w = w.reshape(len(w), -1)
        entries.append(matrix(new, w, kind))
    names = list(model.voices)
    styles = np.stack([model.voices[v][:MAX_TOKENS] for v in names]).reshape(-1, 256)
    unit = np.abs(styles).max() / 32767
    symbols = sorted((ord(c), i) for c, i in model.vocab.items())
    entries += [table("styles", np.rint(styles / unit), "<i2"), table("symbols", symbols, "<u4"),
                matrix("stats", stats.reshape(len(names) * len(lengths), -1), "f32"), matrix("reach", reach, "f32"),
                matrix("spectrum", spectrum, "f32"), matrix("har", har[None], "f32"), matrix("gains", gains[None], "f32"),
                matrix("lengths", np.array(lengths), "f32")]
    scales = [HEADROOM * largest[k] / 32767 for k in ("ups1", "post")]
    return pack(b"KTP1", [len(names), len(lengths), MAX_TOKENS, stats.shape[-1]], [unit, *scales], entries)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("language")
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    args.out.write_bytes(convert(args.folder, args.language))


if __name__ == "__main__":
    main()
