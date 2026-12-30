"""Resets the board and runs console commands of main/main.c.

    uv run tools/board.py PORT [command ...]        e.g. bench "say Hello there."

The audio of a dump command is saved as out/dump-<n>.wav. Exits with 1 if a command fails.
"""
import sys
import time
import wave
import zlib
from pathlib import Path

import serial

BAUD = 921600       # CONFIG_ESP_CONSOLE_UART_BAUDRATE
RATE = 24000        # P4_TTS_RATE
QUIET_S = 30        # the longest a command may print nothing
OUT = Path(__file__).resolve().parent.parent / "out"


class Board:
    """The console. The port's timeout is set once: pyserial reconfigures the port on every change, and the CH34x
    driver on macOS drops what is arriving then."""

    def __init__(self, port):
        self.port = port
        self.buffer = b""

    def fill(self, seconds):
        end = time.monotonic() + seconds
        while not (data := self.port.read(4096)):
            if time.monotonic() > end:
                sys.exit(f"nothing from the board for {seconds} s (last: {self.buffer[-80:]!r})")
        self.buffer += data

    def line(self):
        while b"\n" not in self.buffer:
            self.fill(QUIET_S)
        line, self.buffer = self.buffer.split(b"\n", 1)
        return line.decode("utf-8", "replace").rstrip()

    def bytes(self, size):
        while len(self.buffer) < size:
            self.fill(5)
        data, self.buffer = self.buffer[:size], self.buffer[size:]
        return data

    def send(self, command):
        self.port.write(command.encode() + b"\n")


def wait(board, dump, end="@ok"):
    """Prints the board's output up to the end of a command. False if it failed, or if the board started again meanwhile."""
    while True:
        line = board.line()
        if line.startswith("@pcm "):
            _, size, crc = line.split()
            pcm = board.bytes(int(size))
            if zlib.crc32(pcm) != int(crc, 16):
                sys.exit("the audio arrived damaged")
            OUT.mkdir(exist_ok=True)
            with wave.open(str(dump), "wb") as file:
                file.setnchannels(1)
                file.setsampwidth(2)
                file.setframerate(RATE)
                file.writeframes(pcm)
            print(f"saved {dump}")
            continue
        print(line, flush=True)
        if line == end:
            return True
        if line == "@ready":
            print("the board has restarted by itself")
            return False
        if line.startswith("@error") or "Guru Meditation" in line or "abort() was called" in line:
            if not line.startswith("@error"):
                time.sleep(0.2)     # the registers and the stack
                board.buffer += board.port.read(8192)
                print(board.buffer.decode("utf-8", "replace"))
            return False


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    with serial.Serial(sys.argv[1], BAUD, timeout=0.02) as port:
        port.dtr = False
        port.rts = True
        time.sleep(0.1)
        port.reset_input_buffer()
        port.rts = False
        board = Board(port)
        while "Calling app_main" not in board.line():       # not an "@ready" from before the reset
            pass
        ok = wait(board, None, "@ready")
        for n, command in enumerate(sys.argv[2:]):
            if not ok:
                break
            print(f"> {command}")
            board.send(command)
            ok = wait(board, OUT / f"dump-{n}.wav", "@ready" if command.split()[0] == "leave" else "@ok")
    sys.exit(not ok)


if __name__ == "__main__":
    main()
