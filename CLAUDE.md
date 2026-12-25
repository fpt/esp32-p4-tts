# p4-tts-runtime — Claude context

On-device English + Japanese TTS for the ESP32-P4, to be plugged into `../muse-gadget-sdk` as a
`muse_tts.h` provider. README.md has the approach, model sizes, roadmap and licences.

**Status (2026-12-25): English works (roadmap steps 1 and 2).** Next is step 3, the Japanese voice. Update this line and the
Measurements table as steps land.

## Decisions

- **Two engines, one API.** Leokani is English only and chibi is Japanese only. (`leokani-g2p` is
  just the English text front end; the voice is `leokani-tts`.)
- **English: use `Milliwatt-Labs/leokani-esp-idf` as it is** (`components/leokani`, v1.1.1, pinned by
  commit in `components/p4_tts/idf_component.yml`). Don't rewrite it. The 7M 8-bit voice: no public
  engine loads the 4.5M one (`missing tensor: a.dec0.fcg.w`).
- **Models live in flash partitions for now**, written over USB serial. The user will add microSD:
  only `model_store.c` should have to change.
- **Japanese: port `chibi-runtime`'s `crates/{core,tts,yomi}` to C** (about 4,200 lines of Rust with
  tests and wasm glue). Its SIMD is wasm-only, so on RISC-V it would run scalar code.
- **ESP-IDF v6.0.3**, because the SDK supports nothing else. Don't build against 5.5.

## Rules

- **Measure on the board before claiming speed.** Label published and estimated figures as such.
- **Port against a reference.** `chibi-runtime/reference/<model>/dump.py` writes every stage's
  tensors. The C port must build on the host and match those dumps before it goes on the P4. An
  optimised kernel must match the plain C one.
- **Never commit model files** (`*.bin`, `*.gguf`, `*.safetensors`) or generated audio. Fetch them
  by pinned revision and check their SHA-256.
- Don't edit `../esp-voice-agent`. Edit `../muse-gadget-sdk` only for roadmap step 6, and read its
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

`make help` lists them. `make build|flash|models|bench|say|dump|test`; `L2=256` for the other cache
variant (own build directory). ESP-IDF is in `~/esp/esp-idf-v6`; host tools run through `uv run`.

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
  and online is unmeasured: check it first in step 6. `CONFIG_P4_TTS_SRAM_KB` caps the largest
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

All: Leokani 7M 8-bit, IDF 6.0.3, 400 MHz, PSRAM 250 MHz, XIP from PSRAM, 128 B cache lines,
2026-12-25. First audio is the time to the first samples; long sentences are held 150-300 ms more.

| L2 | Internal RAM free before / after init | × real time | First audio |
|---|---|---:|---:|
| 256 KB | 420 / 83 KB | 1.30 | 130-440 ms |
| 128 KB | 551 / 235 KB | 1.30 | 140-450 ms |
| 128 KB | 162 / 69 KB | 1.28 | 142 ms (short sentence) |
| 128 KB | 96 / 45 KB | 1.20, **0.91 with the text step** | 0.4-1.8 s |

"× real time" is the voice model alone. The text step normally adds 25-190 ms a sentence, but at
96 KB it takes 0.3-1.9 s, probably because its buffers land in PSRAM.

PSRAM: about 10.4 MB, including the 7.4 MB voice and a 10 s ring.
