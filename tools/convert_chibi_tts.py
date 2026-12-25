"""Converts the chibi-tts checkpoint to the file components/chibi reads.

    uv run tools/convert_chibi_tts.py models/chibi-tts-small models/chibi-tts-f32.bin --weights f32

tools/models.py makes the int8 file for the board by itself.

The file (little-endian; components/chibi/src/chibi_file.h):
  "CHT1", version, number of tensors, 0
  the configuration: CONFIG in this order, u32 then f32
  a table entry a tensor: name[40], kind, rows, columns, offset
  the tensors, each 16-byte aligned

Kinds: 0 float32 [rows, columns]. 1 int8 [rows, columns] with every row padded to 16 bytes, then a float32 scale a
row. Matrices are [outputs, inputs]. 2 bytes [rows, columns].
"""
import argparse
import json
import struct
from pathlib import Path

import numpy as np
from safetensors.numpy import load_file

INTS = ["channels", "heads", "feedforward", "kernel", "encoder_layers", "prosody_layers", "acoustic_layers",
        "predictor_channels", "hop", "sample_rate", "synth_fft", "synth_hop", "noise_fft", "noise_hop", "cep_causal",
        "cep_anti", "noise_cep", "max_tokens", "max_frames", "phase_noise_smooth"]
FLOATS = ["harmonic_limit", "f0_min", "f0_max", "pitch_reference_hz", "phase_noise_start", "phase_noise_full"]
MATRICES = (".attention.qkv.weight", ".attention.out.weight", ".expand.weight", ".project.weight")
CONVOLUTIONS = ("duration.conv1.weight", "duration.conv2.weight")
F32, Q8, BYTES = 0, 1, 2
PHONE, VOWEL, EDGE = 1, 2, 4
NOT_PHONES = ("<pad>", "<bos>", "<eos>", "<sp>", "_", "?", "!")


def quantize(matrix):
    """int8 with a scale a row: the largest weight of each output becomes 127."""
    scale = np.abs(matrix).max(1) / 127
    scale[scale == 0] = 1
    values = np.rint(matrix / scale[:, None]).astype(np.int8)
    padded = np.zeros((matrix.shape[0], -(-matrix.shape[1] // 16) * 16), np.int8)
    padded[:, : matrix.shape[1]] = values
    return padded.tobytes() + scale.astype("<f4").tobytes()


def flags(symbol):
    return (PHONE * (symbol not in NOT_PHONES) | VOWEL * (symbol in ("a", "i", "u", "e", "o"))
            | EDGE * (symbol in ("<bos>", "<eos>")))


def convert(checkpoint, weights="q8"):
    """The file's bytes, from a folder with config.json and model.safetensors"""
    config = json.loads((checkpoint / "config.json").read_text())
    if config["model"] != "chibi-tts" or config["format"] != 1:
        raise SystemExit("not a chibi-tts checkpoint of format 1")
    symbols = config["input"]["symbols"]
    entries = [("symbol_flags", BYTES, (1, len(symbols)), bytes(map(flags, symbols))),
               ("phase_noise", F32, (1, len(config["voices"])), np.array(config["phase_noise"], "<f4").tobytes())]
    for name, array in sorted(load_file(checkpoint / "model.safetensors").items()):
        if name in CONVOLUTIONS:                        # [out, in, taps] -> [out, (tap, in)]
            array = array.transpose(0, 2, 1).reshape(array.shape[0], -1)
        elif name.endswith("depthwise.weight"):         # [channels, 1, taps] -> [taps, channels]
            array = array[:, 0, :].T
        array = np.atleast_2d(array).astype("<f4")
        if weights == "q8" and (name in CONVOLUTIONS or name.endswith(MATRICES)):
            entries.append((name, Q8, array.shape, quantize(array)))
        else:
            entries.append((name, F32, array.shape, array.tobytes()))
    head = struct.pack("<4sIII", b"CHT1", 1, len(entries), 0)
    head += struct.pack(f"<{len(INTS)}I{len(FLOATS)}f", *(config[k] for k in INTS), *(config[k] for k in FLOATS))
    at = len(head) + 56 * len(entries)
    table, body = b"", b""
    for name, kind, shape, data in entries:
        pad = -(at + len(body)) % 16
        body += bytes(pad)
        table += struct.pack("<40sIIII", name.encode(), kind, *shape, at + len(body))
        body += data
    return head + table + body


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--weights", choices=["q8", "f32"], default="q8")
    args = parser.parse_args()
    args.out.write_bytes(convert(args.checkpoint, args.weights))


if __name__ == "__main__":
    main()
