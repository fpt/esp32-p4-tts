# /// script
# requires-python = ">=3.11"
# dependencies = ["esptool>=5.0", "numpy>=2", "safetensors>=0.5"]
# ///
"""Downloads the model files of the language a project uses, and writes them to its board's partitions.

    uv run models.py flash --build build --port PORT     # after idf.py build
    uv run models.py verify --build build --port PORT    # whether the board holds them
    uv run models.py fetch LANGUAGE                      # only download (and convert), into ./models

The language comes from the project's configuration and the addresses from its partition table, both in the build
directory. Downloads are pinned by revision and SHA-256; once they are there, no network is needed.

A partition gets 16 bytes, little-endian (magic, length, CRC-32, 0), then the file: src/model_store.h. Partitions that
already hold their file are left alone. Without uv: pip install esptool numpy safetensors
"""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import urllib.request
import zlib
from pathlib import Path

import convert_chibi_tts
import convert_chibi_yomi
import convert_kitten

MODELS = Path.cwd() / "models"      # --models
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

KITTEN = ("KittenML/kitten-tts-2-pico", "a5632deac7d92f6178db814d933eba746a97f2dc")
KITTEN_FILES = {
    "config.json": "1600abd72549d49eca909e12778e3562a7999f2aa90686072952f48a427a63b2",
    "vocab.json": "f96ba7baac25095152c28d9d23bca33685cd7411aad802f9fb1c9a3d2b06d046",
}
KITTEN_LANGUAGES = {        # its code, and the files it has besides
    "german": ("de", {
        "kitten_tts_2_pico_de.safetensors": "f4d760d4a9a419847ef364a8add13b1136fb27cd6183ecf6430e456c8c6de748",
        "voices_de.npz": "fc4c7a8548f54e0378aa0d5e1b134a4d13ae9142b095edb2340248dc99a0398f",
    }),
    "spanish": ("es", {
        "kitten_tts_2_pico_es.safetensors": "da50b6a13bdc3180090681eabb3a971887f6158f9207211921cca3be0d0aacdf",
        "voices_es.npz": "832e908c27bc7f8e63dbd96e2a9b15c8e45c7c67b9fe2aff27435887ea2e7c07",
    }),
    "french": ("fr", {
        "kitten_tts_2_pico_fr.safetensors": "c33ef596048565d58f76e433894967d68d6af8c2c37d5217fdc2dc4f2f140818",
        "voices_fr.npz": "c5bc25dbe99e0e4823ff52a51edec5bfa06071790b048a928a020e3fbbd93e34",
    }),
    "italian": ("it", {
        "kitten_tts_2_pico_it.safetensors": "0f257bbbd2e9356d119e0a055ccf4db1b072f3ee7e1a91a68368e09971e90574",
        "voices_it.npz": "a43bcb3ab0b023145645bfd86ff2df3a6d4a254f345bfde8eae49ef209475374",
    }),
}

LEOKANI_FILES = {
    "lk_text": ("arduino/leokani-text.bin", "de212fc8018c94dc253631b69c2f94d6862c5a1142bf7f4b127351c922de193c"),
    "lk_7m": ("arduino/leokani-q8.bin", "7b6be8d6af96d33b2718d2c17bad0f5c1fe2fa36d50b5ff0e4ce2b10cd589413"),
}

# partition: the four bytes it starts with
PARTITIONS = {
    "english": {"lk_text": b"LKT1", "lk_7m": b"LKP1"},
    "japanese": {"ch_tts": b"CHTP", "ch_yomi": b"CHYP"},
    **{language: {"kitten": b"KTTP"} for language in KITTEN_LANGUAGES},
}
MAPPED = "lk_text"                  # read in place, which works in the first 16 MB of the flash only
MAPPED_LIMIT = 16 * 1024 * 1024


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


def kitten_file(language):
    """One language, converted by convert_kitten.py. That takes a while: the result is kept, by what it was made of."""
    folder, (code, files) = MODELS / "kitten-tts-2-pico", KITTEN_LANGUAGES[language]
    for path, want in {**KITTEN_FILES, **files}.items():
        download(KITTEN, path, want, folder / path)
    tools = Path(__file__).resolve().parent
    made_of = "".join(files.values()).encode() + b"".join((tools / name).read_bytes() for name in convert_kitten.MADE_BY)
    file = MODELS / f"kitten-{code}-{hashlib.sha256(made_of).hexdigest()[:8]}.bin"
    if not file.exists():
        print(f"converting {language}: this runs the voice over some sentences, and takes up to a few minutes", flush=True)
        part = file.with_suffix(".part")
        part.write_bytes(convert_kitten.convert(folder, code))
        part.replace(file)
    return file


