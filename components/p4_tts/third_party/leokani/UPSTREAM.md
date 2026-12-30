# Leokani

The code of the `leokani` component of https://github.com/Milliwatt-Labs/leokani-esp-idf, by Milliwatt Labs, MIT
(`LICENSE`, `NOTICE.md`).

- Version 1.1.1, commit `7057432b7cc2b2da8299887d5abaddcf1edb1202`, folder `components/leokani`
- Local changes: four in `src/text/lk_text.c`, marked `p4_tts:`. Upstream has none of them (looked on 2026-12-29).
  - `clusters()` sets `*cs` when it is out of memory, too: `phonemize()` reads `cs[0]`.
  - `phonemize()` collects the marks after a word backwards and turns them round. It copied them for each mark, which took 4 MB for
    1000 of them. The phonemes are the same.
  - `piece()` fails when memory runs out before or while the alternates of a word are looked up for the second time. It read one that
    nothing had set.
  - `to_ids()` fails when `clusters()` had no memory. It left the sentence out and reported success.
- The rest of `src/`, `LICENSE` and `NOTICE.md` are byte for byte upstream's. Its build files are left out:
  `CMakeLists.txt` of p4_tts builds the sources, `lk_eng_p4_linear.c` through `src/leokani_release.c`, which adds the
  release of its memory: check the static variables there when updating.

It is included because upstream isn't on the ESP Component Registry, and a component there can't depend on a Git
repository.

To update: replace those three with upstream's, make the local changes again if it still needs them (`make check-memory` tells), change the version above, and compare `CMakeLists.txt` with upstream's.
Then compare `chunks()` in `src/text/lk_text.c` with `src/english_text.c`, which follows the same rule, and run
`make check` in the p4_tts repository.
