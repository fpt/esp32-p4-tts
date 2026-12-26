"""Kitten TTS 2 Pico in float32 with numpy: what convert_kitten.py takes the ranges and statistics from, and the reference of
tests/check_kitten.py. It computes what the published PyTorch code does, but for the noise, which kitten_vocoder.c can repeat.

Signals are [time, channels]."""
import json
from pathlib import Path

import numpy as np
from safetensors.numpy import load_file

RATE, HOP = 24000, 600              # samples a frame of the durations
BLOCKS = ("noise_res.0", "resblocks.0", "resblocks.1", "noise_res.1", "resblocks.2", "resblocks.3")
BANDS = 11                          # of the vocoder's STFT, 20 samples with a hop of 5
END = 10                            # the token after the phonemes


def normal(seed, n):
    """n values of N(0, 1) from their index: kitten_vocoder.c makes the same"""
    x = (np.arange(n, dtype=np.uint64) + np.uint64(seed) * np.uint64(0x9E3779B9)) & np.uint64(0xFFFFFFFF)
    for shift, factor in ((16, 0x85EBCA6B), (13, 0xC2B2AE35)):
        x = ((x ^ (x >> np.uint64(shift))) * np.uint64(factor)) & np.uint64(0xFFFFFFFF)
    x ^= x >> np.uint64(16)
    a, b = (x >> np.uint64(16)).astype(np.float64), (x & np.uint64(0xFFFF)).astype(np.float64)
    return (np.sqrt(-2 * np.log((a + .5) / 65536)) * np.cos(2 * np.pi * b / 65536)).astype(np.float32)


def conv(x, w, bias=None, dilation=1):
    """w: [out, in, taps], padded to the same length"""
    taps, pad = w.shape[2], (w.shape[2] - 1) // 2 * dilation
    padded = np.concatenate([np.zeros((pad, x.shape[1]), x.dtype), x, np.zeros((pad, x.shape[1]), x.dtype)])
    y = sum(padded[k * dilation : k * dilation + len(x)] @ w[:, :, k].T for k in range(taps))
    return y if bias is None else y + bias


def transposed(x, w, bias, stride, pad, extra=0):
    """w: [in, out, taps]"""
    taps, n = w.shape[2], (len(x) - 1) * stride - 2 * pad + w.shape[2] + extra
    y = np.zeros((n + 2 * pad + taps, w.shape[1]), x.dtype)
    for k in range(taps):
        y[k : k + len(x) * stride : stride] += x @ w[:, :, k]
    return y[pad : pad + n] + bias


def leaky(x, slope):
    return np.where(x > 0, x, slope * x)


def sigmoid(x):
    return 1 / (1 + np.exp(-x))


def gelu(x):
    return .5 * x * (1 + np.tanh(np.sqrt(2 / np.pi) * (x + .044715 * x**3)))


def layer_norm(x, eps, gamma=1, beta=0):
    return (x - x.mean(1, keepdims=True)) / np.sqrt(x.var(1, keepdims=True) + eps) * gamma + beta


