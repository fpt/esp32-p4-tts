# p4-tts-runtime

On-device text to speech for the **ESP32-P4**, in **English and Japanese**. Text goes in, 24 kHz
PCM comes out, and nothing leaves the board.

The goal is to replace the cloud speech in
[muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk)'s P4 build with this
runtime, so that a Muse gadget speaks its replies locally.

> **Status: English and Japanese both work on the board**, from text to speech, at 1.27× and 1.41× real time. An
> application links one of them. All speeds here are measured on our board. Not in Muse yet.
> [docs/CONCEPT.md](docs/CONCEPT.md) describes the intended design.

## Approach

One engine per language behind a single API. The application names the one it wants, and only that one is linked
into it:

```c
p4_tts_init(&p4_tts_japanese);      /* or &p4_tts_english */
p4_tts_start("こんにちは。");
```

Or, for a text that is still being written:

```c
p4_tts_open();
p4_tts_append("こんば");            /* fragments of any size, as they come */
p4_tts_append("んは。今日は");       /* 「こんばんは。」 is spoken from here on */
p4_tts_finish();
```

Either way, `p4_tts_read()` returns the speech as it is made. In fragments, a text sounds exactly as it does whole.

| | English | Japanese |
|---|---|---|
| Voice model | [Leokani-tts 7M](https://huggingface.co/milliwattlabs/leokani-tts-7M), 8-bit | [chibi-tts](https://github.com/simulacra-inc/chibi-tts) (4.5M) |
| Text front end | Leokani G2P, as `leokani-text.bin` | [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) (10.3M) |
| Code for the P4 | Exists: [leokani-esp-idf](https://github.com/Milliwatt-Labs/leokani-esp-idf), C with P4 SIMD | Voice: `components/chibi`, our C port of [chibi-runtime](https://github.com/simulacra-inc/chibi-runtime) (Rust) with P4 SIMD. Text: `components/chibi` too |
| Speed on a P4 | 1.27× real time, 1.30× the voice alone | 1.41× real time |
| Output | 24 kHz mono, streamed in steps | 24 kHz mono, an utterance at a time: a sentence, or its part up to a pause |

```
text ─► engine: English   Leokani G2P ─► Leokani-tts ─┐
        or      Japanese  chibi-yomi ──► chibi-tts ───┴─► PCM ring ─► scheduler ─► read()
                                                          (PSRAM)                  24 kHz s16 mono
```

A text is spoken sentence by sentence. The engine tells where the first complete one ends: after its mark, once more text
follows or none has come for 0.3 s, but not at "Dr." or in the middle of "3.5".

The scheduler decides when playback may start. An engine says how long each piece of speech is and what it expects
to make next; if a short opening would end before the next piece is ready, playback waits just long enough, up to
`CONFIG_P4_TTS_LONGEST_HOLD_MS` (1.5 s). The Japanese engine also reads English words, as katakana.

## Use

Needs ESP-IDF v6.0.3 in `~/esp/esp-idf-v6` and [uv](https://docs.astral.sh/uv/).

```sh
make models     # download the models and write them to the board over USB: once, a few minutes
make flash      # build and flash the development app
make say TEXT="Good morning!"
make stream TEXT="Good morning! How are you?"   # the same, as if it were being written
make bench      # speed, silently
make dump TEXT="Hello there."   # save the speech as out/dump-0.wav
make test       # cancelling and replacing requests
```

That is English. For Japanese, add `APP=ja` to each. The two replace each other on the board, but their models stay:
they have their own flash partitions. Reading them from a microSD card is planned.

The Japanese engine also has an app of its own, for its development:

```sh
make flash APP=chibi
make test APP=chibi     # the SIMD kernels, and that the board reads like this computer
make check              # compares the engine with PyTorch and tests the scheduler, on this computer
```

`components/p4_tts` is the runtime ([p4_tts.h](components/p4_tts/include/p4_tts.h)) and `main/` its
development app, driven from the serial console. `components/chibi` is the Japanese engine
([chibi_yomi.h](components/chibi/include/chibi_yomi.h) reads, [chibi_tts.h](components/chibi/include/chibi_tts.h)
speaks) and `japanese/` its app.

## Will it fit?

| Measured in our app | English | Japanese | Both (experiment) |
|---|---:|---:|---:|
| PSRAM held / at most, of 33.2 million bytes | 10.2 / 10.5 | 16.2 / 18.3 | 25.9 / 27.6 |
| Flash for the models | 11.6 | 15.7 | 27.3 |

**With one language, probably yes.** Muse's own program takes about 3 million bytes of PSRAM, before its frame
buffers and network buffers, which are not measured yet. Its partition table fills the first 16 MB of the board's
32 MB flash, and either language fits in the rest (16.8 million). Both languages together don't, and leave Muse
little PSRAM.

**Internal RAM: probably.** English needs about 160 KB free before it starts, Japanese 64 KB. What Muse leaves free
is not measured yet.

| Data | Bytes |
|---|---:|
| Leokani 7M voice, 8-bit | 7,406,340 |
| Leokani text data | 4,158,116 |
| chibi-tts: int4 (published file) / int8 (ours) | 3,100,096 / 4,869,568 |
| chibi-yomi: int4 (published file) / int8 with the word list (ours) | 6,764,960 / 10,824,704 |
| chibi-yomi English word list, for the int4 file | 193,974 |
| **All, chibi in int4 / int8** | **21.6 / 27.3 million** |

**Speed: yes, but Japanese starts late.** Speech is made faster than it plays. The first sound comes after 0.14-0.75 s
in English and 0.9-2.4 s in Japanese:

- chibi-yomi reads a whole sentence first: about 19 ms a character, 0.57 s for 31 characters.
- chibi-tts attends over the whole utterance, so no audio comes out until its networks are done:
  0.5-0.7 s for a 1.1-1.5 s utterance, 2.2 s for 4 s, 4.7 s for 7 s. So a sentence is cut at its pauses, and
  later parts are made while the first one plays.
- With text that is being written, the wait is longer by the time the first sentence takes to write: 0.2-0.9 s at 40
  characters a second.
- A word like 「はい。」 before a long sentence without a comma still leaves 0.6-1.0 s of silence after it, although
  playback starts 1.5 s late: the long part takes more time than both.

## Roadmap

1. ~~**English on the board**~~: 1.30× real time with ESP-IDF 6.0.3, also with the SDK's cache
   setting.
2. ~~**One API**~~: `start` / `read` / `state` / `cancel`, matching the SDK's `muse_tts.h`.
3. ~~**Japanese voice**~~: chibi-tts in C, checked on the host against PyTorch, 1.51× real time.
4. ~~**Japanese text**~~: chibi-yomi in C. In int8 it reads 123 of 124 test sentences exactly as the original does.
5. ~~**One language per application**~~: engines chosen at `p4_tts_init()`, and a scheduler that avoids gaps. Both
   languages at once worked, as an experiment (commit `aa8594d`), but take too much PSRAM.
6. ~~**Streaming text**~~: `open` / `append` / `finish`, with the same speech as for the whole text.
7. **Muse.** Register the runtime as the SDK's TTS provider in place of `openai_tts`, and test it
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
