# p4-tts-runtime

On-device text to speech for the **ESP32-P4**, in **English and Japanese**. Text goes in, 24 kHz
PCM comes out, and nothing leaves the board.

The goal is to replace the cloud speech in
[muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk)'s P4 build with this
runtime, so that a Muse gadget speaks its replies locally.

> **Status: both languages work on the board**, from text to speech: English at 1.30× real time (the voice
> alone) and Japanese at 1.44× (reading included). They are separate apps for now. All speeds here are measured
> on our board.

## Approach

Neither candidate covers both languages, so the runtime uses one engine per language behind a
single API.

| | English | Japanese |
|---|---|---|
| Voice model | [Leokani-tts 7M](https://huggingface.co/milliwattlabs/leokani-tts-7M), 8-bit | [chibi-tts](https://github.com/simulacra-inc/chibi-tts) (4.5M) |
| Text front end | Leokani G2P, as `leokani-text.bin` | [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (10.3M) |
| Code for the P4 | Exists: [leokani-esp-idf](https://github.com/Milliwatt-Labs/leokani-esp-idf), C with P4 SIMD | Voice: `components/chibi`, our C port of [chibi-runtime](https://github.com/simulacra-inc/chibi-runtime) (Rust) with P4 SIMD. Text: `components/chibi` too |
| Speed on a P4 | 1.30× real time | 1.44× with reading, 1.51× the voice alone |
| Output | 24 kHz mono, streamed in steps | 24 kHz mono, an utterance at a time: a sentence, or its part up to a pause |

```
            ┌─ English ──► Leokani G2P ──► Leokani-tts ─┐
text ─► split into sentences,                           ├─► PCM ring ─► read()
        pick a language                                 │   (PSRAM)     24 kHz s16 mono
            └─ Japanese ─► chibi-yomi ───► chibi-tts ───┘
```

A sentence with any kana or kanji goes to the Japanese engine, which also reads English words
inside it as katakana. Everything else goes to the English one.

## Use

Needs ESP-IDF v6.0.3 in `~/esp/esp-idf-v6` and [uv](https://docs.astral.sh/uv/).

```sh
make models     # download the models and write them to the board over USB: once, a few minutes
make flash      # build and flash the development app
make say TEXT="Hello there."
make bench      # speed, silently
make dump TEXT="Hello there."   # save the speech as out/dump-0.wav
make test       # cancelling and replacing requests
```

The models have their own flash partitions, so flashing the app leaves them alone. Reading them from
a microSD card is planned.

Japanese has its own app, which replaces the English one on the board:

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

**PSRAM: yes, by file size.** All the model files together are smaller than the P4's 32 MB. The
SDK's app, frame buffers and working memory share that space, so the real headroom still has to be
measured.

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
5. **Both languages** side by side in one app: internal RAM and speed together, language
   routing, and the flash layout.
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
