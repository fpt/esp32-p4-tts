# esp32-p4-tts — Claude context

The ESP-IDF component `p4_tts` (`components/p4_tts`, `fpt/p4_tts` on the ESP Component Registry): offline
English or Japanese TTS for the ESP32-P4, and German, Spanish, French or Italian from phonemes. README.md introduces it, the component's
README.md is its manual.

**Status (2027-01-02): English and Japanese work from whole texts or fragments, German, Spanish, French and Italian from
phonemes, one language per build; 0.2.2 published, 0.2.3 tested and ready.** A published version can't be changed: fixes need a new one.
`docs/CONCEPT.md` is the user's design: follow it. Update this line and the Measurements table as steps land.

## Decisions

- **The component stands alone.** Nothing in this repository may depend on a product or project that uses it, or mention
  one, except to credit code. It knows no codec, display, network or application.
- **One package.** The Registry takes no Git or local dependencies, so Leokani 1.1.1 is included in
  `third_party/leokani`, with memory fixes (`UPSTREAM.md` there: revision, changes, how to update). No models in the package.
- **Language:** the Kconfig choice `P4_TTS_LANGUAGE` is the only place it is set. `CMakeLists.txt` builds that engine,
  `P4_TTS_ENGINE` names it, and `tools/models.py` reads it (and the partition table) from the build directory.
