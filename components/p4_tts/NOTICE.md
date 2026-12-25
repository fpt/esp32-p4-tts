# Notices

p4_tts, Copyright 2026 Youichi Fujimoto, is licensed under the Apache License 2.0 (`LICENSE`).

The package also contains code by others. It contains no models: `tools/models.py` downloads them from their publishers, and
firmware or devices that carry them must meet their terms.

## Code by others in this package

| Where | What | Licence |
|---|---|---|
| `third_party/leokani/` | [leokani-esp-idf](https://github.com/Milliwatt-Labs/leokani-esp-idf) 1.1.1, Copyright (c) 2026 Milliwatt Labs, unchanged | MIT, `third_party/leokani/LICENSE` |
| `src/english_text.c` | Rewritten after `chunks()` in Leokani's `lk_text.c` | MIT, the same |
| `chibi/` | A port to C of parts of [chibi-runtime](https://github.com/simulacra-inc/chibi-runtime) (Rust and JavaScript, commit `5108208f8384fe90f5bcc4cec58a6d9a9b08fb5d`), Copyright 2026 Sakasegawa. Changed throughout: another language, model file format and memory layout, SIMD for the ESP32-P4 | Apache-2.0, `chibi/LICENSE` |
| `tools/convert_chibi_*.py` | Read the checkpoints of [chibi-tts](https://github.com/simulacra-inc/chibi-tts) and [chibi-yomi](https://github.com/simulacra-inc/chibi-yomi), Copyright 2026 Sakasegawa | Apache-2.0, `chibi/LICENSE` |
| `examples/hello_tts/components/speaker/` | Pins and codec setup after `board_waveshare_p4_lcd43.c` of [muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk), Copyright (c) Meta Platforms, Inc. and affiliates | Apache-2.0, the text is in `chibi/LICENSE` |

## Models, downloaded separately

| Model | Licence |
|---|---|
| [Leokani-tts 7M](https://huggingface.co/milliwattlabs/leokani-tts-7M), the English voice | [Milliwatt Labs Model License](https://milliwattlabs.com/license/): conditions for commercial use, and its audio watermark must stay |
| Leokani G2P text data, in the same place | CC BY 4.0. Credit it as "Leokani G2P by Milliwatt Labs (milliwattlabs.com)"; `third_party/leokani/NOTICE.md` has the notices that firmware carrying it should include |
| [chibi-tts](https://huggingface.co/simulacra-inc/chibi-tts) and [chibi-yomi](https://huggingface.co/simulacra-inc/chibi-yomi), the Japanese voice and reader | Apache-2.0 |
