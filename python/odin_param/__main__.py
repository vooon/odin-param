# SPDX-License-Identifier: Apache-2.0
"""Command line: odin-param check|compile|mavlink|header|ucode."""

import argparse
import sys

from . import AUTOPILOT, DefinitionError, __version__, load_all, to_header, to_json, to_mavlink, to_ucode


def _write(path, text):
    if path in (None, "-"):
        sys.stdout.write(text)
    else:
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="odin-param", description=__doc__)
    ap.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("check", help="check definition files, also against each other")
    p.add_argument("files", nargs="+")

    p = sub.add_parser("compile", help="one definition file to the JSON installed on the board")
    p.add_argument("file")
    p.add_argument("-o", "--output")

    p = sub.add_parser("mavlink", help="merge definitions into MAVLink's parameter metadata file")
    p.add_argument("files", nargs="+")
    p.add_argument("-o", "--output")
    p.add_argument("-c", "--component", type=int, default=AUTOPILOT)
    p.add_argument("--with-extended", action="store_true",
                   help="keep the parameters and keys the upstream schema does not know yet")

    p = sub.add_parser("header", help="one definition file to a C++ header")
    p.add_argument("file")
    p.add_argument("-o", "--output")
    p.add_argument("-n", "--namespace", default="odin::params")

    p = sub.add_parser("ucode", help="one definition file to a ucode module of constants")
    p.add_argument("file")
    p.add_argument("-o", "--output")

    args = ap.parse_args(argv)
    try:
        if args.cmd == "check":
            docs = load_all(args.files)
            count = sum(len(d["parameters"]) for d in docs)
            print(f"{len(docs)} file(s), {count} parameter(s): no problems")
        elif args.cmd == "compile":
            _write(args.output, to_json(load_all([args.file])[0]))
        elif args.cmd == "mavlink":
            _write(args.output, to_mavlink(load_all(args.files), args.component, args.with_extended))
        elif args.cmd == "header":
            _write(args.output, to_header(load_all([args.file])[0], args.namespace, args.file))
        elif args.cmd == "ucode":
            _write(args.output, to_ucode(load_all([args.file])[0], args.file))
    except DefinitionError as e:
        for problem in e.problems:
            print(problem, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
