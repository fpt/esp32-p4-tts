# p4-tts-runtime

On-device text to speech for the **ESP32-P4**, in **English and Japanese**. Text goes in, 24 kHz
PCM comes out, and nothing leaves the board.

The goal is to replace the cloud speech in
[muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk)'s P4 build with this
runtime, so that a Muse gadget speaks its replies locally.

> **Status: both languages work side by side** in one app, also within one text: English at 1.27× real time and
> Japanese at 1.42×, from text to speech. All speeds here are measured on our board. Not in Muse yet.
> The intended design, [docs/CONCEPT.md](docs/CONCEPT.md), has one language per build or instance: both at once is
> an experiment to measure the limits.

## Approach

Neither candidate covers both languages, so the runtime uses one engine per language behind a
single API.

| | English | Japanese |
|---|---|---|
| Voice model | [Leokani-tts 7M](https://huggingface.co/milliwattlabs/leokani-tts-7M), 8-bit | [chibi-tts](https://github.com/simulacra-inc/chibi-tts) (4.5M) |
| Text front end | Leokani G2P, as `leokani-text.bin` | [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (10.3M) |
| Code for the P4 | Exists: [leokani-esp-idf](https://github.com/Milliwatt-Labs/leokani-esp-idf), C with P4 SIMD | Voice: `components/chibi`, our C port of [chibi-runtime](https://github.com/simulacra-inc/chibi-runtime) (Rust) with P4 SIMD. Text: `components/chibi` too |
| Speed on a P4 | 1.27× real time, 1.30× the voice alone | 1.42× real time |
| Output | 24 kHz mono, streamed in steps | 24 kHz mono, an utterance at a time: a sentence, or its part up to a pause |

```
            ┌─ English ──► Leokani G2P ──► Leokani-tts ─┐
text ─► split into sentences,                           ├─► PCM ring ─► read()
        pick a language                                 │   (PSRAM)     24 kHz s16 mono
            └─ Japanese ─► chibi-yomi ───► chibi-tts ───┘
```

A sentence with any kana, kanji or Japanese punctuation goes to the Japanese engine, which also reads English
words inside it as katakana. One with two or more words in Latin letters goes to the English one. Others ("OK.",
"12:30") go with the sentences around them. Only one engine works at a time, so they share the cores, the
synthesis task and the ring.

## Use

Needs ESP-IDF v6.0.3 in `~/esp/esp-idf-v6` and [uv](https://docs.astral.sh/uv/).

```sh
make models     # download the models and write them to the board over USB: once, a few minutes
make flash      # build and flash the development app
make say TEXT="Good morning! おはようございます。"
make bench      # speed, silently
make dump TEXT="Hello there."   # save the speech as out/dump-0.wav
make test       # cancelling and replacing requests
```

The models have their own flash partitions, so flashing the app leaves them alone. Reading them from
a microSD card is planned.

The Japanese engine also has an app of its own for its development, which replaces the other on the board:

```sh
make flash APP=ja
make bench APP=ja
make say TEXT="こんにちは。"    # or the number of a prepared utterance in japanese/main/utterances.h
make test APP=ja        # the SIMD kernels, and that the board reads like this computer
make check              # compares the engine with PyTorch, on this computer
```

`components/p4_tts` is the runtime ([p4_tts.h](components/p4_tts/include/p4_tts.h)) and `main/` its
development app, driven from the serial console. `components/chibi` is the Japanese engine
([chibi_yomi.h](components/chibi/include/chibi_yomi.h) reads, [chibi_tts.h](components/chibi/include/chibi_tts.h)
speaks) and `japanese/` its app.

## Will it fit?

**PSRAM: alone yes, with Muse probably not as it is.** With both languages loaded, the runtime holds 25.9 of the
33.2 million bytes that are free in our app, and 27.6 while speaking. Muse's own program takes about 3 million
of the rest, before its frame buffers and network buffers. Ways to need less, not tried yet: chibi in int4 (about
5.8 million), and keeping the tables and embeddings that are read rarely in flash (1 to 2 million).

**Internal RAM: probably.** The two run with 160 KB free before they start, at 1.32× on mixed text, and with
128 KB at 1.28×. What Muse leaves free is not measured yet.

**Flash: not without a decision.** The SDK's partition table fills the first 16 MB of the board's
32 MB, and both languages together need more than the 16 MB (16.8 million bytes) left:

| Data | Bytes |
|---|---:|
| Leokani 7M voice, 8-bit | 7,406,340 |
| Leokani text data | 4,158,116 |
| chibi-tts: int4 (published file) / int8 (ours) | 3,100,096 / 4,869,568 |
| chibi-yomi: int4 (published file) / int8 with the word list (ours) | 6,764,960 / 10,824,704 |
| chibi-yomi English word list, for the int4 file | 193,974 |
| **All, chibi in int4 / int8** | **21.6 / 27.3 million** |

The ways out are to reclaim SDK partitions this build may not use (`apps`, `files` and `mg_queue`
hold about 7.8 MB) or to load models from a microSD card, which is the plan.

**Speed: yes, but Japanese starts late.** Speech is made faster than it plays. The wait before it starts
is 0.6-2.4 s, and after a very short first sentence the next one can be late (0.3 s of extra silence after
「こんばんは。」):

- chibi-yomi reads a whole sentence first: about 19 ms a character, 0.57 s for 31 characters.
- chibi-tts attends over the whole utterance, so no audio comes out until its networks are done:
  0.5-0.7 s for a 1.1-1.5 s utterance, 2.2 s for 4 s, 4.7 s for 7 s. So a sentence is cut at its pauses, and
  later parts are made while the first one plays.

## Roadmap

1. ~~**English on the board**~~: 1.30× real time with ESP-IDF 6.0.3, also with the SDK's cache
   setting.
2. ~~**One API**~~: `start` / `read` / `state` / `cancel`, matching the SDK's `muse_tts.h`.
3. ~~**Japanese voice**~~: chibi-tts in C, checked on the host against PyTorch, 1.51× real time.
4. ~~**Japanese text**~~: chibi-yomi in C. In int8 it reads 123 of 124 test sentences exactly as the original does.
5. **Both languages** side by side: ~~one app, language routing, speed and internal RAM together~~. Open: less
   PSRAM, and the flash layout or microSD.
6. **Muse.** Register the runtime as the SDK's TTS provider in place of `openai_tts`, and test it
   alongside the display, Wi-Fi and wake word.

## Hardware

Waveshare **ESP32-P4-WIFI6-Touch-LCD-4.3**: ESP32-P4 rev v3.2 at 400 MHz, 32 MB PSRAM, 32 MB flash,
ES8311 codec and speaker amplifier. The console and flashing go through its CH343 USB-UART. On
macOS, install WCH's CH34x driver; the port is then `/dev/cu.wchusbserial*`.

## Toolchain

ESP-IDF **v6.0.3**, the only version muse-gadget-sdk supports.

## Licences

The models are not part of this repository. They are downloaded and flashed separately.

| Part | Licence |
|---|---|
| leokani-esp-idf code | MIT |
| Leokani voices | [Milliwatt Labs Model License 1.0](https://milliwattlabs.com/license/): free up to US$1M annual revenue; commercial use needs a free registration; the audio watermark must stay |
| Leokani G2P data | CC BY 4.0, attribution required |
| chibi-tts, chibi-yomi, chibi-runtime: code and weights | Apache-2.0 |

This project's own licence is not chosen yet.
