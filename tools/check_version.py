# /// script
# requires-python = ">=3.11"
# ///
"""Checks that the component's version is the same in its manifest, its changelog and everything users copy.

    uv run tools/check_version.py [--tag v0.1.2] [--notes]

--tag: it must be this version too. --notes prints the version's part of the changelog, for the GitHub release.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPONENT = ROOT / "components/p4_tts"
EXAMPLE = COMPONENT / "examples/hello_tts"
# Where users are told which version to ask for
MENTIONS = [ROOT / "README.md", COMPONENT / "README.md", EXAMPLE / "README.md", EXAMPLE / "main/idf_component.yml"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tag")
    parser.add_argument("--notes", action="store_true")
    args = parser.parse_args()

    found = re.search(r'^version: "(\d+\.\d+\.\d+)"$', (COMPONENT / "idf_component.yml").read_text(), re.M)
    if not found:
        sys.exit("idf_component.yml has no version like \"1.2.3\"")
    version, wrong = found[1], []
    if args.tag and args.tag != f"v{version}":
        wrong.append(f"the tag is {args.tag}, the manifest says {version}")
    sections = re.split(r"^## ", (COMPONENT / "CHANGELOG.md").read_text(), flags=re.M)[1:]
    title, _, notes = sections[0].partition("\n") if sections else ("", "", "")
    if not re.fullmatch(rf"{re.escape(version)} \(\d{{4}}-\d\d-\d\d\)", title) or not notes.strip():
        wrong.append(f"CHANGELOG.md doesn't begin with \"## {version} (date)\" and what changed")
    for file in MENTIONS:
        asked = re.findall(r"\^(\d+\.\d+\.\d+)", file.read_text())
        if not asked or set(asked) != {version}:
            wrong.append(f"{file.relative_to(ROOT)} asks for {', '.join(sorted(set(asked))) or 'no version'}, not {version}")
    if wrong:
        sys.exit("\n".join(wrong))
    print(notes.strip() if args.notes else f"{version} everywhere")


if __name__ == "__main__":
    main()
