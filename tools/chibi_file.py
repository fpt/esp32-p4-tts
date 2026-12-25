"""The model files of components/chibi (little-endian; components/chibi/src/chibi_file.h):

  a magic of 4 bytes, version, number of tensors, 0
  the configuration, u32 and float32 values
  a table entry a tensor: name[40], kind, rows, columns, offset
  the tensors, each 16-byte aligned

Kinds: 0 float32 [rows, columns]. 1 int8 [rows, columns] with every row padded to 16 bytes, then a float32 scale a
row. Matrices are [outputs, inputs]. 2 bytes [rows, columns].
"""
import struct

import numpy as np

F32, Q8, BYTES = 0, 1, 2


def matrix(name, array, weights="q8"):
    """An entry of a [rows, columns] matrix, in int8 with a scale a row: its largest weight becomes 127"""
    array = np.atleast_2d(array).astype("<f4")
    if weights == "f32":
        return name, F32, array.shape, array.tobytes()
    scale = np.abs(array).max(1) / 127
    scale[scale == 0] = 1
    padded = np.zeros((array.shape[0], -(-array.shape[1] // 16) * 16), np.int8)
    padded[:, : array.shape[1]] = np.rint(array / scale[:, None]).astype(np.int8)
    return name, Q8, array.shape, padded.tobytes() + scale.astype("<f4").tobytes()


def table(name, array, dtype):
    """An entry of a table that C reads as rows of `dtype`"""
    array = np.asarray(array, dtype)
    rows = len(array)
    return name, BYTES, (rows, array.nbytes // rows), array.tobytes()


def pack(magic, ints, floats, entries):
    head = struct.pack("<4sIII", magic, 1, len(entries), 0)
    head += struct.pack(f"<{len(ints)}I{len(floats)}f", *ints, *floats)
    at = len(head) + 56 * len(entries)
    index, body = b"", bytearray()
    for name, kind, shape, data in entries:
        assert len(name) < 40, name
        body += bytes(-(at + len(body)) % 16)
        index += struct.pack("<40sIIII", name.encode(), kind, *shape, at + len(body))
        body += data
    return head + index + bytes(body)
