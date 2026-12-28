"""Replay the straight-line OOG block emitted into a real SteamVR SPIR-V module.

Only the operations used in this block are supported. Each row is one fragment.
Texture filtering is supplied by the fixture; the rest, including the BT.709
matrix, tap coordinates, key tests and final OpPhi input, comes from the binary.
"""
import struct
import numpy as np


def instructions(path):
    words = np.fromfile(path, dtype="<u4").tolist()
    assert words[0] == 0x07230203
    i = 5
    while i < len(words):
        size = words[i] >> 16
        assert size and i + size <= len(words)
        yield words[i] & 65535, words[i+1:i+size]
        i += size


def vector(parts):
    return np.concatenate(np.broadcast_arrays(*parts), axis=1)


class Decoder:
    def __init__(self, path, site=0):
        code = list(instructions(path))
        # The injected label follows the handshake's conditional branch.
        starts = [i for i in range(4, len(code))
                  if [op for op, _ in code[i-4:i+1]] == [184, 247, 250, 248, 103]]
        assert len(starts) == 2
        start = starts[site]
        label, = code[start-1][1]
        assert code[start-2][1][1] == label
        end = next(i for i in range(start, len(code)) if code[i][0] == 249)
        self.block = code[start:end]
        self.result, = [a[j-1] for op, a in code[end:] if op == 245
                        for j in range(3, len(a), 2) if a[j] == label]

        # Input to the injected block: Valve's sampled VYU and decoded RGB.
        i = max(i for i in range(start) if code[i][0] == 145)
        assert [op for op, _ in code[i-3:i+1]] == [88, 79, 131, 145]
        _, self.raw, _, self.uv, *_ = code[i-3][1]
        _, self.rgb, matrix, _ = code[i][1]
        offset = code[i-1][1][3]
        values = self.constants = {}
        floats, vectors, matrices = set(), set(), set()
        for op, a in code[:i]:
            if op == 22:
                floats.add(a[0])
            elif op == 23 and a[1] in floats:
                vectors.add(a[0])
            elif op == 24 and a[1] in vectors:
                matrices.add(a[0])
            elif op == 43 and a[0] in floats:
                values[a[1]] = np.array([[struct.unpack("<f", struct.pack("<I", a[2]))[0]]],
                                         dtype=np.float32)
            elif op == 44 and a[0] in vectors | matrices and all(x in values for x in a[2:]):
                values[a[1]] = np.concatenate([values[x] for x in a[2:]],
                                               axis=int(a[0] in vectors))
        self.matrix, self.offset = values[matrix], values[offset]

    def center(self, raw):
        return (raw[:, [1, 2, 0]] - self.offset) @ self.matrix

    def run(self, pixels, size, sample):
        size = np.array([size], dtype=np.float32)
        v = self.constants.copy()
        v[self.uv] = np.asarray(pixels, dtype=np.float32) / size
        v[self.raw] = sample(pixels)
        v[self.rgb] = self.center(v[self.raw])
        binary = {129: np.add, 131: np.subtract, 133: np.multiply, 136: np.divide,
                  142: np.multiply, 166: np.logical_or, 167: np.logical_and,
                  184: np.less, 186: np.greater, 188: np.less_equal, 190: np.greater_equal}
        ext = {4: np.abs, 8: np.floor, 37: np.minimum, 40: np.maximum, 43: np.clip}
        for op, (_, dest, *a) in self.block:
            if op in (61, 86):  # sampler and sampled image
                continue
            if op == 103:
                out = size
            elif op == 112:
                out = v[a[0]].astype(np.float32)
            elif op == 88:
                out = sample(v[a[1]] * size)
            elif op == 81:
                out = v[a[0]][:, [a[1]]]
            elif op == 80:
                out = vector([v[x] for x in a])
            elif op == 79:
                out = np.hstack((v[a[0]], v[a[1]]))[:, a[2:]]
            elif op == 145:
                out = v[a[1]] @ v[a[0]]
            elif op == 168:
                out = ~v[a[0]]
            elif op == 169:
                out = np.where(*(v[x] for x in a))
            elif op == 12:
                out = ext[a[1]](*(v[x] for x in a[2:]))
            elif op in binary:
                out = binary[op](v[a[0]], v[a[1]])
            else:
                raise ValueError(f"unhandled decoder opcode {op}")
            v[dest] = out
        result = v[self.result]
        assert np.isfinite(result).all()
        return result