- The component sets its own `-O2`/`-O3`, so that a debug build of an application still speaks in time.
- Apache-2.0 (the user's decision), `LICENSE` here and in the component. `NOTICE.md` lists where code came from: keep it
  true. Leokani stays MIT, the models have their own terms.
- **Two engines, one API.** Leokani is English only and chibi is Japanese only. (`leokani-g2p` is
  just the English text front end; the voice is `leokani-tts`.)
- **English: use `Milliwatt-Labs/leokani-esp-idf` as it is.** Don't rewrite it, only fix bugs that texts can trigger. The 7M 8-bit voice: no public
  engine loads the 4.5M one (`missing tensor: a.dec0.fcg.w`).
- **Models live in flash partitions for now**, written over USB serial. The user will add microSD:
  only `model_store.c` should have to change.
- **Japanese: `chibi-runtime`'s `crates/{core,tts,yomi}` ported to C** in `chibi/`. Its SIMD is
  wasm-only, so on RISC-V it would run scalar code. Our own file format (`tools/chibi_file.py`): int8 with a
  scale a row, made from the published float checkpoints by `tools/convert_chibi_{tts,yomi}.py`.
- **One language per build** (the user's decision). An engine is a `struct p4_tts_engine` (`engine.h`); a new language must
  not need changes in `p4_tts.c` or `schedule.c`. No language detection; both at once is in commit `aa8594d`.
- **Kitten TTS 2 Pico, from phonemes** (`kitten/`, `src/kitten_engine.c`): it was trained on eSpeak NG's phonemes, and eSpeak is GPLv3. The user
  decided on 2026-12-26 that it stays optional: **no eSpeak code or data here**, the application gives a function
  (`p4_tts_set_phonemizer()`). The development app and the example take phonemes as their text.
- **Kitten in integers:** int16 signals and int8 weights with a scale a row; int8 signals are audibly worse (the user listened). The
  vocoder's instance norms use fixed statistics by voice and length, which the converter measures: only so can it stream.
- `main/` is the development app for all languages, `tests/chibi_app/` the Japanese engine alone, `examples/hello_tts` in
  the component the example users get. They share its `components/speaker` and its partition table. Host tests: `tests/`.
- **Japanese voice:** `P4_TTS_JAPANESE_VOICE`, both in one model file and equally loud. mio speaks 15% more slowly, so it has its own
  `SYMBOL_US`: with yamato's, the scheduler left gaps.
- **Levels:** chibi is 9 dB louder than Leokani; `CONFIG_P4_TTS_JAPANESE_GAIN` 35% makes them equal (-23.5 dBFS).
- **Gaps:** `schedule.c` holds the first audio back until the rest will be in time, by what the engine expects to make
  (`chibi_yomi_ahead()` and the cost model in `chibi_engine.c`, which adapts to the load: all the way with the first
  phrase, then 30% a phrase; reading apart from the voice, since other tasks slow it more). At most 1.5 s (`CONFIG_P4_TTS_LONGEST_HOLD_MS`): a longer wait seemed worse than a gap
  between sentences.
- **Streaming text:** `complete()` of an engine gives the first piece that can be spoken; `p4_tts.c` hands pieces to
  `speak()` one at a time, also for whole texts. `english_text.c` copies the rule of `chunks()` in Leokani's `lk_text.c`:
  compare them after updating Leokani. `check_streaming.py` proves that fragments give the same phonemes as the whole.
- **Unloading:** `p4_tts_deinit()`, also used after a failed `init`; `make test` compares the free bytes of seven rounds.
  Leokani can't release its internal RAM and worker, so `leokani_release.c` includes its `lk_eng_p4_linear.c` and does it.
  A worker is deleted only once it waits again.
- The ring is Leokani's `lk_stream`, for Japanese too: only that file of Leokani is built then.
- **ESP-IDF v6.0.3** only (the user's decision): the manifests say `~6.0.3`. Widen it only after testing.

## Rules

- **Measure on the board before claiming speed.** Label published and estimated figures as such.
- **Port against a reference.** `chibi-runtime/reference/<model>/dump.py` writes every stage's
  tensors. The C port must build on the host and match those dumps before it goes on the P4. An
  optimised kernel must match the plain C one.
- **Never commit model files** (`*.bin`, `*.gguf`, `*.safetensors`) or generated audio. Fetch them
  by pinned revision and check their SHA-256.
- Keep Leokani's watermark and its attribution (licence terms).

## Board

Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3, always connected; flashing it needs no permission.

- Port `/dev/cu.wchusbserial*` (now `/dev/cu.wchusbserial5CF71536741`), console on UART0 at 115200.
  Auto-reset works with WCH's driver, not with Apple's `cu.usbmodem*`.
- Read with esptool on 2026-12-25: rev **v3.2**, 400 MHz, 32 MB flash (GigaDevice). PSRAM is 32 MB
  and runs at 250 MHz.
- Needs `CONFIG_ESP32P4_REV_MIN_300=y`; a rev v1 image doesn't boot.
- Other P4s: before rev v3.0 a separate build, 360 MHz and PSRAM at 200 MHz at most; 16 MB of PSRAM. What is tested and what
  isn't is in the component's README, *Tested hardware*: keep it true, and label estimates.
- ES8311 plays, ES7210 records. Pins and codec setup: `examples/hello_tts/components/speaker/speaker.c`.

## Commands

`make help` lists them. `make build|flash|models|bench|say|stream|dump|test|check|pack`; `APP=ja` for Japanese, `APP=de|es|fr|it`, `APP=chibi` for
chibi's own app, `L2=256` for the other cache variant. Each has its own build directory. ESP-IDF is in `~/esp/esp-idf-v6`; host tools run through `uv run`.

- `make check` compares `chibi/` with PyTorch's stages on the host (`tools/chibi_reference.py`
  makes them), feeds the reader odd texts and plays the scheduler with a fake clock, all at once. Run it after every change to them,
  and `make test APP=chibi` on the board after one to a kernel.
- `make check-memory` (part of `check`) runs odd texts through all engines with the address sanitizer, and lets each allocation fail in turn.
  Texts come from outside: nothing in one may lead out of a buffer. It also changes the numbers in the head of the Japanese model files, and
  has a table of what their checks must take and refuse.
- **`SANITIZER=memory`** (`check-memory`, `fuzz`; on Linux only, CI runs both) finds what is read before anything has set it, which the address
  sanitizer doesn't. With the latter `us_cat()` reports such strings (`sanitized.py`). 0.2.2 read one in `piece()` when the second look-up of a
  word's alternates had no memory: missed because no test text used a later alternate. "to abs or not" and "a am man" do.
- `make fuzz` (`tests/fuzz.py`, `fuzz.c`) searches for such texts with libFuzzer; `.github/workflows/fuzz.yml` does so for 2 minutes a change
  and an hour a night. Put an input that failed into `tests/fuzz_inputs/<target>/` with its fix. After changing `fuzz.c`, see that it still
  finds the bugs of 0.2.0 (put its `lk_text.c` and `chibi_text.c` back, and take U+1680 and the many marks out of `SEEDS` and `PIECES`): at
  first it was green and found neither. `lk_text.c` is compiled with an allocation each instead of its arena (`sanitized.py`), else the sanitizer sees little.
- `make check-kitten` (part of `check`) compares `kitten/` with `kitten_float.py` on 15 sentences a language that the converter hasn't seen,
  and the text part with eSpeak's and the published code's results in `tests/kitten_text.json`. The converter runs again when its files change.
- `de`, `es`, `fr` and `it` have another partition table than `en` and `ja`: changing between the two groups needs `make flash models`.
- After changing `partitions.csv` or adding files that CMake looked for, delete the build directory.
- `uv run tools/board.py <port> "<command>" ...` resets the board, runs console commands of
  `main/main.c` and exits 1 on failure. `leave <KB> [<MB>]` restarts with only that much internal RAM free,
  as in a larger application, and as if the chip had only so many MB of PSRAM. `load <percent>` takes that much of core 1,
  as a display would, and `time <text>` measures a text silently. `erase` (part of `test`) speaks while flash is written.
- One program at a time can use the port. The console runs at 921600 baud.
- Don't change a pyserial port's timeout while data arrives: the CH34x driver drops bytes.
- Models: `components/p4_tts/tools/models.py` pins revision and SHA-256, and must run from the package alone (`uv run`).
  Partitions that already match are skipped.
- **CI** (`.github/workflows/ci.yml`, every push and pull request): the package, the example built from it in English, Japanese and German for
  chips from v3.0 on and before, the development apps, `make check` and the memory sanitizer on Linux. No board: speed and audio are tested here.
- **Releases:** the skill `.claude/skills/release`. A pushed tag `v<version>` publishes (`release.yml`), without a token: the
  Registry trusts the GitHub environment `registry`. The version stands in several files: `tools/check_version.py`.
- `sdkconfig.defaults` here and in `hello_tts` should agree, but for the console.
- After adding a component dependency, run the first build alone: two at once clash fetching it.

## Engine facts that shape the design

**Leokani** (`src/engine/lk_q8.h`, `src/text/lk_text.h`, `src/audio/lk_stream.h`)
- Flow: `lk_text_run()` → callback per chunk with phoneme ids → `lk_synth_begin()` → repeated
  `lk_synth_step()` → PCM. Its ring holds a sentence back just long enough to avoid gaps when
  synthesis is slower than real time. `examples/speak/main/main.c` shows all of it.
- Uses both cores, and allocates working buffers in internal RAM (up to 128 KB for one, sized to
  the largest free block).
- The voice and the text data are copied to PSRAM. **Never map flash to read it in place** (`model_store.h`): with XIP from PSRAM ESP-IDF
  leaves the cache on while it erases, and a mapped read then stops the chip by watchdog (0.2.1, 3 of 3 runs of `erase`).
- The 8-bit voice is faster than the 4-bit one on the P4.

**Our chibi port** (`chibi/src`)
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

**Kitten** (`kitten/src`)
- Phonemes → BERT (12 passes of one 384-wide layer), text encoder → durations at 40/s, F0 and energy at 80/s → decoder → vocoder at 800 and 4800
  steps/s → inverse transform (n_fft 20, hop 5). `kitten_tts_begin()` runs all up to the decoder, `kitten_tts_step()` makes 40 ms.
- `make say APP=de` and so on want phonemes; the log at debug level has the time of each network.
- What made the vocoder faster: scratch buffers shared by the blocks of a core (they stay in the L1 cache), an even split between the
  cores, `ups.0` by phase, half-length transforms. Tiling the convolutions for the L1 cache did nothing. Weights copied to
  internal RAM gave 2% for 142 KB: not worth it.
- eSpeak joins two-letter sounds only if the tie character is in the mode's bits 8 and up: `espeakPHONEMES_TIE` alone writes none.
- The Nyquist band's imaginary part must be exactly 0, else its phase flips between -π and π.
- Its text is cut at 197 symbols, at a comma if there is one: a sentence is made at once, so its length decides the time to first audio.

**chibi**
- chibi-tts: 192 channels; 4 encoder + 2 prosody + 5 acoustic Transformer blocks; 93.75 frames/s;
  source-filter vocoder (FFT 512 and 256), no neural vocoder.
- Its attention is global over the utterance and float32, and grows with the square of the length
  (score matrix: 0.9 MB at 5 s). Split at punctuation to bound both latency and memory.
- chibi-yomi: 6 encoder layers per character, then **2 layers at 6 slots per character**, then a
  2-layer accent decoder per mora. The slot layers are the first thing to optimise.
- Weights are GGUF, Q8_0 or Q4_1. Leokani's P4 kernels are int16 × int8, so int8 weights are the
  natural fit for reusing them; int4 files are the ones that help with flash.

## Limits

- **Internal RAM.** Leokani needs about 160 KB free at startup to stay faster than real time. At 96 KB it runs, but
  slower than real time (Measurements); at 80 KB it fails cleanly with `ESP_ERR_NO_MEM`. `CONFIG_P4_TTS_SRAM_KB` caps the
  largest buffer.
- **Flash.** An erase takes 34 ms a sector, in which ESP-IDF keeps its core busy. With one every 100 ms on core 0 English runs at 0.82×,
  with gaps of 1.0-1.4 s; without any pause between them at about 0.05×.
- **CPU.** Display, wake word or Wi-Fi share the two cores with synthesis: a standalone benchmark is a best case.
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

Japanese: chibi-tts int8 (`tests/chibi_app/`), same settings, 7 utterances of 1.1-7 s:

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

PSRAM: about 10.4 MB, including the 7.4 MB voice and a 10 s ring; since 0.2.2 also the 4.2 MB of text data.

**The runtime with one language** (`make bench`, L2 128 KB, text step included, chibi keeping 64 KB free):

| | × real time | First audio | Internal RAM free before / after init / least | PSRAM held / at most |
|---|---:|---:|---|---|
| English | 1.27 | 0.14-0.75 s | 551 / 235 / 176 KB | 14.4 / 14.6 MB (0.2.2) |
| Japanese | 1.41 | 0.9-2.4 s | 573 / 493 / 340 KB | 16.2 / 18.3 MB |
| English, little RAM | 1.25 | 0.14-0.71 s | 162 / 68 / 11 KB | |
| Japanese, little RAM | 1.33 | 1.1-2.5 s | 64 / 44 / 27 KB | |

The same after packaging as one component. All of these include the text; the voices alone: 1.30 and 1.71 (cut at pauses).

「こんばんは。今日はどんな一日でしたか？」: held 0.31 s, starts at 0.94 s, no gap (before: 0.62 s and a gap of 0.29 s).
「はい。」 or 「そうですね。」 before a long sentence with no comma: held 1.5 s, and still a gap of 0.6-0.7 s.

Written at 40 characters a second (`bench stream`; Japanese, English 160 a second): the first sentence is complete after
0.04-0.88 s and 0.09-0.50 s, first audio after 1.1-3.3 s and 0.5-1.2 s. Gaps as with whole texts, but 1.0 s for 「はい。」.

**mio** (`make bench`, 2026-12-25): 1.44× (yamato 1.41×), 51.9 s of speech for the same texts (46.8 s), 2.28 MB of PSRAM while speaking
(2.06), first audio mostly 0-0.4 s later, and gaps of 1.0-1.1 s instead of 0.6-0.7 s in the last two texts.

**On a busy board** (Japanese, yamato, `load 25`, holds of up to 3 s, 2026-12-26), three texts of 7, 9 and 18 s that aren't in
`bench`: 1.14, 1.13 and 1.05×; gaps 0, 0 and 0.05 s, held 0.75, 0.78 and 3.0 s. Before the costs were measured again: gaps
0.09, 0.15 and 0.52 s, and up to 0.37 s without load. Under this load reading takes 1.35× as long and the voice 1.26×.

**As on other chips** (`make bench`, same board, 2026-12-25):

| | English | Japanese |
|---|---|---|
| PSRAM at 200 MHz | 1.255× (250 MHz: 1.268×) | 1.382× (1.411×) |
| 16 MB of PSRAM (`leave 1000 16`) | 1.271×, `test` passes, 1.9 MB still free (0.2.2) | too little: the models leave 0.28 MB, a phrase takes 2.06. `init` checks it |
| Before rev v3.0 (360 MHz, 200 MHz) | compiles; estimate 1.13× | compiles; estimate 1.24× |

**Kitten TTS 2 Pico** (`make bench APP=de` and so on, 7 texts given as phonemes, L2 128 KB, 2026-12-26), idle and with `load 25`:

| | × real time | First audio | Gaps | × with `load 25` | First audio | Gaps |
|---|---:|---:|---:|---:|---:|---:|
| German | 1.26 | 0.4-1.5 s | 0 | 0.98 | 0.7-2.1 s | 0.08 s |
| Spanish | 1.20 | 0.6-1.7 s | 0 | 0.93 | 0.9-2.6 s | 0 |
| French | 1.27 | 0.5-1.6 s | 0 | 0.98 | 0.7-2.0 s | 0.05 s |
| Italian | 1.22 | 0.7-1.5 s | 0 | 0.94 | 0.9-2.4 s | 0.05 s |

A German sentence of 67 symbols, 4.0 s: BERT 0.63 s, prosody 0.40, text encoder 0.05, decoder 0.18, vocoder 2.11. PSRAM: 9.4 MB held, 11.2 at
most; internal RAM 570 / 541 / 254 KB before / after init / least. 16 MB are enough: tested with the other 16 MB blocked, at the same speed; not tried on such a chip.
Loading takes 1.3 s. Cancelling: 0.05 s at most. The board's
audio is 0.03 dB from the host's by spectrum (another noise seed: 0.10); by SNR 33-37 dB, as float rounding alone moves it to 41. With load it is
a little slower than real time, and another German run had gaps of 0.19 s: a display beside it will cause some in long texts.
The user listened to German: smooth. Not yet done: listening to the others, a phonemizer together with it on the board, little internal RAM.

**Both in one app** (commit `aa8594d`):

| L2 | Internal RAM free before / after init / least | English | Japanese | Mixed |
|---|---|---:|---:|---:|
| 256 KB | 420 / 97 / 40 KB | 1.27 | 1.48 | 1.40 |
| 128 KB | 551 / 171 / 74 KB | 1.27 | 1.42 | 1.36 |
| 128 KB | 256 / 62 / 13 KB | | | 1.32 |
| 128 KB | 160 / 64 / 15 KB | | | 1.32 |
| 128 KB | 128 / 58 / 9 KB | | | 1.28 |

These counts include 31 KB of LP RAM. Loading takes 3.1 s. PSRAM: 25.9 MB (million bytes) idle and 27.6 at most, of 33.2 free
before. First audio: English 0.14-0.75 s, Japanese
1.0-2.4 s, as apart.
