#!/usr/bin/env python3
"""Generate `lean/Steadyhand/Params.lean` and `common/params.h` from `common/params.toml`.

    python3 common/gen_params.py           write both files
    python3 common/gen_params.py --check   exit 1 if either file is out of date
"""

import os
import sys
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "common", "params.toml")
LEAN = os.path.join(ROOT, "lean", "Steadyhand", "Params.lean")
HEADER = os.path.join(ROOT, "common", "params.h")
NOTE = "GENERATED from common/params.toml by common/gen_params.py. Do not edit."


def load():
    with open(SOURCE, "rb") as f:
        params = tomllib.load(f)["param"]
    for p in params:
        if not isinstance(p["value"], int) or p["value"] < 0 or p["value"] > 0xFFFFFFFF:
            raise SystemExit(f"{p['name']}: value must be an integer in 0 .. 2^32-1")
    return params


def lean(params):
    out = ["/-!", "# Supervisor parameters", "", NOTE, "",
           "PROVISIONAL values, see the source file. All quantities are natural numbers.",
           "-/", "", "namespace Steadyhand.Params", ""]
    for p in params:
        out += [f"/-- {p['doc']} -/", f"def {p['name']} : Nat := {p['value']}", ""]
    out += ["end Steadyhand.Params", ""]
    return "\n".join(out)


def header(params):
    out = [f"// {NOTE}", "#pragma once", "", "#include <cstdint>", "",
           "namespace steadyhand::params {", ""]
    for p in params:
        out += [f"// {p['doc']}", f"inline constexpr std::uint32_t {p['name']} = {p['value']};", ""]
    out += ["}  // namespace steadyhand::params", ""]
    return "\n".join(out)


def main():
    params = load()
    wanted = {LEAN: lean(params), HEADER: header(params)}
    if "--check" in sys.argv:
        stale = [p for p, text in wanted.items()
                 if not os.path.exists(p) or open(p).read() != text]
        for p in stale:
            print("out of date:", os.path.relpath(p, ROOT))
        sys.exit(1 if stale else 0)
    for path, text in wanted.items():
        with open(path, "w") as f:
            f.write(text)
        print("wrote", os.path.relpath(path, ROOT))


if __name__ == "__main__":
    main()
