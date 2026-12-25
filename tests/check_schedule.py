"""Plays random texts through schedule.c with a fake clock.

    uv run tests/check_schedule.py
"""
import ctypes as C
import random
import subprocess
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent / "components/p4_tts/src/schedule.c"


class Unit(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("first_us", "rest_us", "audio_us")]


class Schedule(C.Structure):
    _fields_ = [(n, C.c_int64) for n in ("play_at", "queued_us", "held_since", "silent_from", "gap_us", "gap_before_us",
                                          "longest_hold_us")]
    _fields_ += [("started", C.c_bool), ("first", C.c_bool)]


def play(lib, units, hold=10**9, expected=None):
    """The time of the first sound and the silence between units; `expected` is what the engine foretells"""
    expected = expected or units
    s, now, first = Schedule(), 0, None
    lib.schedule_reset(C.byref(s), C.c_int64(hold))
    for i, u in enumerate(units):
        now += u.first_us
        rest = expected[i + 1 :]
        lib.schedule_unit(C.byref(s), C.c_int64(now), u.audio_us, expected[i].rest_us, (Unit * len(rest))(*rest), len(rest))
        if first is None or first > now:
            first = s.play_at
        now += u.rest_us
    return first, s.gap_us


def needed(units):
    """The earliest start with no gap, worked out from all the times at once"""
    now = audio = start = 0
    for u in units:
        now += u.first_us
        start = max(start, now - audio)
        now += u.rest_us
        audio += u.audio_us
    return start


def main():
    with tempfile.TemporaryDirectory() as folder:
        library = Path(folder) / "schedule.so"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
                        "-fno-sanitize-recover=undefined", "-shared", "-fPIC", "-o", library, SOURCE], check=True)
        lib = C.CDLL(str(library))
    choose = random.Random(7)
    guessed = at_once = 0
    for _ in range(5000):
        units = [Unit(choose.randrange(50, 3000) * 1000, choose.randrange(500) * 1000, choose.randrange(300, 7000) * 1000)
                 for _ in range(choose.randrange(1, 8))]
        # Told the truth, it starts as early as possible without a gap.
        assert play(lib, units) == (needed(units), 0)
        # It never waits longer than it may.
        assert play(lib, units, hold=300_000)[0] <= units[0].first_us + 300_000
        assert play(lib, units, hold=0)[0] == units[0].first_us
        # With guesses off by up to a fifth
        guess = [Unit(*(int(v * choose.uniform(0.8, 1.2)) for v in (u.first_us, u.rest_us, u.audio_us))) for u in units]
        guessed += play(lib, units, expected=guess)[1]
        at_once += play(lib, units, hold=0)[1]
    assert guessed < 0.1 * at_once
    # Told of the next unit only after the first is made, but before it plays
    s, next_one = Schedule(), (Unit * 1)(Unit(2_000_000, 0, 1_000_000))
    guess = (Unit * 1)(Unit(1_200_000, 0, 1_000_000))
    lib.schedule_reset(C.byref(s), C.c_int64(10**9))
    lib.schedule_unit(C.byref(s), C.c_int64(0), 1_000_000, 100_000, guess, 1)
    assert s.play_at == 300_000
    lib.schedule_again(C.byref(s), C.c_int64(100_000), next_one, 1)
    assert s.play_at == 1_100_000
    lib.schedule_again(C.byref(s), C.c_int64(1_200_000), next_one, 1)
    assert s.play_at == 1_100_000
    # A greeting of 1 s before a sentence that takes 1.3 s: it waits for the 0.3 s.
    assert play(lib, [Unit(600_000, 0, 1_000_000), Unit(1_300_000, 0, 3_000_000)]) == (900_000, 0)
    print("5000 texts played without a gap, starting as early as possible; with guesses off by a fifth, "
          f"{guessed / at_once:.1%} of the silence there is without waiting")


if __name__ == "__main__":
    main()
