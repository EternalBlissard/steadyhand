"""qnx/run.sh start [<file.emg>]: what is refused before the guest is touched.

Host only. `ssh`, `scp` and the emulator are replaced by programs that write a marker file, so
a refusal that came too late would be seen (and would start nothing).
"""
import os
import stat
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
RUN_SH = ROOT / "qnx" / "run.sh"


@pytest.fixture
def box(tmp_path):
    fake = tmp_path / "bin"
    fake.mkdir()
    marker = tmp_path / "guest-touched"
    for name in ("ssh", "scp", "qemu-system-x86_64"):
        prog = fake / name
        prog.write_text(f'#!/bin/sh\necho "{name} $*" >> "{marker}"\nexit 1\n')
        prog.chmod(prog.stat().st_mode | stat.S_IXUSR)
    files = tmp_path / "files"
    files.mkdir()
    env = dict(os.environ)
    env["PATH"] = f"{fake}:/usr/bin:/bin"
    env["HOME"] = str(tmp_path)              # no SDP, no image directory
    env["IMAGE_DIR"] = str(tmp_path / "no-image")

    def run(*args):
        done = subprocess.run(["bash", str(RUN_SH), *args], cwd=files, env=env,
                              capture_output=True, text=True, timeout=5)
        return done, marker

    return files, run


def refused(run, arg, word):
    done, marker = run("start", arg)
    assert done.returncode == 2, done.stderr
    lines = done.stderr.splitlines()
    assert len(lines) == 1, done.stderr
    assert lines[0].startswith(f"run        REFUSED: {arg}: "), done.stderr
    assert word in lines[0]
    assert done.stdout == ""
    assert not marker.exists(), marker.read_text()


@pytest.mark.parametrize("name", ["a b.emg", "x;id.emg", "$(id).emg", "-f.emg", ".emg",
                                  ".hidden.emg", "x.txt", "x.emg.joins", "x.emg ", "é.emg",
                                  "x`id`.emg", "x&y.emg", "x.EMG", ""])
def test_bad_name_is_refused_even_when_the_file_exists(box, name):
    files, run = box
    if name:
        (files / name).write_bytes(b"")
        (files / (name.rsplit(".", 1)[0] + ".joins")).write_bytes(b"")
    refused(run, name, "name of a replay file")


def test_bad_name_in_a_good_directory_and_good_name_in_a_strange_one(box):
    files, run = box
    refused(run, "sub/x y.emg", "name of a replay file")
    odd = files / "a dir;$(id)"
    odd.mkdir()
    (odd / "ok.emg").write_bytes(b"")
    # The directory part is free: this one gets as far as the joins file.
    refused(run, "a dir;$(id)/ok.emg", "no readable joins file a dir;$(id)/ok.joins")


def test_name_ending_in_a_newline_is_refused(box):
    _, run = box
    done, marker = run("start", "x.emg\n")
    assert done.returncode == 2
    assert "name of a replay file" in done.stderr
    assert not marker.exists()


def test_missing_file_is_refused(box):
    _, run = box
    refused(run, "/nonexistent/x.emg", "no such replay file")
    refused(run, "x.emg", "no such replay file")


def test_directory_is_refused(box):
    files, run = box
    (files / "d.emg").mkdir()
    refused(run, "d.emg", "no such replay file")


def test_file_without_joins_is_refused(box):
    files, run = box
    (files / "x.emg").write_bytes(b"")
    refused(run, "x.emg", "no readable joins file x.joins")
    refused(run, str(files / "x.emg"), f"no readable joins file {files / 'x.joins'}")


def test_three_arguments_is_usage(box):
    files, run = box
    (files / "x.emg").write_bytes(b"")
    (files / "x.joins").write_bytes(b"")
    done, marker = run("start", "x.emg", "more")
    assert done.returncode == 2
    assert done.stderr.startswith("usage: run.sh start [<file.emg>]|")
    assert not marker.exists()


def test_default_file_and_its_joins_are_in_the_repository():
    # What `start` without an argument names.
    text = RUN_SH.read_text()
    assert "EMG_GIVEN=data/sample/replay_p18.emg" in text
    assert (ROOT / "data/sample/replay_p18.emg").is_file()
    assert (ROOT / "data/sample/replay_p18.joins").is_file()
