# p4-tts-runtime — Claude context

On-device English + Japanese TTS for the ESP32-P4, to be plugged into `../muse-gadget-sdk` as a
`muse_tts.h` provider. README.md has the approach, model sizes, roadmap and licences.

**Status (2026-12-25): English and Japanese work, one per application, with a scheduler that avoids gaps, from
whole texts or fragments (steps 1 to 6).** `docs/CONCEPT.md` is the user's design: follow it. Next is Muse (step 7).
Update this line and the Measurements table as steps land.

## Decisions

- **Two engines, one API.** Leokani is English only and chibi is Japanese only. (`leokani-g2p` is
  just the English text front end; the voice is `leokani-tts`.)
- **English: use `Milliwatt-Labs/leokani-esp-idf` as it is** (`components/leokani`, v1.1.1, pinned by
  commit in `components/p4_tts/idf_component.yml`). Don't rewrite it. The 7M 8-bit voice: no public
  engine loads the 4.5M one (`missing tensor: a.dec0.fcg.w`).
- **Models live in flash partitions for now**, written over USB serial. The user will add microSD:
  only `model_store.c` should have to change.
- **Japanese: `chibi-runtime`'s `crates/{core,tts,yomi}` ported to C** in `components/chibi`. Its SIMD is
  wasm-only, so on RISC-V it would run scalar code. Our own file format (`tools/chibi_file.py`): int8 with a
  scale a row, made from the published float checkpoints by `tools/convert_chibi_{tts,yomi}.py`.
