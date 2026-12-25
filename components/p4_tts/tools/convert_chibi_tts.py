"""Converts the chibi-tts checkpoint to the file the Japanese engine reads.

    uv run --with numpy --with safetensors tools/convert_chibi_tts.py models/chibi-tts-small models/chibi-tts-f32.bin --weights f32

models.py makes the int8 file for the board by itself. The format is in chibi_file.py.
"""
import argparse
import json
from pathlib import Path

import numpy as np
from safetensors.numpy import load_file

from chibi_file import BYTES, matrix, pack

INTS = ["channels", "heads", "feedforward", "kernel", "encoder_layers", "prosody_layers", "acoustic_layers",
        "predictor_channels", "hop", "sample_rate", "synth_fft", "synth_hop", "noise_fft", "noise_hop", "cep_causal",
        "cep_anti", "noise_cep", "max_tokens", "max_frames", "phase_noise_smooth"]
FLOATS = ["harmonic_limit", "f0_min", "f0_max", "pitch_reference_hz", "phase_noise_start", "phase_noise_full"]
MATRICES = (".attention.qkv.weight", ".attention.out.weight", ".expand.weight", ".project.weight")
CONVOLUTIONS = ("duration.conv1.weight", "duration.conv2.weight")
PHONE, VOWEL, EDGE = 1, 2, 4
NOT_PHONES = ("<pad>", "<bos>", "<eos>", "<sp>", "_", "?", "!")


def flags(symbol):
    return (PHONE * (symbol not in NOT_PHONES) | VOWEL * (symbol in ("a", "i", "u", "e", "o"))
            | EDGE * (symbol in ("<bos>", "<eos>")))


def convert(checkpoint, weights="q8"):
    """The file's bytes, from a folder with config.json and model.safetensors"""
    config = json.loads((checkpoint / "config.json").read_text())
    if config["model"] != "chibi-tts" or config["format"] != 1:
        raise SystemExit("not a chibi-tts checkpoint of format 1")
    symbols = config["input"]["symbols"]
    if symbols[:8] != ["<pad>", "<bos>", "<eos>", "<sp>", "<unk>", "_", "?", "!"] or len(symbols) != 53:
        raise SystemExit("not the symbols of layout ja-l1-1, which chibi_text.h lists")
    entries = [("symbol_flags", BYTES, (1, len(symbols)), bytes(map(flags, symbols))),
               matrix("phase_noise", np.array(config["phase_noise"]), "f32")]
    for name, array in sorted(load_file(checkpoint / "model.safetensors").items()):
        if name in CONVOLUTIONS:                        # [out, in, taps] -> [out, (tap, in)]
            array = array.transpose(0, 2, 1).reshape(array.shape[0], -1)
        elif name.endswith("depthwise.weight"):         # [channels, 1, taps] -> [taps, channels]
            array = array[:, 0, :].T
        # "acoustic_stack" would not fit in the 39 characters of a name.
        entries.append(matrix(name.replace("_stack.", "."), array, weights if name in CONVOLUTIONS or name.endswith(MATRICES) else "f32"))
    return pack(b"CHT1", [config[k] for k in INTS], [config[k] for k in FLOATS], entries)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--weights", choices=["q8", "f32"], default="q8")
    args = parser.parse_args()
    args.out.write_bytes(convert(args.checkpoint, args.weights))


if __name__ == "__main__":
    main()
