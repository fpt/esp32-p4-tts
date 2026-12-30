# p4_tts: offline text to speech for the ESP32-P4

An ESP-IDF component that turns ordinary text into speech **on the chip itself**, in **English or Japanese**. UTF-8 text
goes in, 24 kHz PCM comes out. There is no cloud service, no API key and no network at run time.

It also speaks **German, Spanish, French and Italian**, but from phonemes, which your application has to provide: the
[component's README](components/p4_tts/README.md#phonemes-german-spanish-french-italian) says how, and why.

- **Natural voices:** neural models of 7 million parameters (English) and 4.5 million (Japanese, with a 10-million one
  that reads kanji, numbers and English words)
- **Faster than it plays:** 1.27× real time in English and 1.41× in Japanese, text processing included
- **Text as it is written:** give it a language model's reply in fragments, and it starts with the first sentence
- **Few gaps:** a scheduler delays the start just long enough for the next sentence to be ready
- **One language per build:** the others' code and models take no space

```c
#include "p4_tts.h"

ESP_ERROR_CHECK(p4_tts_init(P4_TTS_ENGINE));    /* the language chosen in menuconfig */
p4_tts_start("Your flight leaves at 7:45 AM.");

int16_t pcm[240];
for (;;) {
    p4_tts_state_t state = p4_tts_state();      /* before reading */
    size_t bytes = p4_tts_read((uint8_t *)pcm, sizeof pcm);     /* never blocks */
    if (bytes) {
        play(pcm, bytes);                       /* yours: I2S, a file, a socket */
    } else if (state != P4_TTS_RUNNING) {
        break;                                  /* P4_TTS_DONE, or P4_TTS_FAILED */
    } else {
        vTaskDelay(1);
    }
}
```

## Try it

You need an ESP32-P4 (tested: rev v3.2 with 32 MB of PSRAM and flash), [ESP-IDF v6.0.3](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32p4/get-started/)
and [uv](https://docs.astral.sh/uv/). The example plays through the speaker of a Waveshare
ESP32-P4-WIFI6-Touch-LCD-4.3; for another board, replace its `components/speaker`.

**Other P4 chips:** Japanese needs 32 MB of PSRAM, English should do with 16 MB, but leaves only about 2 MB of it. Chips before rev v3.0 (360 MHz) need other
settings, and nobody has run it on one yet. See [Tested hardware](components/p4_tts/README.md#tested-hardware).

```sh
idf.py create-project-from-example "fpt/p4_tts^0.2.2:hello_tts"
cd hello_tts
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.english" build     # or japanese, german, spanish, french, italian
uv run managed_components/fpt__p4_tts/tools/models.py flash --port PORT      # downloads the models, once
idf.py -p PORT flash monitor
```

In your own project: `idf.py add-dependency "fpt/p4_tts^0.2.2"`, then see the
[component's README](components/p4_tts/README.md) for partitions, settings and API.

## Measured

On the Waveshare board above: ESP32-P4 rev v3.2 at 400 MHz, PSRAM at 250 MHz, 128 KB of L2 cache, ESP-IDF v6.0.3, with
nothing else running. 7 English texts of 2-9 s and 9 Japanese ones, 88 s of speech in all, on 2026-12-25.

| | English | Japanese |
|---|---:|---:|
| Speed, from text to speech | **1.27×** real time | **1.41×** real time |
| Speed of the voice model alone | 1.30× | 1.71× |
| First audio after `p4_tts_start()` | 0.15-0.75 s | 0.9-2.4 s |
| Flash for the models | 11.6 MB | 15.7 MB |
| PSRAM, at most | 14.6 MB | 18.3 MB |
| Internal RAM free before start: needed | about 160 KB | about 64 KB |

(MB are million bytes here.) The whole example is an app of 0.34 MB.

The languages from phonemes, on 2026-12-26, 7 texts each, without the time to make the phonemes:

| | German | Spanish | French | Italian |
|---|---:|---:|---:|---:|
| Speed | 1.26× | 1.20× | 1.27× | 1.22× |
| With 25% of one core taken by something else | 0.98× | 0.93× | 0.98× | 0.94× |
| First audio | 0.4-1.5 s | 0.6-1.7 s | 0.5-1.6 s | 0.7-1.5 s |

One model takes 8.9 MB of flash and 11.2 MB of PSRAM at most.

**What to expect.** The Japanese voice makes a phrase at a time, so its first sound comes later than in English. A very
short opening before a long sentence without a comma (「はい。明日は全国的に晴れますが…」) still leaves 0.6-0.7 s of
silence after it, although the start is held back for 1.5 s. A display or Wi-Fi on the same cores will make it slower: we have
not measured that.

## Credits

This component would not exist without the people who made the models small enough and gave them away:

- **[Leokani](https://github.com/Milliwatt-Labs/leokani-esp-idf)** by Milliwatt Labs is the English engine, used
  as it is but for fixes in how it handles memory: its voice, its text front end, its ESP32-P4 code, and the audio buffer both languages use.
- **[chibi-tts](https://github.com/simulacra-inc/chibi-tts), [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi) and
  [chibi-runtime](https://github.com/simulacra-inc/chibi-runtime)** by nyosegawa (Sakasegawa) are the Japanese voice,
  the Japanese reader, and the Rust runtime that `components/p4_tts/chibi` is a C port of
  ([article](https://nyosegawa.com/posts/chibi-tts-and-chibi-yomi/)).

- **[Kitten TTS 2 Pico](https://huggingface.co/KittenML/kitten-tts-2-pico)** by KittenML is the German, Spanish, French and Italian
  voice. `components/p4_tts/kitten` computes it in integers, in new C code.

They don't endorse this project; mistakes in the port are ours.

## Licences

The models are downloaded from their publishers and have their own terms. **The English voice has conditions for
commercial use**, and its audio watermark must stay; the English text data requires attribution. The Japanese models and Kitten
TTS are Apache-2.0. eSpeak NG, the usual source of phonemes for Kitten TTS, is GPLv3 and **not** part of this project. [NOTICE.md](components/p4_tts/NOTICE.md) has the details, also of the included code (MIT and Apache-2.0).

This project's own code is under the [Apache License 2.0](LICENSE), Copyright 2026 Youichi Fujimoto.

## How it works

```
fragments of text ─► the engine finds the first complete sentence ─► reads it ─► makes its speech
                                                                                      │
     p4_tts_read() ◄─ the scheduler: start now, or wait for the next sentence? ◄─ buffer in PSRAM
```

Everything between text and PCM happens in one task of its own, with a worker on the other core.
[docs/CONCEPT.md](docs/CONCEPT.md) explains the design.

### Adding a language

An engine is one struct of functions ([engine.h](components/p4_tts/src/engine.h)): load and unload the models, find the first piece
of a text that can be spoken, speak it, and foretell how long the next pieces will take. It hands PCM of 24 kHz
to a sink. The queue, the scheduler, cancelling, fragments, statistics and the application's API then work as they are.
Besides the engine it takes an entry in `Kconfig`, `CMakeLists.txt`, `p4_tts.h` and `tools/models.py`.

## Development

`make help` lists the commands: `make flash`, `make bench` and `make test` drive a console app on the board (`APP=ja` for
Japanese, `de`, `es`, `fr` and `it` for the others). `make check` compares the ports with the original's PyTorch results or a float
model and tests the scheduler, on your computer. `make pack` makes the component's archive.

GitHub Actions does all that needs no board on every push and pull request, and publishes a version when its tag is pushed:
see [how to release](.claude/skills/release/SKILL.md).

| | |
|---|---|
| `components/p4_tts` | The component, all that a project needs |
| `main` | The development app |
| `tests` | Host tests, and an app for the Japanese engine alone |
| `tools` | The console's client, and the reference for the tests |
