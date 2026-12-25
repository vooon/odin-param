# odin-param

The parameter store of [Odin](https://odin-fc.dev): one way to configure
everything on the flight controller, the flight code and the services of the
operating system alike, with every option reachable as a MAVLink parameter.

- Each parameter is **defined once**, in a YAML definition file that lives
  next to the code using it.
- The definition format is a **superset of MAVLink's component metadata
  parameter format** (`component_metadata/parameter.schema.json`), so the
  file a ground station loads is a merge of the definitions.
- On the board the definitions are JSON in `/usr/share/odin/params.d/`.
- One service, `odin-paramd`, owns the stored values and is the only writer.
  Everything else asks it over ubus.

## What is here

| Path | What |
| --- | --- |
| `python/odin_param/` | The `odin-param` tool: checks definition files and generates from them |
| `schema/definition.schema.json` | JSON Schema of a definition file, for editors |
| `include/`, `src/` | `libodin-param`, the C++ library: definitions, checks, the store file |
| `service/` | `odin-paramd`, the ubus service |
| `ucode/odin/param.uc` | `odin.param`, the ucode client of the service |
| `ucode/param` | `param`, the command-line client (a ucode script) |
| `examples/wifi.yaml` | An example definition file: an access point of its own and two networks to join |
| `tests/` | Tests of the tool, the library and the running service |


## Definition files

```yaml
version: 1
owner: odin-wifi          # the service or firmware part that uses them
component: 1              # MAVLink component, 1 (the autopilot) if left out
parameters:
  - name: WIFI_MODE       # at most 16 characters: A-Z, 0-9, _
    type: Uint8
    default: 0
    shortDesc: Wi-Fi mode
    group: WiFi
    values:
      - {value: 0, description: "Off"}
      - {value: 1, description: Access point}
  - name: WIFI_PASS
    type: String
    default: ""
    maxLength: 63
    secret: true
```

Fields as in MAVLink's schema: `name`, `type`, `default`, `shortDesc`,
`longDesc`, `units`, `decimalPlaces`, `min`, `max`, `increment`,
`rebootRequired`, `group`, `category`, `volatile`, `readOnly`, `values`,
`bitmask`.

What we add:

| Addition | Meaning |
| --- | --- |
| types `Uint64`, `Int64`, `Double`, `String` | Need MAVLink's extended parameter protocol (`PARAM_EXT_*`) |
| `extended` | Served over the extended protocol. Implied by the four types above |
| `secret` | A sensitive value. Interfaces hide it by default; it stays readable on request |
| `maxLength` | Longest value of a `String`, in bytes, at most 127 |
| `component`, `owner` (per file) | The MAVLink component and who uses the parameters |

The types and the `extended` and `secret` fields are proposed upstream in
[mavlink/mavlink#2731](https://github.com/mavlink/mavlink/issues/2731).

Names follow the habit of PX4 and ArduPilot: a short subsystem prefix, then
the setting (`WIFI_MODE`, `USB_MODE`, `VID_BITRATE`).

## The tool

Needs Python 3.14 or newer and [uv](https://docs.astral.sh/uv/). From a
checkout, `uv run odin-param ...` sets up the environment and runs the tool.

```sh
odin-param check a.yaml b.yaml          # each file, and the files against each other
odin-param compile a.yaml -o a.json     # the JSON for /usr/share/odin/params.d/
odin-param mavlink *.yaml -o parameter.json   # the file for a ground station
odin-param header a.yaml -o params.hpp  # a C++ header with the table
odin-param ucode a.yaml -o a.uc         # a ucode module with the names as constants
```

`mavlink` leaves out our own keys and the parameters that need the extended
protocol, since the upstream schema cannot describe them yet;
`--with-extended` keeps both.

The header needs only `<cstdint>` and `<cstddef>`, so firmware without an
operating system can include it. It holds one typed constant per parameter
(index, name, default, limits), the table of names and types, and
`kSchemaHash`, which changes when a name, a type or the order changes.

## The library

```cpp
#include <odin/param.hpp>
using namespace odin::param;

Schema schema;
std::vector<std::string> problems;
schema.load_dir("/usr/share/odin/params.d", problems);

const Definition *def = schema.find("WIFI_CHAN");
Value value;
Error e = def->convert(Input{std::int64_t{44}}, value);   // checks type, range, options
```

`Store` holds the values that differ from the defaults and reads and writes
the store file; only the service should use it.

## The service

`odin-paramd [-d definitions-dir] [-f store-file] [-s ubus-socket]`, by
default `/usr/share/odin/params.d` and `/data/odin/params.json`.

ubus object `odin.param`:

| Method | Arguments | Does |
| --- | --- | --- |
| `list` | `component`, `reveal` | All parameters with type, value and marks |
| `get` | `name`, `component`, `reveal` | One parameter |
| `set` | `name`, `value`, `component` | Checks, stores, announces. Answers `changed` and `reboot_required` |
| `reset` | `name`, `component` | Back to the default |

`component` is 1 if left out. The value of a secret parameter is left out of
answers and events unless `reveal` is true. A refused call answers with
`error` and a ubus status (not found, invalid argument, permission denied).

Every change is announced as the ubus event `odin.param.<NAME>`:

```sh
ubus listen 'odin.param.WIFI_*'    # one subsystem
ubus listen 'odin.param.*'         # everything
```

Known limit: the `ubus` command line prints doubles with six decimals; the
value on the bus is exact.

## From ucode

Start-up scripts and services written in ucode use the module `odin.param`.
It is a thin client of the service on ubus: it loads no library and keeps no
copy of the definitions, so it adds no memory to a script beyond the file
itself.

```js
import * as param from 'odin.param';

let mode = param.get('WIFI_MODE');           // the value, null if unknown
let chan = param.get('WIFI_AP_CHAN', 36);    // with a fallback
let wifi = param.group('WIFI_');             // { MODE: 1, AP_SSID: 'odin', ... }

param.set('WIFI_MODE', 2) || warn(param.error(), '\n');
param.reset('WIFI_MODE');

// In a program that runs uloop: called on every change that matches.
param.listen('WIFI_*', (name, value, info) => { ... });
```

| Function | Gives |
| --- | --- |
| `get(name, fallback, component)` | The value, or the fallback |
| `info(name, component)` | Everything the service tells: type, value, marks |
| `get_all(prefix, component)` | Object of name and value |
| `group(prefix, component)` | The same with the prefix taken off the names |
| `set(name, value, component)`, `reset(name, component)` | True on success |
| `listen(pattern, cb)` | A listener; `cb(name, value, info)` per change |
| `wait(seconds)` | True once the service is on the bus |
| `connect(socket or connection)` | Use another ubus socket or an existing connection |
| `error()` | The reason of the last failure |

To keep a script from using a name that is not defined, generate a module
of constants from the definition file (`odin-param ucode`) and import the
names from it:

```js
import { WIFI_MODE, WIFI_MODE_STATION } from 'odin.params.wifi';

if (param.get(WIFI_MODE) == WIFI_MODE_STATION) { ... }
```

Each parameter gives a constant holding its name; each of its `values` and
each bit of its `bitmask` gives `NAME_DESCRIPTION` holding the number. ucode
resolves imports before it runs anything, so a misspelt or removed name
stops the script at once with "does not export". The generator refuses a
definition file where two constants would get the same name.

A script gets the value of a secret parameter like any other, also in
`listen`: it needs the passphrase to do its work. It must not print it.

## The store file

```json
{
  "version": 1,
  "components": {
    "1": {
      "WIFI_MODE": 2,
      "WIFI_SSID": "my net"
    }
  }
}
```

- Only values that differ from the default are stored. A value set back to
  its default is removed.
- Types come from the definitions.
- A value without a definition, or one its definition no longer accepts, is
  not used but is kept and written back, so going back to an older firmware
  finds it again.
- Writing: a temporary file, sync, the file in place becomes `.bak`, rename.
  If the file cannot be parsed, the backup is read.

## From the command line

`param` is for the console and for shell scripts; it talks to the service
like everything else.

```sh
param                      # what is not at its default
param list WIFI_           # all parameters with this prefix
param get WIFI_AP_CHAN     # the value alone
param set WIFI_AP_CHAN 11  # checked by the service; status 1 if refused
param reset WIFI_AP_CHAN WIFI_AP_SSID
```

`list` prints `(secret)` in place of a secret value unless `-s` is given;
`get` of one name prints it. `-c N` picks another component.

## Building

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

Needs a C++26 compiler (GCC 16) and json-c. `-DODIN_PARAM_SERVICE=ON` builds
`odin-paramd` and needs libubox and libubus.

The tests are three: the library, the Python tool (run through uv), and a
session with the running service (`tests/e2e.sh`), which is added when the
service is built and `ubusd` and `ubus` are installed. That session also
runs the tests of the ucode client and of `param` if `ucode` is installed.

CI (`.github/workflows/ci.yml`) runs all of it on Fedora 45, whose GCC 16.2
is the compiler the project is built with, with warnings as errors.

## Releasing

The version is kept in `pyproject.toml`, `python/odin_param/__init__.py`,
`CMakeLists.txt` and `uv.lock`; bump2version changes all four, commits and
tags `v<version>`:

```sh
uv run bump2version patch    # or minor, major
git push --follow-tags
```

Sizes on aarch64 with musl, `-Os`, stripped: the library 49 kB of code, the
service 19 kB. The resident memory of the running service is not measured
yet.

## Licence

Apache-2.0, see `LICENSE`.
