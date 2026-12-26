---
name: release
description: Release a new version of the p4_tts component to the ESP Component Registry. Use when asked to release, publish or tag a version of fpt/p4_tts, or to prepare one.
---

# Releasing p4_tts

Pushing a tag `vX.Y.Z` publishes the component: `.github/workflows/release.yml` runs all of CI, uploads it, builds the
example from the Registry in English, Japanese and German and makes the GitHub release. **CI has no board, so the tests on one come
first.** A published version can't be changed or replaced, and its number can't be used again.

## 1. Prepare

1. Be on `main`, up to date, with a clean tree. `git log $(git describe --tags --abbrev=0)..` shows what is new, and
   `git diff --stat <last tag> -- components/p4_tts` whether the package changed at all: if not, there is nothing to release.
2. Choose the version. Before 1.0: the last number for fixes and additions, the middle one for new languages, or if
   applications must change something (an API, a Kconfig option, the models or their partitions).
3. Write it to `components/p4_tts/idf_component.yml`, to a new first section of `components/p4_tts/CHANGELOG.md`
   (`## X.Y.Z (YYYY-MM-DD)`, what changes for users), to the `^X.Y.Z` in the three READMEs and in
   `examples/hello_tts/main/idf_component.yml`, and to the status line of `CLAUDE.md`. `uv run tools/check_version.py` finds what
   was forgotten.

## 2. Test

On this computer and on the board; `make check` may run while the board is busy. Other programs may use the port too: look
with `lsof /dev/cu.wchusbserial*` first.

```sh
make check
make flash models test bench                # English
make flash models test bench APP=ja         # Japanese
make flash models test bench APP=de         # German, for all four languages of Kitten TTS
make flash models test APP=chibi            # only after a change in components/p4_tts/chibi
```

Compare `bench` with *Measurements* in `CLAUDE.md`: speed within 2%, no new gaps. `test` must report the same free memory after
every unloading. Slower, or a new gap: stop and find out why. If hardware support changed, update *Tested hardware* in the
component's README, and call nothing tested that wasn't.

## 3. Push, and wait for CI

Ask before pushing. Stage files by name, commit as `Release p4_tts X.Y.Z: <what it brings>`, push `main`, then:

```sh
gh run watch --exit-status $(gh run list --workflow ci.yml --commit $(git rev-parse HEAD) --json databaseId --jq '.[0].databaseId')
```

## 4. Publish

**This can't be undone.** Do it only if the user has asked to publish this version; otherwise say what was tested and ask.

```sh
git tag -a vX.Y.Z -m "p4_tts X.Y.Z" && git push origin vX.Y.Z
gh run watch --exit-status $(gh run list --workflow release.yml --branch vX.Y.Z --json databaseId --jq '.[0].databaseId')
```

(A run takes some seconds to appear.) Then report the links: `https://components.espressif.com/components/fpt/p4_tts/versions/X.Y.Z`
and the GitHub release.

## If it fails

- **Before "Publish" succeeded:** nothing is out. Fix it on `main`, then move the tag (`git tag -d`, `git push --delete origin
  vX.Y.Z`, tag again); ask first, since it changes the public repository.
- **"Publish" says it isn't authorized:** the Registry doesn't trust the workflow. The component's owner sets that on
  components.espressif.com: *Permissions*, namespace `fpt`, `p4_tts`, *Trusted Uploaders*: repository
  `fpt/esp32-p4-tts`, environment `registry`, no branch. Then `gh run rerun --failed <run>`.
- **After it:** the version is out. Never move its tag. If only the listing was slow, `gh run rerun --failed <run>`. If the
  component is broken, release the next version, and the owner can yank the bad one:
  `compote component yank --namespace fpt --name p4_tts --version X.Y.Z --message "<reason>"`.

## By hand

If GitHub Actions is down. It needs `compote registry login --default-namespace fpt`, by the user, in their own terminal.
Never print the login file or a token. The login is in `~/.espressif/tools` if ESP-IDF's installer set `IDF_TOOLS_PATH` there:

```sh
make pack
. ~/esp/esp-idf-v6/export.sh
IDF_TOOLS_PATH=~/.espressif/tools compote component upload --project-dir components/p4_tts --namespace fpt --name p4_tts \
    --archive $PWD/dist/p4_tts_X.Y.Z.tgz        # first with --dry-run
```

Tag it afterwards: the workflow then finds the version there, skips the upload and does the rest.
