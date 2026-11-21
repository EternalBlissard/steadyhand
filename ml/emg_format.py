"""The `.emg` replay file format read by `emg-resmgr`.

Layout, little-endian:

    offset  size  field
    0       4     magic            b"SEMG"
    4       2     version          1
    6       2     n_channels
    8       4     sample_rate_hz
    12      4     reserved         0
    16      8     scale_mv         float64, millivolts per count
    24      8     n_samples        frames (one frame = n_channels samples)
    32      ...   int16 samples, interleaved by channel, frame after frame

The header is 32 bytes. A value in millivolts is `count * scale_mv`.
"""

import struct
from dataclasses import dataclass

import numpy as np

MAGIC = b"SEMG"
VERSION = 1
HEADER = struct.Struct("<4sHHIIdQ")
HEADER_SIZE = HEADER.size  # 32


class InvalidEmgFile(ValueError):
    """The file is not a well-formed `.emg` file."""


@dataclass(frozen=True)
class EmgHeader:
    n_channels: int
    sample_rate_hz: int
    scale_mv: float
    n_samples: int

    def pack(self) -> bytes:
        return HEADER.pack(
            MAGIC, VERSION, self.n_channels, self.sample_rate_hz, 0, self.scale_mv, self.n_samples
        )


def write_emg(path, samples: np.ndarray, sample_rate_hz: int, scale_mv: float) -> EmgHeader:
    """Write `samples` (int16, shape (n_samples, n_channels)) to `path`."""
    if samples.dtype != np.int16 or samples.ndim != 2:
        raise ValueError("samples must be int16 with shape (n_samples, n_channels)")
    header = EmgHeader(samples.shape[1], sample_rate_hz, scale_mv, samples.shape[0])
    with open(path, "wb") as f:
        f.write(header.pack())
        f.write(np.ascontiguousarray(samples, dtype="<i2").tobytes())
    return header


def read_emg(path) -> tuple[EmgHeader, np.ndarray]:
    """Read an `.emg` file. Rejects wrong magic, version, and any length mismatch."""
    with open(path, "rb") as f:
        raw = f.read()
    if len(raw) < HEADER_SIZE:
        raise InvalidEmgFile(f"{path}: {len(raw)} bytes, shorter than the {HEADER_SIZE}-byte header")
    magic, version, n_channels, rate, _reserved, scale_mv, n_samples = HEADER.unpack_from(raw)
    if magic != MAGIC:
        raise InvalidEmgFile(f"{path}: bad magic {magic!r}")
    if version != VERSION:
        raise InvalidEmgFile(f"{path}: unsupported version {version}")
    if n_channels == 0 or rate == 0 or not scale_mv > 0:
        raise InvalidEmgFile(f"{path}: invalid header values")
    expected = HEADER_SIZE + n_samples * n_channels * 2
    if len(raw) != expected:
        raise InvalidEmgFile(f"{path}: {len(raw)} bytes, header implies {expected}")
    samples = np.frombuffer(raw, dtype="<i2", offset=HEADER_SIZE).reshape(n_samples, n_channels)
    return EmgHeader(n_channels, rate, scale_mv, n_samples), samples
