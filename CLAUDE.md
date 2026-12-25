# CLAUDE.md

Guidance for Claude Code in this repository. `README.md` describes what the
parts are and how to build and test them.

## Rules

- C++ is C++26, with no cap. Everything is built with our own GCC 16.2, the
  firmware that includes the generated header as well, so use what the
  language offers. Do not hold the library or generated code to an older
  standard for the sake of some other compiler.
- RAM is the scarce resource on the board, storage is not. The library is
  loaded into several processes: keep what it holds in memory small (it
  does not keep the descriptions of the definitions, for example), and give
  the sizes in a pull request that adds to it.
- The definition format stays a superset of MAVLink's
  `component_metadata/parameter.schema.json`: same field names, additions
  only where upstream has nothing. `python/odin_param` and
  `schema/definition.schema.json` state the format twice; change both.
- Only `odin-paramd` writes the store file.
- The ucode side is a client of the service (`ucode/odin/param.uc`), not a
  binding of the library: a script should not load the library and the
  definitions into its own memory.
- Tooling is Python, 3.14 or newer, managed with uv (`uv run ...`, the lock
  file is committed); no other language for generators here.
- Releases are made with bump2version (`.bumpversion.cfg`); do not edit the
  version by hand.
- `tests/data/wifi.json` and `tests/data/wifi_params.uc` are generated from
  `tests/data/wifi.yaml`; a test fails if one is stale.
- Changes go through pull requests, not direct pushes to `main`.