- **One language per application** (the user's decision): `p4_tts_init(&p4_tts_japanese)`. The linker leaves the other
  engine out, so there is no Kconfig switch. An engine is a `struct p4_tts_engine` (`engine.h`); a new language must not
  need changes in `p4_tts.c` or `schedule.c`. No language detection; both at once is in commit `aa8594d`.
- `main/` is the runtime's app for both languages; `japanese/` is chibi alone, for its development. They share
  `components/{console,speaker,model_store}`.
- **Levels:** chibi is 9 dB louder than Leokani; `CONFIG_P4_TTS_JAPANESE_GAIN` 35% makes them equal (-23.5 dBFS).
- **Gaps:** `schedule.c` holds the first audio back until the rest will be in time, by what the engine expects to make
  (`chibi_yomi_ahead()` and the cost model in `chibi_engine.c`, which adapts to the load). At most 1.5 s
  (`CONFIG_P4_TTS_LONGEST_HOLD_MS`): a longer wait seemed worse than a gap between sentences.
- **Streaming text:** `complete()` of an engine gives the first piece that can be spoken; `p4_tts.c` hands pieces to
  `speak()` one at a time, also for whole texts. `english_text.c` copies the rule of `chunks()` in Leokani's `lk_text.c`:
  compare them after updating Leokani. `check_streaming.py` proves that fragments give the same phonemes as the whole.
- The ring is Leokani's `lk_stream`, for Japanese too: only that file of Leokani is linked then.
- **ESP-IDF v6.0.3**, because the SDK supports nothing else. Don't build against 5.5.

## Rules

- **Measure on the board before claiming speed.** Label published and estimated figures as such.
- **Port against a reference.** `chibi-runtime/reference/<model>/dump.py` writes every stage's
  tensors. The C port must build on the host and match those dumps before it goes on the P4. An
  optimised kernel must match the plain C one.
- **Never commit model files** (`*.bin`, `*.gguf`, `*.safetensors`) or generated audio. Fetch them
  by pinned revision and check their SHA-256.
- Don't edit `../esp-voice-agent`. Edit `../muse-gadget-sdk` only for roadmap step 7, and read its
  `esp32/AGENTS.md` first. It holds the SDK token and OpenAI key in its build directories: never
  print or copy those.
- Keep Leokani's watermark and its attribution (licence terms).

## Board

Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3, always connected; flashing it needs no permission.

- Port `/dev/cu.wchusbserial*` (now `/dev/cu.wchusbserial5CF71536741`), console on UART0 at 115200.
  Auto-reset works with WCH's driver, not with Apple's `cu.usbmodem*`.
- Read with esptool on 2026-12-25: rev **v3.2**, 400 MHz, 32 MB flash (GigaDevice). PSRAM is 32 MB
  and runs at 250 MHz in both sibling projects.
- Needs `CONFIG_ESP32P4_REV_MIN_300=y`; a rev v1 image doesn't boot.
- ES8311 plays, ES7210 records. For pins and codec setup, see
  `../muse-gadget-sdk/esp32/components/muse/boards/board_waveshare_p4_lcd43.c`.
- **Flashing an app at 0x10000 (Leokani's example does) wipes Muse's pairing and Wi-Fi settings**,
  which the SDK keeps in NVS at 0x11000. To keep them, first run
  `esptool read-flash 0x11000 0xC000 <file>`, with the file outside the repo (it holds
  credentials). To go back: `make flash` in `../muse-gadget-sdk`, then `esptool write-flash 0x11000
  <file>`.

## Commands

`make help` lists them. `make build|flash|models|bench|say|stream|dump|test`; `APP=ja` for Japanese, `APP=chibi` for
chibi's own app, `L2=256` for the other cache variant. Each has its own build directory. ESP-IDF is in `~/esp/esp-idf-v6`; host tools run through `uv run`.

- `make check` compares `components/chibi` with PyTorch's stages on the host (`tools/chibi_reference.py`
  makes them), feeds the reader odd texts and plays the scheduler with a fake clock, all at once. Run it after every change to them,
  and `make test APP=chibi` on the board after one to a kernel.
- After changing `partitions.csv` or adding files that CMake looked for, delete the build directory.
- `uv run tools/board.py <port> "<command>" ...` resets the board, runs console commands of
  `main/main.c` and exits 1 on failure. `leave <KB>` restarts with only that much internal RAM free,
  to imitate the SDK.
- One program at a time can use the port. The console runs at 921600 baud.
- Don't change a pyserial port's timeout while data arrives: the CH34x driver drops bytes.
- Models: `tools/models.py` pins revision and SHA-256. Writing all takes about 3 minutes; partitions
  that already match are skipped.
- After adding a component dependency, run the first build alone: two at once clash fetching it.

## Integration target: `muse_tts.h`

`../muse-gadget-sdk/esp32/components/muse/muse_tts.h` on branch `esp32-p4lcd43-ja-tts`, which is
the user's fork. `components/openai_tts` is the working example to copy: Kconfig switch,
`openai_tts_register()` called from `main/muse_glue.c`, PSRAM ring.

- `start(text)`, `read(buf, len)`, `state()` and `cancel()` run on the session's task and **must not
  block**, so synthesis needs its own task and a ring buffer.
- One request at a time. After `start()` or `cancel()`, `read()` must never return bytes of the
  previous request.
- `pcm_rate = 24000` means `read()` returns s16le mono. `pcm_rate` was added on this branch
  and isn't in upstream `main` (checked against the local fetch, 2026-12-25). The session resamples to 16 kHz for the speaker.
- `state()` is read before draining: once it says DONE, a `read()` of 0 is the end.
- `start()` may be called with just the rest of a message, or with a short status line.

## Engine facts that shape the design

**Leokani** (`src/engine/lk_q8.h`, `src/text/lk_text.h`, `src/audio/lk_stream.h`)
- Flow: `lk_text_run()` → callback per chunk with phoneme ids → `lk_synth_begin()` → repeated
  `lk_synth_step()` → PCM. Its ring holds a sentence back just long enough to avoid gaps when
  synthesis is slower than real time. `examples/speak/main/main.c` shows all of it.
- Uses both cores, and allocates working buffers in internal RAM (up to 128 KB for one, sized to
  the largest free block).
- The voice is copied to PSRAM. The text data is read in place from flash.
- The 8-bit voice is faster than the 4-bit one on the P4.

**Our chibi port** (`components/chibi/src`)
- `chibi_port_t.cancelled` is asked before each layer: a dropped request delays the next by 0.1 s at most.
- `CONFIG_P4_TTS_KEEP_INTERNAL_KB` (64) limits how much internal RAM it takes; without it, 11 KB were left.
- `chibi_nn` is shared by the voice and the reader. Scratch memory is in internal RAM only while a network runs.
- `chibi_yomi_next()` reads a sentence (at most 96 characters at once, else cut at a comma), then gives it out in
  pieces cut at pauses, of at least 16 symbols. The pieces decide the time to first audio.
- Different from the reference on purpose: a ー with no vowel before it is no error, ヵ and ヶ are read, and words
  with user-given accents aren't supported (the published dictionary has none). Korean letters aren't composed.
- `chibi_yomi` in int8 differs from float in 1 of 124 test sentences, a 512-character one: `--allow 1`.
- `chibi_tts_begin()` runs all the networks; `chibi_tts_step()` makes audio, 0.38 s of work for 4 s.
- Rows go through a layer 8 at a time (`CHUNK`), on both cores. 16 is 6% faster but takes 74 KB more internal RAM.
- Keys and values are in PSRAM, so attention goes over them in tiles shared by a chunk of queries.
- Costly on the P4: 64-bit integer to float (software, 600 cycles), `double`, float division, `exp`. The softmax and
  GELU use tables. SIMD loads and multiplies take about 1 cycle each; waiting for PSRAM dominates.
- `MALLOC_CAP_INTERNAL | MALLOC_CAP_SIMD` never gives LP RAM: use it for SIMD buffers.
- Compare audio by spectra: SNR falls to 30 dB from a rounding difference in the pitch.
- `4-kyou` is a monotone test (`pitch_range` 0) and sounds flat on purpose. `6-long` has the same sentence with intonation.

**chibi**
- chibi-tts: 192 channels; 4 encoder + 2 prosody + 5 acoustic Transformer blocks; 93.75 frames/s;
  source-filter vocoder (FFT 512 and 256), no neural vocoder.
- Its attention is global over the utterance and float32, and grows with the square of the length
  (score matrix: 0.9 MB at 5 s). Split at punctuation to bound both latency and memory.
- chibi-yomi: 6 encoder layers per character, then **2 layers at 6 slots per character**, then a
  2-layer accent decoder per mora. The slot layers are the first thing to optimise.
- Weights are GGUF, Q8_0 or Q4_1. Leokani's P4 kernels are int16 × int8, so int8 weights are the
  natural fit for reusing them; int4 files are the ones that help with flash.

## Known conflicts with the SDK

- **Internal RAM.** Leokani needs about 160 KB free at startup to stay faster than real time. At
  96 KB it runs, but slower than real time (Measurements); at 80 KB it fails cleanly with
  `ESP_ERR_NO_MEM`. How much the SDK has left once paired
  and online is unmeasured: check it first in step 7. `CONFIG_P4_TTS_SRAM_KB` caps the largest
  buffer.
- **Flash.** The SDK is configured for 16 MB. On the 32 MB board, reads above 16 MB work, but
  `esp_partition_mmap` there needs an experimental option (`BOOTLOADER_CACHE_32BIT_ADDR_QUAD_FLASH`,
  untried), and Leokani's text data is read through mmap.
- **CPU.** The display, wake word and Wi-Fi share the two cores with synthesis. Benchmarks from a
  standalone app are a best case.
- **LP RAM.** When the main internal RAM runs out, `MALLOC_CAP_INTERNAL` returns LP RAM
  (0x50108000), where the P4's SIMD loads fault. `leokani_engine_init()` holds it while the engine
  allocates. Do the same for our own SIMD buffers.

## Measurements

Our board only. Record the model, IDF version, CPU clock, L2 size and line, speed (× real time),
time to first audio, and free internal RAM / PSRAM.

English: Leokani 7M 8-bit, IDF 6.0.3, 400 MHz, PSRAM 250 MHz, XIP from PSRAM, 128 B cache lines,
2026-12-25. First audio is the time to the first samples; long sentences are held 150-300 ms more.

| L2 | Internal RAM free before / after init | × real time | First audio |
|---|---|---:|---:|
| 256 KB | 420 / 83 KB | 1.30 | 130-440 ms |
| 128 KB | 551 / 235 KB | 1.30 | 140-450 ms |
| 128 KB | 162 / 69 KB | 1.28 | 142 ms (short sentence) |
| 128 KB | 96 / 45 KB | 1.20, **0.91 with the text step** | 0.4-1.8 s |

Japanese: chibi-tts int8 (`japanese/`), same settings, 7 utterances of 1.1-7 s:

| L2 | Internal RAM free before / after init | × real time, all | 1.1 s / 4 s / 7 s utterance | First audio, same |
|---|---|---:|---|---|
| 256 KB | 440 / 298 KB | 1.59 | 1.97 / 1.62 / 1.35 | 0.48 / 2.1 / 4.5 s |
| 128 KB | 571 / 429 KB | 1.51 | 1.82 / 1.55 / 1.31 | 0.52 / 2.2 / 4.7 s |
| 128 KB | 62 / 40 KB | | - / 1.45 / - | - / 2.4 / - s |

It uses up to 240 KB of internal RAM if there is any and falls back to PSRAM. PSRAM: 4.9 MB for the voice and up to
2.9 MB while speaking 7 s. Plain C instead of SIMD, before the last optimisations: 0.21-0.26×.

Japanese from text: chibi-yomi and chibi-tts int8, same settings, the 6 texts of `bench` (10-54 characters, 30 s of
speech). × real time includes reading. No gaps between the parts in `bench`, but
「こんばんは。今日はどんな一日でしたか？」 starts after 0.6 s and then has a gap of 285 ms: the first part is too short to
cover making the second.

| L2 | Internal RAM free before / after init | × real time | Reading | First audio |
|---|---|---:|---:|---:|
| 256 KB | 439 / 360 KB | 1.55 | 18 ms a character | 0.9-2.2 s |
| 128 KB | 570 / 490 KB | 1.44 | 19 ms a character | 1.0-2.4 s |
| 128 KB | 62 / 36 KB | 1.45 (one text) | 20 ms a character | 1.3 s |

The slots take 58% of the reading. PSRAM: 16.3 MB idle (both models and a 12 s ring), 17.9 MB at most in `bench`.

English: "× real time" is the voice model alone. The text step normally adds 25-190 ms a sentence, but at
96 KB it takes 0.3-1.9 s, probably because its buffers land in PSRAM.

PSRAM: about 10.4 MB, including the 7.4 MB voice and a 10 s ring.

**The runtime with one language** (`make bench`, L2 128 KB, text step included, chibi keeping 64 KB free):

| | × real time | First audio | Internal RAM free before / after init / least | PSRAM held / at most |
|---|---:|---:|---|---|
| English | 1.27 | 0.14-0.75 s | 551 / 235 / 176 KB | 10.2 / 10.5 MB |
| Japanese | 1.41 | 0.9-2.4 s | 573 / 493 / 340 KB | 16.2 / 18.3 MB |
| Japanese, little RAM | 1.26-1.40 | | 64 / 44 / 27 KB | |

「こんばんは。今日はどんな一日でしたか？」: held 0.31 s, starts at 0.94 s, no gap (before: 0.62 s and a gap of 0.29 s).
「はい。」 or 「そうですね。」 before a long sentence with no comma: held 1.5 s, and still a gap of 0.6-0.7 s.

Written at 40 characters a second (`bench stream`; Japanese, English 160 a second): the first sentence is complete after
0.04-0.88 s and 0.09-0.50 s, first audio after 1.1-3.3 s and 0.5-1.2 s. Gaps as with whole texts, but 1.0 s for 「はい。」.

**Both in one app** (commit `aa8594d`):

| L2 | Internal RAM free before / after init / least | English | Japanese | Mixed |
|---|---|---:|---:|---:|
| 256 KB | 420 / 97 / 40 KB | 1.27 | 1.48 | 1.40 |
| 128 KB | 551 / 171 / 74 KB | 1.27 | 1.42 | 1.36 |
| 128 KB | 256 / 62 / 13 KB | | | 1.32 |
| 128 KB | 160 / 64 / 15 KB | | | 1.32 |
| 128 KB | 128 / 58 / 9 KB | | | 1.28 |

These counts include 31 KB of LP RAM. Loading takes 3.1 s. PSRAM: 25.9 MB (million bytes) idle and 27.6 at most, of 33.2 free
before. Muse's app image on this board is 3.1 MB and also runs from PSRAM. First audio: English 0.14-0.75 s, Japanese
1.0-2.4 s, as apart.