def fetch(name, language):
    if name in LEOKANI_FILES:
        path, want = LEOKANI_FILES[name]
        return download(LEOKANI_7M, path, want, MODELS / Path(path).name)
    if name == "kitten":
        return kitten_file(language).read_bytes()
    return chibi_tts() if name == "ch_tts" else chibi_yomi()


def image(magic, data):
    """The partition's contents. Leokani's text data is published with the header, its voices without."""
    if data[:4] == magic:
        return data
    return magic + struct.pack("<III", len(data), zlib.crc32(data), 0) + data


def built(folder):
    """The language and the partitions (name: offset, size) of a built project"""
    config, table = folder / "config/sdkconfig.json", folder / "partition_table/partition-table.bin"
    for file in (config, table):
        if not file.exists():
            sys.exit(f"{file} is missing: build the project first, or name its build directory with --build")
    settings = json.loads(config.read_text())
    chosen = [language for language in PARTITIONS if settings.get(f"P4_TTS_LANGUAGE_{language.upper()}")]
    if not chosen:
        sys.exit(f"{config}: this project doesn't use p4_tts")
    data, partitions = table.read_bytes(), {}
    for at in range(0, len(data) - 31, 32):
        magic, _, _, offset, size, name = struct.unpack_from("<HBBII16s", data, at)
        if magic != 0x50AA:         # the checksum, or the end
            break
        partitions[name.rstrip(b"\0").decode()] = (offset, size)
    return chosen[0], partitions


def place(folder):
    """What the board should hold: name, offset and contents of each partition"""
    language, partitions = built(folder)
    out = []
    for name, magic in PARTITIONS[language].items():
        contents = image(magic, fetch(name, language))
        if name not in partitions:
            sys.exit(f"{language} needs a data partition {name} of at least {len(contents)} bytes in the partition table")
        offset, size = partitions[name]
        if len(contents) > size:
            sys.exit(f"partition {name} is too small: {size} bytes for {len(contents)}")
        if name == MAPPED and offset + size > MAPPED_LIMIT:
            sys.exit(f"partition {name} must lie in the first 16 MB of the flash: it is read in place")
        out.append((name, offset, contents))
    return out


def esptool(args, *command, **kw):
    return subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32p4", "--port", args.port,
                           "--baud", str(args.baud), *command], **kw)


def update(args):
    """Writes what differs; `verify` only tells"""
    missing = 0
    with tempfile.TemporaryDirectory() as folder:
        for name, offset, contents in place(args.build):
            file = Path(folder) / name
            file.write_bytes(contents)
            check = esptool(args, "verify-flash", hex(offset), file, capture_output=True, text=True)
            said = check.stdout + check.stderr
            if check.returncode == 0:
                print(f"{name}: on the board", flush=True)
            elif "mismatch" not in said.lower():
                sys.exit(f"{said}{name}: can't read the board")
            elif args.command == "verify":
                print(f"{name}: not on the board", flush=True)
                missing += 1
            else:
                print(f"{name}: writing {len(contents)} bytes at {offset:#x}", flush=True)
                esptool(args, "write-flash", hex(offset), file, check=True)
    return 1 if missing else 0


def main():
    global MODELS
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    only = commands.add_parser("fetch")
    only.add_argument("language", choices=PARTITIONS)
    boards = [commands.add_parser(name) for name in ("flash", "verify")]
    for command in boards:
        command.add_argument("--build", type=Path, default=Path("build"), help="the project's build directory")
        command.add_argument("--port", required=True)
        command.add_argument("--baud", type=int, default=460800)
    for command in (only, *boards):
        command.add_argument("--models", type=Path, default=MODELS, help="where downloads are kept (default: ./models)")
    args = parser.parse_args()
    MODELS = args.models.resolve()
    if args.command != "fetch":
        sys.exit(update(args))
    for name in PARTITIONS[args.language]:
        print(f"{name}: {len(fetch(name, args.language))} bytes")


if __name__ == "__main__":
    main()
