# p4_tts

Offline text to speech for the ESP32-P4, in English ([Leokani](https://github.com/Milliwatt-Labs/leokani-esp-idf)) or
Japanese ([chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) and
[chibi-tts](https://github.com/simulacra-inc/chibi-tts)). UTF-8 text in, 24 kHz 16-bit mono PCM out.

German, Spanish, French and Italian work too ([Kitten TTS 2 Pico](https://huggingface.co/KittenML/kitten-tts-2-pico)), but
**from phonemes**: your application has to turn text into them. See [Phonemes](#phonemes-german-spanish-french-italian).

`examples/hello_tts` is a complete project. This page is about using the component in yours.

## Requirements

| | English | Japanese |
|---|---|---|
| Chip | ESP32-P4, both cores. [Tested on rev v3.2 only](#tested-hardware) | the same |
| PSRAM of the chip | 16 or 32 MB | **32 MB**: 16 MB is not enough |
| ESP-IDF | v6.0.3, the only version tested | the same |
| Flash for models | `lk_text` 4,158,116 bytes and `lk_7m` 7,406,356 | `ch_tts` 4,869,584 bytes and `ch_yomi` 10,824,720 |
| PSRAM held / at most | 14.4 / 14.6 million bytes | 16.2 / 18.3 million bytes |
| Internal RAM that `p4_tts_init()` keeps | 317 KB if it can | 80 KB |
| Internal RAM free at the lowest point while speaking, of 551-573 KB before | 177 KB | 340 KB |

With less internal RAM:

| | Free before `p4_tts_init()` | Speed | Lowest while speaking |
|---|---:|---:|---:|
| English | 551 KB | 1.27× real time | 177 KB |
| | 162 KB | 1.25× | 11 KB |
| | 96 KB (earlier measurement) | below real time | |
| | 80 KB (earlier measurement) | `ESP_ERR_NO_MEM` | |
| Japanese | 573 KB | 1.41× | 340 KB |
| | 64 KB | 1.33×, and 6 s to load instead of 2 | 27 KB |

German, Spanish, French and Italian, each:

| | |
|---|---|
| Flash for the model | `kitten` 8,880,756 bytes, with four voices |
| PSRAM held / at most | 9.4 / 11.2 million bytes. 16 MB are enough: tested on the board below with the other 16 MB blocked, at the same speed; not tried on such a chip |
| Speed | German 1.26×, Spanish 1.20×, French 1.27×, Italian 1.22×, without the time a phonemizer takes |
| The same with 25% of core 1 taken by something else | 0.98×, 0.93×, 0.98×, 0.94×: **a little below real time, so long texts can have gaps** (up to 0.2 s in all in these 7 texts) |
| Internal RAM free at the lowest point while speaking, of 570 KB before | 254 KB. With little of it free: not measured |

All measured in a program that does nothing else, with the settings under [Speed](#speed).

### Tested hardware

ESP32-P4 chips differ in revision, clock and PSRAM. Everything here was measured on **one board**, a Waveshare
ESP32-P4-WIFI6-Touch-LCD-4.3: rev v3.2, 400 MHz, 32 MB of PSRAM at 250 MHz, 32 MB of flash.

| | English | Japanese |
|---|---|---|
| Rev v3.2, 400 MHz, 32 MB of PSRAM at 250 MHz | **tested**, 1.27× real time | **tested**, 1.41× |
| The same with the PSRAM at 200 MHz | **tested**, 1.26× | **tested**, 1.38× |
| 16 MB of PSRAM | works on the board above with the other 16 MB blocked, at the same speed, and leaves about 2 MB for your application; not tried on such a chip | **doesn't work**: `p4_tts_init()` returns `ESP_ERR_NO_MEM` |
| Rev v3.0 and v3.1 | not tested; the same build as for v3.2 | the same |
| Before rev v3.0 (v0.x, v1.x): 360 MHz, PSRAM at 200 MHz at most | **compiles, never run**. Estimate: 1.1× | **compiles, never run**. Estimate: 1.2× |
| 16 MB of flash | not tested. The models fit, but the example's partition table and flash size need changing | not tested, and very tight |

The estimates are the speed at 200 MHz less 10% for the slower CPU. So close to real time, little is left for a display or
Wi-Fi.

`idf.py -p PORT flash` prints the revision of your chip. ESP-IDF needs a separate build for those before v3.0, and one
doesn't start on the other. For them, replace the lines for the revision, the CPU and the PSRAM's speed in
`sdkconfig.defaults` with these, and delete `sdkconfig`:

```
CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y
CONFIG_ESP32P4_REV_MIN_100=y            # v1.0 and later
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y
CONFIG_SPIRAM_SPEED_200M=y
```

If you try one of the untested ones, please [tell us](https://github.com/fpt/esp32-p4-tts/issues) how it went.

## Install

In your project:

```sh
idf.py add-dependency "fpt/p4_tts^0.2.3"
```

The first build then puts the component in `managed_components/fpt__p4_tts`. Or start from the example:

```sh
idf.py create-project-from-example "fpt/p4_tts^0.2.3:hello_tts"
```

To work with a copy of your own, put it in `components/p4_tts` of your project, **in a folder of that name**, since ESP-IDF
names the component after it. Or refer to it in `main/idf_component.yml`:

```yaml
dependencies:
  fpt/p4_tts:
    version: "^0.2.3"
    override_path: "/path/to/p4_tts"
```

If `main` lists what it requires, add `p4_tts` to its `PRIV_REQUIRES`.

## Configure

**Language:** `idf.py menuconfig`, *Component config > p4_tts: text to speech > Language*, or a line in your
`sdkconfig.defaults`:

```
CONFIG_P4_TTS_LANGUAGE_ENGLISH=y        # the default
CONFIG_P4_TTS_LANGUAGE_JAPANESE=y       # or this, or GERMAN, SPANISH, FRENCH, ITALIAN
```

This is the only place to choose it. The other engines aren't compiled. (An existing `sdkconfig` keeps its old value when
the defaults change.)

**Japanese voice:** `yamato` (the default) or `mio`, in the same menu (`CONFIG_P4_TTS_JAPANESE_VOICE_MIO=y`). Both are in the
same model file, so the board needs no new models.

**German, Spanish, French and Italian voices:** `CONFIG_P4_TTS_KITTEN_VOICE`, 0 to 3, also all in one file. The menu has their
names.

**Partitions:** the models of your language, by these names. The offsets are up to you.

```
# English
lk_text,  data, 0x41, , 0x400000
lk_7m,    data, 0x40, , 0x780000
# Japanese
ch_tts,   data, 0x42, , 0x500000
ch_yomi,  data, 0x43, , 0xB00000
# German, Spanish, French or Italian: one of them at a time
kitten,   data, 0x44, , 0xA00000
```

Tested on 32 MB of flash only: see [Tested hardware](#tested-hardware).

### Speed

These matter; `examples/hello_tts/sdkconfig.defaults` has them all. They are for chips from rev v3.0 on
([older ones](#tested-hardware)):

```
CONFIG_SPIRAM=y
CONFIG_SPIRAM_SPEED_250M=y              # the models are read from PSRAM all the time
CONFIG_SPIRAM_XIP_FROM_PSRAM=y
CONFIG_CACHE_L2_CACHE_LINE_128B=y
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y
# Synthesis keeps both cores busy for seconds, so the idle tasks don't run and their watchdog would complain
# CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0 is not set
# CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1 is not set
```

## Put the models on the board

`tools/models.py` reads the language and the partition table from your build directory, downloads that language's models
from Hugging Face (pinned by revision and SHA-256), converts all but the English ones to 8 bits, and writes what the board
doesn't have yet. It needs [uv](https://docs.astral.sh/uv/), or Python 3.11 with `pip install esptool numpy safetensors`.

```sh
idf.py build
uv run managed_components/fpt__p4_tts/tools/models.py flash --build build --port PORT
idf.py -p PORT flash monitor
```

For German, Spanish, French and Italian the first conversion runs the voice over some sentences, which takes about a minute.

`verify` instead of `flash` only tells whether the board holds them, and `fetch english`, `fetch japanese` and so on only
download. **It overwrites the partitions above, and nothing else.** Downloads stay in `./models` (72 MB for Japanese):
keep that out of your repository. Only the first run needs the network, the board never does.

## Use

[`p4_tts.h`](include/p4_tts.h) is the whole API.

| | |
|---|---|
| `p4_tts_init(P4_TTS_ENGINE)` | Loads the models: 1 s in English, 2 s in Japanese |
| `p4_tts_deinit()` | Stops, and gives all memory back, in 0.25 s at most. `init` can follow |
| `p4_tts_start(text)` | Speaks a whole text, instead of what was being spoken |
| `p4_tts_open()`, `p4_tts_append(part)`, `p4_tts_finish()` | The same for a text that is still being written. Fragments may end anywhere, even inside a character |
| `p4_tts_read(buf, len)` | Speech that is ready, as 16-bit little-endian mono at `P4_TTS_RATE` (24000). 0 if there is none |
| `p4_tts_state()` | `RUNNING`; `DONE`: read the rest; `FAILED`; `IDLE`. Ask before reading |
| `p4_tts_cancel()` | Stops. No old audio comes out afterwards |
| `p4_tts_stats(&stats)` | Times and gaps of the last request |

- Only `init` and `deinit` block. Call all functions from one task.
- Read faster than you play, as an I2S driver that blocks does by itself. 10 s of speech are buffered in PSRAM.
- Your application may write flash (NVS, files) while a text is spoken. ESP-IDF keeps a core busy while it erases, about 35 ms a sector,
  so many erases in a row slow speech down and can cause gaps.
- `p4_tts_append()` returns false when 16 KB of text are waiting: give the same fragment again later.
- A sentence is spoken when more text follows it, or 0.3 s later. It isn't cut at "Dr." or in "3.5".
- A failed `init` can be told apart: `ESP_ERR_NOT_FOUND` (no partition or no model in it), `ESP_ERR_INVALID_CRC`,
  `ESP_ERR_NO_MEM`.

## Phonemes: German, Spanish, French, Italian

Kitten TTS was trained with the phonemes of [eSpeak NG](https://github.com/espeak-ng/espeak-ng), which is **GPLv3**. This
component is Apache-2.0 and has none of eSpeak's code or data, so it asks your application for phonemes:

```c
static bool phonemes(const char *text, char *ipa, size_t size, void *arg);     /* yours */

p4_tts_set_phonemizer(phonemes, NULL);          /* before p4_tts_init() */
ESP_ERROR_CHECK(p4_tts_init(P4_TTS_ENGINE));
p4_tts_start("Hallo! Wie war dein Tag?");       /* asks for "Hallo", then for "Wie war dein Tag" */
```

The function gets words without punctuation and writes their IPA as eSpeak does, with stress marks and with a tie (U+0361 or
`^`) inside sounds of two letters: `ʦ` as `t͡s`, `aɪ` as `a͡ɪ`. Without ties many words are spoken wrong. Fragments,
sentences and punctuation are handled for you. It runs on the synthesis task, whose stack is `CONFIG_P4_TTS_STACK_KB` (16).

With a build of eSpeak NG for the ESP32 it would be this. The call is checked on a computer; **eSpeak and this component have
not been run together on a board**:

```c
static bool phonemes(const char *text, char *ipa, size_t size, void *arg)
{
    const int mode = espeakPHONEMES_IPA | espeakPHONEMES_TIE | 0x361 << 8;      /* the tie has to be given, too */
    const void *rest = text;
    size_t used = 0;
    ipa[0] = '\0';
    while (rest) {                              /* a clause at a time */
        used += snprintf(ipa + used, size - used, " %s", espeak_TextToPhonemes(&rest, espeakCHARS_UTF8, mode));
        if (used >= size) {
            return false;
        }
    }
    return true;
}
```

**Mind the licence:** an application that is linked with eSpeak NG has to be under the GPLv3 as a whole when you give it to others,
also inside a device. Any other source of the same phonemes will do: a word list, a service, or texts that are
prepared on a computer, as those of `examples/hello_tts` are.

## Limits

- One language per build, one voice each, one request at a time.
- German, Spanish, French and Italian: beside a display or Wi-Fi expect gaps in long texts (see the table above). No phonemizer included, and numbers are read as yours reads them.
- The Japanese engine reads English words as katakana. The English engine doesn't read Japanese.
- A short opening before a long sentence without a comma can still leave a silence in Japanese, up to 0.7 s measured
  (0.9 s with little internal RAM).
  `CONFIG_P4_TTS_LONGEST_HOLD_MS` (1500) is how long the start may be delayed to avoid it: less starts earlier, with
  more silence later.
- A project can't also contain Leokani's own component: its functions would exist twice.

## Licences

The component is under the [Apache License 2.0](LICENSE), Copyright 2026 Youichi Fujimoto. [NOTICE.md](NOTICE.md) lists the
included code by others (MIT and Apache-2.0) and the terms of the models. **The English voice has conditions for commercial
use.**
