#!/usr/bin/env python3
"""Copy standard input to standard output unchanged and stamp every complete line.

    stamp_lines.py <stamp file>

A test tool for qnx/measure.sh, between the ssh session of `launcher -s` and
status-lines.txt; not the bridge. Bytes go out as they came in, in the pieces they came in
(os.read on descriptor 0, os.write on descriptor 1). Per complete line, one line in the
stamp file:

    <host time.monotonic_ns()> <byte length without the '\\n'> <status|events|other>

The time is read once after the read() that brought the line's '\\n'; the kind is told from
the prefixes `@status ` and `@events ` and nothing else of a line is looked at. Bytes after
the last '\\n' are an unfinished line: copied, not stamped. Ends at the end of input. Exit
status 0, 2 on a usage error. Standard library only.

Arrival times on the host of lines from a QEMU guest on a laptop, never hardware figures.
"""
import os
import sys
import time


def kind_of(line):
    if line.startswith(b"@status "):
        return "status"
    if line.startswith(b"@events "):
        return "events"
    return "other"


def copy(read, write, stamp, clock=time.monotonic_ns):
    """read() gives the next bytes (b"" at the end), write(bytes) takes them, stamp(text)
    takes one stamp line. Returns the number of bytes of an unfinished last line."""
    pending = b""
    while True:
        data = read()
        if not data:
            return len(pending)
        now = clock()
        write(data)
        pending += data
        *whole, pending = pending.split(b"\n")
        for line in whole:
            stamp(f"{now} {len(line)} {kind_of(line)}\n")


def write_all(fd, data):
    while data:
        data = data[os.write(fd, data):]


def main(argv):
    if len(argv) != 2:
        print("usage: stamp_lines.py <stamp file>", file=sys.stderr)
        return 2
    with open(argv[1], "w", buffering=1) as stamps:
        copy(lambda: os.read(0, 65536), lambda data: write_all(1, data), stamps.write)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
