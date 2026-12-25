"""Downloads the pinned model files and writes them to the board's model partitions over USB serial.

    uv run tools/models.py fetch
    uv run tools/models.py flash --port PORT [partition ...]

A partition gets 16 bytes, little-endian (magic, length, CRC-32, 0), then the file: components/p4_tts/model_store.h.
Partitions that already hold their file are left alone.
"""
import argparse
import csv
import hashlib
import struct
import subprocess
import sys
import tempfile
import urllib.request
import zlib
from pathlib import Path

import convert_chibi_tts
import convert_chibi_yomi

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "models"
HUB = "https://huggingface.co/{repo}/resolve/{revision}/{path}"
LEOKANI_7M = ("milliwattlabs/leokani-tts-7M", "2a4b50fca9c21d81b26df3d73a4b6d0dee0b8b9c")

CHIBI_TTS = ("simulacra-inc/chibi-tts", "f1d97065f3bd87586e2af41aef24e9acc8569c95")
CHIBI_TTS_FILES = {
    "config.json": "e45b8c853a4b15a78cbabbbe1d7a8524c1f378fe33ead0d3528044b94651d52a",
    "model.safetensors": "863f3fa6dce356eb328f31266a624e83976b74df57d5e5d703c78aba40eb9092",
}

CHIBI_YOMI = ("simulacra-inc/chibi-yomi", "d76d99c3c193db5bdd3086cb1723e80fb70749fd")
CHIBI_YOMI_FILES = {
    "config.json": "53fdf23178303f662c08dbc213bc911945bb7c558948c305a466d5aac886de1b",
    "model.safetensors": "e39c28fdb8f839eb19b36f0d000b7000e5476e68c3a26f4c409241d8578037c0",
    "words.tsv": "81fe65501b38d1428b8b23b721163d4cd80a2add9789f30fa1b66f799c0e5c3e",
}

# partition: (magic, (repository, revision), path, SHA-256)
FILES = {
    "lk_text": (b"LKT1", LEOKANI_7M, "arduino/leokani-text.bin",
                "de212fc8018c94dc253631b69c2f94d6862c5a1142bf7f4b127351c922de193c"),
    "lk_7m": (b"LKP1", LEOKANI_7M, "arduino/leokani-q8.bin",
              "7b6be8d6af96d33b2718d2c17bad0f5c1fe2fa36d50b5ff0e4ce2b10cd589413"),
    "ch_tts": (b"CHTP", CHIBI_TTS, None, None),     # chibi_tts() makes it
    "ch_yomi": (b"CHYP", CHIBI_YOMI, None, None),
}


def download(source, path, want, file):
    """The file's bytes, downloaded unless it is there already"""
    repo, revision = source
    if file.exists() and hashlib.sha256(data := file.read_bytes()).hexdigest() == want:
        return data
    url = HUB.format(repo=repo, revision=revision, path=path)
    print(f"downloading {url}", flush=True)
    with urllib.request.urlopen(url, timeout=60) as response:
        data = response.read()
    if (got := hashlib.sha256(data).hexdigest()) != want:
        sys.exit(f"{url}: SHA-256 is {got}, expected {want}")
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_bytes(data)
    return data


def chibi_tts():
    """The checkpoint, converted to int8 (convert_chibi_tts.py)"""
    folder = MODELS / "chibi-tts-small"
    for path, want in CHIBI_TTS_FILES.items():
        download(CHIBI_TTS, path, want, folder / path)
    data = convert_chibi_tts.convert(folder)
    (MODELS / "chibi-tts-q8.bin").write_bytes(data)
    return data


def chibi_yomi():
    folder = MODELS / "chibi-yomi"
    for path, want in CHIBI_YOMI_FILES.items():
        download(CHIBI_YOMI, path, want, folder / path)
    data = convert_chibi_yomi.convert(folder)
    (MODELS / "chibi-yomi-q8.bin").write_bytes(data)
    return data


def fetch(name):
    if name in ("ch_tts", "ch_yomi"):
        return chibi_tts() if name == "ch_tts" else chibi_yomi()
    _, source, path, want = FILES[name]
    return download(source, path, want, MODELS / Path(path).name)


def image(magic, data):
    """The partition's contents. Leokani's text data is published with the header, its voices without."""
    if data[:4] == magic:
        return data
    return magic + struct.pack("<III", len(data), zlib.crc32(data), 0) + data


def partitions():
    lines = (line for line in (ROOT / "partitions.csv").read_text().splitlines() if not line.startswith("#"))
    return {row[0].strip(): (int(row[3], 0), int(row[4], 0)) for row in csv.reader(lines) if row}


def esptool(args, *command, **kw):
    return subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32p4", "--port", args.port,
                           "--baud", str(args.baud), *command], **kw)


def flash(args):
    table = partitions()
    with tempfile.TemporaryDirectory() as folder:
        for name in args.partition or FILES:
            data, (offset, size) = fetch(name), table[name]
            contents = image(FILES[name][0], data)
            if len(contents) > size:
                sys.exit(f"{name}: {len(contents)} bytes don't fit in {size}")
            file = Path(folder) / name
            file.write_bytes(contents)
            if esptool(args, "verify-flash", hex(offset), file, capture_output=True).returncode == 0:
                print(f"{name}: already on the board")
                continue
            print(f"{name}: writing {len(contents)} bytes at {offset:#x}", flush=True)
            esptool(args, "write-flash", hex(offset), file, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("fetch")
    upload = commands.add_parser("flash")
    upload.add_argument("--port", required=True)
    upload.add_argument("--baud", type=int, default=2000000)
    upload.add_argument("partition", nargs="*", choices=[[], *FILES])
    args = parser.parse_args()
    if args.command == "flash":
        flash(args)
    else:
        for name in FILES:
            fetch(name)


if __name__ == "__main__":
    main()
