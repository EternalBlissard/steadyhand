"""The C++ side of the hop schedule and the `.emg` header against the Python side.

A file written by `write_emg()` goes through `build/emg_replay_test --dump`; the header
fields and b(0..200) it prints must equal what `ml/emg_format.py` and `ml/features.py` say.
`make emg-replay` builds the binary; `make test-host` does that before pytest.
"""
import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import features  # noqa: E402
from emg_format import write_emg  # noqa: E402

BINARY = Path(__file__).resolve().parent.parent / "build" / "emg_replay_test"
N_HOPS = 200


def dump(path, hops=N_HOPS):
    if not BINARY.exists():
        pytest.fail(f"{BINARY} is missing: run `make emg-replay` first")
    r = subprocess.run([str(BINARY), "--dump", str(path), str(hops)], capture_output=True, text=True)
    fields = {}
    for line in r.stdout.splitlines():
        key, _, rest = line.partition(" ")
        fields[key] = rest
    return r.returncode, fields, r.stderr


@pytest.mark.parametrize("rate,channels,scale_mv", [(2048, 8, 5e-4), (1000, 4, 1e-3), (2000, 1, 0.1), (1111, 3, 7e-5)])
def test_header_and_boundaries_agree(tmp_path, rate, channels, scale_mv):
    rng = np.random.default_rng(rate)
    samples = rng.integers(-32768, 32768, size=(1024, channels)).astype(np.int16)
    path = tmp_path / "a.emg"
    write_emg(path, samples, rate, scale_mv)
    code, got, err = dump(path)
    assert code == 0, err
    assert int(got["n_channels"]) == channels
    assert int(got["sample_rate_hz"]) == rate
    assert float(got["scale_mv"]) == scale_mv
    assert int(got["n_samples"]) == 1024
    assert int(got["first_sample"]) == samples[0, 0]
    assert int(got["last_sample"]) == samples[-1, -1]
    assert int(got["hop_ms"]) == features.HOP_MS
    assert int(got["hops_per_window"]) == features.HOPS_PER_WINDOW
    assert [int(x) for x in got["b"].split()] == [features.boundary(k, rate) for k in range(N_HOPS + 1)]


def test_boundary_cycle_at_2048_hz(tmp_path):
    """The identities the resource manager relies on: 102/103-sample hops, 20 hops = 2048."""
    path = tmp_path / "a.emg"
    write_emg(path, np.zeros((512, 8), dtype=np.int16), 2048, 5e-4)
    _, got, _ = dump(path)
    b = [int(x) for x in got["b"].split()]
    assert [b[k] - b[k - 1] for k in range(1, 6)] == [102, 102, 103, 102, 103]
    assert b[20] == 2048 and b[200] == 20480
    assert all(b[k + 5] == b[k] + 512 for k in range(N_HOPS - 4))


def test_malformed_file_is_refused(tmp_path):
    path = tmp_path / "a.emg"
    write_emg(path, np.zeros((512, 8), dtype=np.int16), 2048, 5e-4)
    raw = path.read_bytes()
    for name, data in [("short", raw[:-1]), ("long", raw + b"\0"), ("magic", b"XEMG" + raw[4:])]:
        bad = tmp_path / f"{name}.emg"
        bad.write_bytes(data)
        code, _, err = dump(bad)
        assert code == 1 and err.strip(), name
