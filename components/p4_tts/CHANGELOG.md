# Changelog

## 0.2.3 (2027-01-02)

Fixes for cases that the published models and enough memory don't reach. The speech, speed, API, options, partitions and models are
those of 0.2.2.

- English: if memory ran out at one point while a word with several pronunciations was read, a variable was used that nothing had
  set. The request now fails cleanly
- Japanese: a model file whose attention heads are wider than 128 channels is refused with an error. It would have been written beyond a
  buffer. The same for vocoder sizes that don't fit. The published voices and reader have 48 and 64
- German, Spanish, French and Italian: without memory for one step, values that nothing had set were still calculated with before the
  request failed. They were never used

## 0.2.2 (2026-12-30)

- **English: writing or erasing flash while a text was spoken stopped the chip**, with `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`, which this
  manual recommends. Settings (NVS) and files do that at any time. The text data was read in place from flash, where ESP-IDF doesn't
  hold back such reads with this option. It is now copied to PSRAM like the other models. **Update if you use English**
- English takes 4.2 MB more PSRAM for it: 14.4 million bytes, 14.6 at most. With 16 MB of PSRAM about 2 MB are left for your application.
  Loading takes 1.4 s instead of 1.1. The speed is the same
- `lk_text` may lie anywhere in the flash, no longer only in the first 16 MB
- The other languages had copies already and are unchanged. The API, options, partitions and models are those of 0.2.1

## 0.2.1 (2026-12-29)

Fixes for odd texts. **Update if your texts come from outside, such as a language model's replies.**

- English: a word followed by a thousand marks or more (`a!!!!…`) could use up the memory and then read through a pointer that was
  never set. Such a text is now spoken, and running out of memory ends the request as failed. In one place it left out a sentence
  instead
- Japanese: a text or sentence of nothing but U+1680, a rare space, was read beyond its ends
- German, Spanish, French and Italian: a pointer was calculated from a failed allocation before the check. It wasn't used

## 0.2.0 (2026-12-26)

- German, Spanish, French and Italian, with four voices each: Kitten TTS 2 Pico, one language per build as before. **They speak
  phonemes, which your application has to provide** with the new `p4_tts_set_phonemizer()`: the model was trained with those of
  eSpeak NG, which is GPLv3 and not part of this component. No phonemizer has been tried together with it on a board yet
- Measured on an ESP32-P4 rev v3.2: 1.20-1.27x real time, and 0.93-0.98x with 25% of one core taken by something else, so
  beside a display or Wi-Fi long texts can have gaps. A model takes 8.9 MB of flash and 11.2 MB of PSRAM at most
- `CONFIG_P4_TTS_STACK_KB`: the stack of the synthesis task, on which the phonemizer runs. 8 for English and Japanese, as before
- English and Japanese are unchanged. To update, ask for `^0.2.0`: `^0.1.4` doesn't include it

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
