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

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "models"
HUB = "https://huggingface.co/{repo}/resolve/{revision}/{path}"
LEOKANI_7M = ("milliwattlabs/leokani-tts-7M", "2a4b50fca9c21d81b26df3d73a4b6d0dee0b8b9c")

# partition: (magic, (repository, revision), path, SHA-256)
FILES = {
    "lk_text": (b"LKT1", LEOKANI_7M, "arduino/leokani-text.bin",
                "de212fc8018c94dc253631b69c2f94d6862c5a1142bf7f4b127351c922de193c"),
    "lk_7m": (b"LKP1", LEOKANI_7M, "arduino/leokani-q8.bin",
              "7b6be8d6af96d33b2718d2c17bad0f5c1fe2fa36d50b5ff0e4ce2b10cd589413"),
}


def fetch(name):
    """The model's bytes, downloaded unless models/ has them."""
    _, (repo, revision), path, want = FILES[name]
    file = MODELS / Path(path).name
    if file.exists() and hashlib.sha256(data := file.read_bytes()).hexdigest() == want:
        return data
    url = HUB.format(repo=repo, revision=revision, path=path)
    print(f"downloading {url}", flush=True)
    with urllib.request.urlopen(url, timeout=60) as response:
        data = response.read()
    if (got := hashlib.sha256(data).hexdigest()) != want:
        sys.exit(f"{url}: SHA-256 is {got}, expected {want}")
    MODELS.mkdir(exist_ok=True)
    file.write_bytes(data)
    return data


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
