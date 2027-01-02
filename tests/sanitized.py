"""What check_memory.py and fuzz.py have in common: compiling the engines' text code with the sanitizers."""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPONENT = ROOT / "components/p4_tts"
LEOKANI, CHIBI, KITTEN = COMPONENT / "third_party/leokani/src/text", COMPONENT / "chibi", COMPONENT / "kitten"
COMMON = ["-O2", "-g", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
CHECK = {
    # A variable that nothing has set is a wild pointer, not what the stack happens to hold.
    "address": [*COMMON, "-ftrivial-auto-var-init=pattern", "-fsanitize=address,undefined"],
    # Reports each decision that depends on something that nothing has set. Only clang on Linux has it.
    "memory": [*COMMON, "-fsanitize=memory", "-fsanitize-memory-track-origins=2"],
}
FLAGS = ["-std=gnu11", "-I", LEOKANI, "-I", COMPONENT / "src",
         *(part for root in (CHIBI, KITTEN) for folder in ("include", "src") for part in ("-I", root / folder))]
WARNINGS = ["-Wall", "-Wextra", "-Werror", "-Wno-sign-compare"]


def leokani_text(folder):
    """lk_text.c, but every allocation from its arena is one of its own: so the sanitizer sees its ends, and it can fail."""
    source = (LEOKANI / "lk_text.c").read_text()
    block = "size_t cap = n > 8192 ? n : 8192;"
    if source.count(block) != 1:
        sys.exit("ar_alloc() in lk_text.c has changed: change leokani_text() in sanitized.py, too")
    # -ftrivial-auto-var-init=pattern gives a string that nothing has set a negative length, which us_cat() takes for an empty one.
    copy = "static void us_cat(lk_text *t, us *s, const uint32_t *c, int n)\n{\n"
    if source.count(copy) != 1:
        sys.exit("us_cat() in lk_text.c has changed: change leokani_text() in sanitized.py, too")
    source = source.replace(copy, "void test_unset(void);\n" + copy + "    if (n < -1000000) test_unset();\n")
    out = Path(folder) / "lk_text.c"
    out.write_text(source.replace(block, "size_t cap = n;"))
    return out


def build(program, sources, folder, cc="cc", options=lambda file: [], link=(), sanitizer="address"):
    """options: what to add for a file. The products (_kernels) don't depend on the text and are most of the work: not checked, except
    by the memory sanitizer, which has to see every write."""
    jobs = []
    for file in sources:
        more = ["-O3"] if file.stem.endswith("_kernels") and sanitizer != "memory" else CHECK[sanitizer]
        if file.stem == "lk_text":
            # Where a text is empty it adds 0 to NULL and copies 0 bytes from there: harmless, but reported on Linux.
            more = [*more, "-w", *(["-fno-sanitize=pointer-overflow,nonnull-attribute"] if sanitizer == "address" else []), *(f"-D{name}=test_{name}" for name in ("malloc", "calloc", "realloc", "free"))]
        else:
            more = [*more, *WARNINGS]
        out = Path(folder) / f"{file.stem}.o"
        jobs.append((out, subprocess.Popen([cc, *FLAGS, *more, *options(file), "-c", file, "-o", out])))
    if any([job.wait() for _, job in jobs]):
        sys.exit("doesn't compile")
    subprocess.run([cc, *CHECK[sanitizer], *link, "-o", program, *(out for out, _ in jobs), "-lm"], check=True)