class Model:
    """`watch(name, x)` is called with the signals whose ranges the converter needs. `fixed`: (mean, deviation) of the vocoder's
    normalisations by name, instead of those of the utterance."""

    def __init__(self, folder, language):
        config = json.loads((Path(folder) / "config.json").read_text())
        entry = config["languages"][language]
        shape = config["models"][entry["model"]]["architecture"]
        if config["type"] != "KITTEN2_TINY" or config["family"] != "pico" or shape["decoder"]["type"] != "istftnet_mini_2":
            raise SystemExit("not a Kitten TTS 2 Pico")
        raw = load_file(Path(folder) / entry["weights_file"])
        self.w = {}
        for name, a in raw.items():
            a = a.astype(np.float32)
            if name.endswith("weight_g"):       # weight normalisation: over all but the first axis
                v = raw[name[:-1] + "v"].astype(np.float32)
                self.w[name[:-2]] = a * v / np.sqrt((v**2).sum(tuple(range(1, v.ndim)), keepdims=True))
            elif not name.endswith("weight_v"):
                self.w[name] = a
        self.vocab = json.loads((Path(folder) / config["vocab"]).read_text())
        with np.load(Path(folder) / entry["voices"]) as pack:
            self.voices = {v["key"]: pack[v["key"]].astype(np.float32) for v in config["voices"][language]}
        self.watch = lambda name, x: None
        self.fixed = None

    def tokens(self, phonemes):
        return [0] + [self.vocab[c] for c in phonemes if c in self.vocab] + [END, 0]

    def style(self, voice, tokens):
        table = self.voices[voice]
        return table[min(tokens - 1, len(table) - 1)]

    def lstm(self, name, x):
        out = []
        for suffix in ("", "_reverse"):
            w = {k: self.w[f"{name}.{k}_l0{suffix}"] for k in ("weight_ih", "weight_hh", "bias_ih", "bias_hh")}
            n = w["weight_hh"].shape[1]
            given = x @ w["weight_ih"].T + w["bias_ih"] + w["bias_hh"]
            h, c, y = np.zeros(n, np.float32), np.zeros(n, np.float32), np.zeros((len(x), n), np.float32)
            for t in (reversed(range(len(x))) if suffix else range(len(x))):
                g = given[t] + w["weight_hh"] @ h
                i, f, o = sigmoid(g[:n]), sigmoid(g[n : 2 * n]), sigmoid(g[3 * n :])
                c = f * c + i * np.tanh(g[2 * n : 3 * n])
                y[t] = h = o * np.tanh(c)
            out.append(y)
        return np.concatenate(out, 1)

    def linear(self, name, x):
        return x @ self.w[name + ".weight"].T + self.w[name + ".bias"]

    def text(self, ids):
        x = self.w["text_encoder.embedding.weight"][ids]
        for i in range(2):
            p = f"text_encoder.cnn.{i}."
            x = conv(x, self.w[p + "0.weight"], self.w[p + "0.bias"])
            x = leaky(layer_norm(x, 1e-5, self.w[p + "1.gamma"], self.w[p + "1.beta"]), .2)
        return self.lstm("text_encoder.lstm", x)

    def bert(self, ids):
        e, p = "bert.embeddings.", "bert.encoder.albert_layer_groups.0.albert_layers.0."
        n, watch = len(ids), self.watch
        x = (self.w[e + "word_embeddings.weight"][ids] + self.w[e + "position_embeddings.weight"][:n]
             + self.w[e + "token_type_embeddings.weight"][0])
        x = layer_norm(x, 1e-12, self.w[e + "LayerNorm.weight"], self.w[e + "LayerNorm.bias"])
        x = self.linear("bert.encoder.embedding_hidden_mapping_in", x)
        watch("bert.x", x)
        for _ in range(12):
            q, k, v = (self.linear(p + "attention." + part, x).reshape(n, 6, 64).transpose(1, 0, 2)
                       for part in ("query", "key", "value"))
            s = q @ k.transpose(0, 2, 1)
            for h in range(6):
                for part, a in (("q", q), ("k", k), ("v", v), ("s", s)):
                    watch(f"bert.{part}{h}", a[h])
            s = np.exp((s - s.max(-1, keepdims=True)) / 8)
            a = (s / s.sum(-1, keepdims=True) @ v).transpose(1, 0, 2).reshape(n, 384)
            watch("bert.a", a)
            for i, (part, norm) in enumerate((("attention.dense", "attention.LayerNorm"), ("ffn_output", "full_layer_layer_norm"))):
                if i:
                    f = self.linear(p + "ffn", x)
                    watch("bert.f", f)
                    a = gelu(f)
                d = self.linear(p + part, a)
                watch(f"bert.t{i}", d)
                watch(f"bert.t{i}", x + d)
                z = layer_norm(x + d, 1e-12)
                watch("bert.z", z)
                x = z * self.w[p + norm + ".weight"] + self.w[p + norm + ".bias"]
                watch(("bert.m", "bert.x")[i], x)
        return x

    def gamma_beta(self, name, style):
        h = self.linear(name + ".fc", style)
        return 1 + h[: len(h) // 2], h[len(h) // 2 :]

    def adain(self, name, x, style):
        gamma, beta = self.gamma_beta(name, style)
        fixed = self.fixed and self.fixed.get(name)
        mean, deviation = fixed if fixed else (x.mean(0), np.sqrt(x.var(0) + 1e-5))
        z = (x - mean) / deviation
        if name + ".norm.weight" in self.w:
            z = z * self.w[name + ".norm.weight"] + self.w[name + ".norm.bias"]
        return gamma * z + beta

    def adain_block(self, name, x, style, up=False):
        """AdainResBlk1d"""
        y = leaky(self.adain(name + ".norm1", x, style), .2)
        if up:
            w = self.w[name + ".pool.weight"][:, 0]                 # [channels, taps], a filter a channel
            z = np.zeros((2 * len(x) + 1, x.shape[1]), np.float32)
            for k in range(3):
                z[k : k + 2 * len(x) : 2][: len(x)] += (y * w[:, k])[: len(z[k::2])]
            y, x = z[1:] + self.w[name + ".pool.bias"], np.repeat(x, 2, 0)
        y = conv(y, self.w[name + ".conv1.weight"], self.w[name + ".conv1.bias"])
        y = leaky(self.adain(name + ".norm2", y, style), .2)
        y = conv(y, self.w[name + ".conv2.weight"], self.w[name + ".conv2.bias"])
        if name + ".conv1x1.weight" in self.w:
            x = x @ self.w[name + ".conv1x1.weight"][:, :, 0].T
        return (x + y) / np.float32(np.sqrt(2))

    def prosody(self, hidden, style, speed=1., durations=None):
        """Frames a token; then for the frames F0 and energy, two values each. `durations`: use these, for a comparison."""
        p, n = "predictor.", len(hidden)
        side = np.repeat(style[None], n, 0)
        x = np.concatenate([self.linear("bert_encoder", hidden), side], 1)
        for i in (0, 2):
            y = self.lstm(f"{p}text_encoder.lstms.{i}", x)
            gamma, beta = self.gamma_beta(f"{p}text_encoder.lstms.{i + 1}", style)
            x = np.concatenate([layer_norm(y, 1e-5) * gamma + beta, side], 1)
        long = sigmoid(self.linear(p + "duration_proj.linear_layer", self.lstm(p + "lstm", x))).sum(1) / speed
        self.watch("durations", long[:, None])
        durations = np.maximum(1, np.rint(long)).astype(int) if durations is None else durations
        shared, out = self.lstm(p + "shared", np.repeat(x, durations, 0)), []
        for kind in ("F0", "N"):
            y = shared
            for i in range(3):
                y = self.adain_block(f"{p}{kind}.{i}", y, style, up=i == 1)
            out.append((y @ self.w[f"{p}{kind}_proj.weight"][0, :, 0] + self.w[f"{p}{kind}_proj.bias"][0]).astype(np.float32))
        return durations, *out

    def decoder(self, text, f0, energy, style):
        """80 frames a second, from the text encoder's output by frame"""
        curves = [conv(np.asarray(c)[:, None], self.w[f"decoder.{k}_conv.weight"], self.w[f"decoder.{k}_conv.bias"])[::2]
                  for k, c in (("F0", f0), ("N", energy))]
        x = self.adain_block("decoder.encode", np.concatenate([text, *curves], 1), style)
        side = [text @ self.w["decoder.asr_res.0.weight"][:, :, 0].T + self.w["decoder.asr_res.0.bias"], *curves]
        for i in range(4):
            x = self.adain_block(f"decoder.decode.{i}", np.concatenate([x, *side], 1), style, up=i == 3)
        return x

    def source(self, f0, seed):
        """Harmonics of F0 (80 values a second) and noise at 24 kHz"""
        n, w = len(f0) * 300, self.w["decoder.generator.m_source.l_linear.weight"][0].astype(np.float64)
        turns = np.cumsum(f0.astype(np.float64) / RATE) * 300
        at = np.clip((np.arange(n) + .5) / 300 - .5, 0, len(f0) - 1)
        phase = 2 * np.pi * np.interp(at, np.arange(len(f0)), turns)
        voiced = np.repeat(f0 > 10, 300)
        tone = sum(w[h] * np.sin((h + 1) * phase) for h in range(9)) * .1 * voiced
        noise = np.sqrt((w**2).sum()) * np.where(voiced, .003, .1 / 3) * normal(seed, n)
        return np.tanh(tone + noise + self.w["decoder.generator.m_source.l_linear.bias"][0]).astype(np.float32)

    def spectrum(self, wave):
        """Magnitudes and phases, 4800 frames a second and one more"""
        padded = np.concatenate([wave[10:0:-1], wave, wave[-2:-12:-1]])
        window = .5 - .5 * np.cos(2 * np.pi * np.arange(20) / 20)
        s = np.fft.rfft(np.lib.stride_tricks.sliding_window_view(padded, 20)[::5] * window)
        return np.concatenate([np.abs(s), np.angle(s)], 1).astype(np.float32)

    def block(self, name, x, style):
        """AdaINResBlock1"""
        g = "decoder.generator." + name
        for j in range(3):
            h = x
            for part, dilation in (("1", (1, 3, 5)[j]), ("2", 1)):
                self.watch(f"{name}.{j}.{part}", h)
                y = self.adain(f"{g}.adain{part}.{j}", h, style)
                alpha = self.w[f"{g}.alpha{part}.{j}"].reshape(-1)
                y = y + np.sin(alpha * y) ** 2 / alpha
                h = conv(y, self.w[f"{g}.convs{part}.{j}.weight"], self.w[f"{g}.convs{part}.{j}.bias"], dilation)
            self.watch(f"{name}.{j}.3", h)
            x = x + h
        self.watch(f"{name}.3.1", x)
        return x

    def generator(self, x, f0, style, seed):
        g, w = "decoder.generator.", self.w
        har = self.spectrum(self.source(f0, seed))
        self.watch("har", har)
        for i in range(2):
            x = leaky(x, .1)
            self.watch(f"ups{i}", x)
            if i == 0:
                padded = np.concatenate([np.zeros((3, 22), np.float32), har, np.zeros((12, 22), np.float32)])
                n = (len(har) + 6 - 12) // 6 + 1
                frames = np.lib.stride_tricks.sliding_window_view(padded, 12, 0)[::6][:n]       # [n, 22, 12]
                h = np.einsum("tik,oik->to", frames, w[g + "noise_convs.0.weight"], optimize=True) + w[g + "noise_convs.0.bias"]
            else:
                h = har @ w[g + "noise_convs.1.weight"][:, :, 0].T + w[g + "noise_convs.1.bias"]
            h = self.block(f"noise_res.{i}", h, style)
            x = transposed(x, w[g + f"ups.{i}.weight"], w[g + f"ups.{i}.bias"], (10, 6)[i], (5, 3)[i])
            if i:
                x = np.concatenate([x[1:2], x])
            self.watch(f"ups{i}.out", x)
            x = x + h
            x = (self.block(f"resblocks.{2 * i}", x, style) + self.block(f"resblocks.{2 * i + 1}", x, style)) / 2
        x = leaky(x, .01)
        self.watch("post", x)
        x = conv(x, w[g + "conv_post.weight"], w[g + "conv_post.bias"])
        self.watch("spectrum", x)
        s = np.exp(x[:, :BANDS]) * np.exp(1j * np.sin(x[:, BANDS:]))
        window = .5 - .5 * np.cos(2 * np.pi * np.arange(20) / 20)
        frames, n = np.fft.irfft(s, 20) * window, (len(s) - 1) * 5 + 20
        wave, weight = np.zeros(n), np.zeros(n)
        for k in range(20):
            wave[k : k + 5 * len(s) : 5] += frames[:, k]
            weight[k : k + 5 * len(s) : 5] += window[k] ** 2
        return (wave / np.maximum(weight, 1e-11))[10:-10].astype(np.float32)

    def frames(self, ids, style, speed=1.):
        """All but the generator: durations, F0, the decoder's output"""
        text = self.text(ids)
        durations, f0, energy = self.prosody(self.bert(ids), style[128:], speed)
        return durations, f0, self.decoder(np.repeat(text, durations, 0), f0, energy, style[:128])

    def speak(self, ids, style, speed=1., seed=0):
        durations, f0, x = self.frames(ids, style, speed)
        return self.generator(x, f0, style[:128], seed), durations
