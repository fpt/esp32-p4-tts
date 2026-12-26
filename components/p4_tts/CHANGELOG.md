# Changelog

## 0.1.4 (2026-12-26)

- Japanese: fewer and shorter pauses between phrases, above all where a display or other tasks share the cores. The start is
  held back by what the coming phrases really take: the load is known from the first phrase on, and numbers and long
  sentences are no longer underestimated. Speech may start some tenths of a second later for it, within
  `CONFIG_P4_TTS_LONGEST_HOLD_MS` as before

## 0.1.3 (2026-12-25)

- The Japanese voice can be chosen in menuconfig: `yamato`, as before, or `mio`. The models on the board stay the same
- Japanese: `p4_tts_init()` asks for 2.4 MB of PSRAM beside the models instead of 2.1, enough for a long phrase in either voice

## 0.1.2 (2026-12-25)

- Japanese: `p4_tts_init()` returns `ESP_ERR_NO_MEM` where the models fit the PSRAM but speaking wouldn't, as on chips with
  16 MB. Before, it succeeded and every text failed
- README: which chips are tested and which aren't, and the settings for chips before rev v3.0

## 0.1.1 (2026-12-25)

- `p4_tts_deinit()` gives all memory back, and `p4_tts_init()` can follow. An `init` that fails leaves nothing behind either

## 0.1.0 (2026-12-25)

- English (Leokani) and Japanese (chibi-yomi and chibi-tts), one per build, chosen in menuconfig
- Whole texts, or texts that are still being written
- A scheduler that delays playback just long enough to avoid gaps between sentences
- `tools/models.py` downloads the models and writes them to the board
- Example `hello_tts` for the Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3
