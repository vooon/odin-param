# SPDX-License-Identifier: Apache-2.0
"""Parameter definition files: check them, convert them, generate from them.

A definition file is YAML (as written) or JSON (as installed on the board)
in a superset of MAVLink's component metadata parameter format.
"""

import json
import re
import zlib

import yaml

__version__ = "0.1.0"

VERSION = 1  # of the definition file format
AUTOPILOT = 1
NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]{0,15}$")
STRING_MAX = 127  # a PARAM_EXT value is 128 bytes, one of them the terminator

# type -> (lowest, highest) for integers, None for the rest
INT_RANGE = {
    "Uint8": (0, 2**8 - 1),
    "Int8": (-(2**7), 2**7 - 1),
    "Uint16": (0, 2**16 - 1),
    "Int16": (-(2**15), 2**15 - 1),
    "Uint32": (0, 2**32 - 1),
    "Int32": (-(2**31), 2**31 - 1),
    "Uint64": (0, 2**64 - 1),
    "Int64": (-(2**63), 2**63 - 1),
}
TYPES = list(INT_RANGE) + ["Float", "Double", "String"]
# Types the classic parameter protocol cannot carry.
EXTENDED_ONLY = {"Uint64", "Int64", "Double", "String"}

FILE_KEYS = {"version", "component", "owner", "parameters"}
PARAM_KEYS = {
    "name", "type", "default", "shortDesc", "longDesc", "units",
    "decimalPlaces", "min", "max", "increment", "rebootRequired", "group",
    "category", "volatile", "readOnly", "values", "bitmask",
    "extended", "secret", "maxLength",
}
# Keys of ours that MAVLink's schema does not know.
OUR_PARAM_KEYS = {"extended", "secret", "maxLength"}
BOOL_KEYS = {"rebootRequired", "volatile", "readOnly", "extended", "secret"}
TEXT_KEYS = {"shortDesc", "longDesc", "units", "group", "category"}


class DefinitionError(Exception):
    """One or more problems in definition files."""

    def __init__(self, problems):
        super().__init__("\n".join(problems))
        self.problems = problems


def _is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def _is_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def is_extended(param):
    return param["type"] in EXTENDED_ONLY or bool(param.get("extended"))


def _check_value(param, value, what, problems, where):
    """Check one value (default, min, max, an option) against the type."""
    ptype = param["type"]
    if ptype == "String":
        if not isinstance(value, str):
            problems.append(f"{where}: {what} must be a string")
        elif len(value.encode()) > param.get("maxLength", STRING_MAX):
            problems.append(f"{where}: {what} is longer than maxLength")
        return
    if ptype in INT_RANGE:
        if not _is_int(value):
            problems.append(f"{where}: {what} must be an integer for {ptype}")
            return
        low, high = INT_RANGE[ptype]
        if not low <= value <= high:
            problems.append(f"{where}: {what} {value} does not fit {ptype}")
    elif not _is_number(value):
        problems.append(f"{where}: {what} must be a number")


def _check_param(param, problems, where):
    if not isinstance(param, dict):
        problems.append(f"{where}: a parameter must be a mapping")
        return
    name = param.get("name")
    if isinstance(name, str):
        where = f"{where} {name}"
    for key in sorted(set(param) - PARAM_KEYS):
        problems.append(f"{where}: unknown key '{key}'")
    for key in ("name", "type", "default"):
        if key not in param:
            problems.append(f"{where}: '{key}' is missing")
    if not isinstance(name, str) or not NAME_RE.match(name):
        problems.append(
            f"{where}: name must be 1 to 16 characters of A-Z, 0-9 and _, starting with a letter")
    ptype = param.get("type")
    if ptype not in TYPES:
        problems.append(f"{where}: type must be one of {', '.join(TYPES)}")
        return
    for key in BOOL_KEYS & set(param):
        if not isinstance(param[key], bool):
            problems.append(f"{where}: '{key}' must be true or false")
    for key in TEXT_KEYS & set(param):
        if not isinstance(param[key], str):
            problems.append(f"{where}: '{key}' must be a string")
    if ptype in EXTENDED_ONLY and param.get("extended") is False:
        problems.append(f"{where}: {ptype} needs the extended protocol, 'extended: false' cannot hold")
    if "maxLength" in param:
        if ptype != "String":
            problems.append(f"{where}: maxLength is for String only")
        elif not _is_int(param["maxLength"]) or not 1 <= param["maxLength"] <= STRING_MAX:
            problems.append(f"{where}: maxLength must be 1 to {STRING_MAX}")
            return
    if ptype == "String":
        for key in ("min", "max", "increment", "decimalPlaces", "values", "bitmask", "units"):
            if key in param:
                problems.append(f"{where}: '{key}' does not apply to String")
    elif ptype not in INT_RANGE:
        if "bitmask" in param:
            problems.append(f"{where}: bitmask needs an integer type")
    if "decimalPlaces" in param and (not _is_int(param["decimalPlaces"]) or param["decimalPlaces"] < 0):
        problems.append(f"{where}: decimalPlaces must be a non-negative integer")
    if "increment" in param and not _is_number(param["increment"]):
        problems.append(f"{where}: increment must be a number")

    if "default" in param:
        _check_value(param, param["default"], "default", problems, where)
    for key in ("min", "max"):
        if key in param and ptype != "String":
            _check_value(param, param[key], key, problems, where)
    low, high, default = param.get("min"), param.get("max"), param.get("default")
    if _is_number(low) and _is_number(high) and low > high:
        problems.append(f"{where}: min is above max")
    if _is_number(default):
        if _is_number(low) and default < low:
            problems.append(f"{where}: default is below min")
        if _is_number(high) and default > high:
            problems.append(f"{where}: default is above max")

    values = param.get("values")
    if values is not None and ptype != "String":
        if not isinstance(values, list) or not values:
            problems.append(f"{where}: values must be a non-empty list")
        else:
            seen = set()
            for item in values:
                if not isinstance(item, dict) or set(item) != {"value", "description"} \
                        or not isinstance(item["description"], str):
                    problems.append(f"{where}: each of values needs 'value' and 'description'")
                    continue
                _check_value(param, item["value"], "an option value", problems, where)
                if item["value"] in seen:
                    problems.append(f"{where}: option value {item['value']} is listed twice")
                seen.add(item["value"])
            if _is_number(default) and seen and default not in seen:
                problems.append(f"{where}: default is not one of values")
    bitmask = param.get("bitmask")
    if bitmask is not None and ptype in INT_RANGE:
        bits = INT_RANGE[ptype][1].bit_length()
        if not isinstance(bitmask, list) or not bitmask:
            problems.append(f"{where}: bitmask must be a non-empty list")
        else:
            allowed, seen = 0, set()
            for item in bitmask:
                if not isinstance(item, dict) or set(item) != {"index", "description"} \
                        or not _is_int(item["index"]) or not isinstance(item["description"], str):
                    problems.append(f"{where}: each of bitmask needs 'index' and 'description'")
                    continue
                if not 0 <= item["index"] < bits:
                    problems.append(f"{where}: bit {item['index']} does not fit {ptype}")
                    continue
                if item["index"] in seen:
                    problems.append(f"{where}: bit {item['index']} is listed twice")
                seen.add(item["index"])
                allowed |= 1 << item["index"]
            if _is_int(default) and default >= 0 and default & ~allowed:
                problems.append(f"{where}: default sets bits that bitmask does not define")
        if values is not None:
            problems.append(f"{where}: give values or bitmask, not both")


def check(doc, where="definition"):
    """Return the list of problems in one parsed definition file."""
    problems = []
    if not isinstance(doc, dict):
        return [f"{where}: the file must be a mapping"]
    for key in sorted(set(doc) - FILE_KEYS):
        problems.append(f"{where}: unknown key '{key}'")
    if doc.get("version") != VERSION:
        problems.append(f"{where}: version must be {VERSION}")
    component = doc.get("component", AUTOPILOT)
    if not _is_int(component) or not 1 <= component <= 255:
        problems.append(f"{where}: component must be 1 to 255")
    if "owner" in doc and not isinstance(doc["owner"], str):
        problems.append(f"{where}: owner must be a string")
    params = doc.get("parameters")
    if not isinstance(params, list):
        problems.append(f"{where}: 'parameters' must be a list")
        return problems
    seen = set()
    for param in params:
        _check_param(param, problems, where)
        name = param.get("name") if isinstance(param, dict) else None
        if name in seen:
            problems.append(f"{where} {name}: defined twice")
        seen.add(name)
    return problems


def load(path):
    """Read a definition file, YAML or JSON (JSON is a subset of YAML)."""
    with open(path, encoding="utf-8") as f:
        return yaml.safe_load(f)


def load_all(paths):
    """Read and check several files, also against each other.

    Returns the parsed documents; raises DefinitionError with every problem.
    """
    docs, problems, owners = [], [], {}
    for path in paths:
        try:
            doc = load(path)
        except (OSError, yaml.YAMLError) as e:
            problems.append(f"{path}: {e}")
            continue
        found = check(doc, str(path))
        problems += found
        if found:
            continue
        docs.append(doc)
        component = doc.get("component", AUTOPILOT)
        for param in doc["parameters"]:
            key = (component, param["name"])
            if key in owners:
                problems.append(
                    f"{path} {param['name']}: already defined in {owners[key]} for component {component}")
            owners[key] = path
    if problems:
        raise DefinitionError(problems)
    return docs


def to_json(doc):
    """The definition as installed on the board."""
    return json.dumps(doc, indent=2, ensure_ascii=False) + "\n"


def to_mavlink(docs, component=AUTOPILOT, with_extended=False):
    """Merge definitions into MAVLink's component metadata parameter file.

    Our own keys are removed. Parameters that need the extended protocol are
    left out unless asked for, since the upstream schema has no types for them.
    """
    out = []
    for doc in docs:
        if doc.get("component", AUTOPILOT) != component:
            continue
        for param in doc["parameters"]:
            if is_extended(param) and not with_extended:
                continue
            item = {k: v for k, v in param.items() if with_extended or k not in OUR_PARAM_KEYS}
            if with_extended and is_extended(param):
                item["extended"] = True
            out.append(item)
    out.sort(key=lambda p: p["name"])
    return json.dumps({"version": 1, "parameters": out}, indent=2, ensure_ascii=False) + "\n"


CXX_TYPE = {
    "Uint8": "std::uint8_t", "Int8": "std::int8_t",
    "Uint16": "std::uint16_t", "Int16": "std::int16_t",
    "Uint32": "std::uint32_t", "Int32": "std::int32_t",
    "Uint64": "std::uint64_t", "Int64": "std::int64_t",
    "Float": "float", "Double": "double", "String": "const char *",
}


def _cxx_literal(ptype, value):
    if ptype == "String":
        return json.dumps(value)  # JSON string escapes are valid in C++
    if ptype == "Float":
        return repr(float(value)) + "f"
    if ptype == "Double":
        return repr(float(value))
    if ptype == "Int64" and value == INT_RANGE["Int64"][0]:
        return "INT64_MIN"
    suffix = {"Uint32": "u", "Uint64": "ull", "Int64": "ll"}.get(ptype, "")
    return f"{value}{suffix}"


def schema_hash(doc):
    """A number both sides of a link can compare: names and types, in order."""
    text = "".join(f"{p['name']}:{p['type']};" for p in doc["parameters"])
    return zlib.crc32(text.encode()) & 0xFFFFFFFF


def to_header(doc, namespace="odin::params", source=""):
    """A C++ header with the table of one definition file.

    It needs nothing but <cstdint> and <cstddef>, so the firmware of the small
    core can use it too. The index of a parameter is its position in the file.
    """
    params = doc["parameters"]
    lines = [
        "// Generated by odin-param" + (f" from {source}" if source else "") + ". Do not edit.",
        "#pragma once",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        f"namespace {namespace} {{",
        "",
        "enum class Type : std::uint8_t {",
        "    " + ", ".join(TYPES) + ",",
        "};",
        "",
        "// One parameter: its place in the table, name, default and limits.",
        "// has_min/has_max tell whether min and max are set.",
        "template <typename T>",
        "struct Param {",
        "    std::uint16_t index;",
        "    const char *name;",
        "    T def;",
        "    T min;",
        "    T max;",
        "    bool has_min;",
        "    bool has_max;",
        "};",
        "",
    ]
    for index, param in enumerate(params):
        ptype = param["type"]
        ctype = CXX_TYPE[ptype]
        default = _cxx_literal(ptype, param["default"])
        if ptype == "String":
            low = high = "nullptr"
        else:
            low = _cxx_literal(ptype, param["min"]) if "min" in param else default
            high = _cxx_literal(ptype, param["max"]) if "max" in param else default
        has_min = "true" if "min" in param and ptype != "String" else "false"
        has_max = "true" if "max" in param and ptype != "String" else "false"
        if "shortDesc" in param:
            lines.append("// " + param["shortDesc"].replace("\n", " "))
        lines.append(
            f"inline constexpr Param<{ctype}> {param['name']}"
            f"{{{index}, \"{param['name']}\", {default}, {low}, {high}, {has_min}, {has_max}}};")
    lines += [
        "",
        "struct Entry {",
        "    const char *name;",
        "    Type type;",
        "};",
        "",
        f"inline constexpr std::size_t kCount = {len(params)};",
        f"inline constexpr std::uint8_t kComponent = {doc.get('component', AUTOPILOT)};",
        "// Changes when a name, a type or the order changes.",
        f"inline constexpr std::uint32_t kSchemaHash = 0x{schema_hash(doc):08x}u;",
        "",
    ]
    if params:
        lines.append("inline constexpr Entry kTable[kCount] = {")
        lines += [f"    {{\"{p['name']}\", Type::{p['type']}}}," for p in params]
        lines.append("};")
        lines.append("")
    lines += [f"}}  // namespace {namespace}", ""]
    return "\n".join(lines)


def _ucode_ident(text):
    return re.sub(r"[^A-Z0-9]+", "_", text.upper()).strip("_")


def to_ucode(doc, source=""):
    """A ucode module with the names of one definition file as constants.

    A script imports the names it uses; a name that is not defined fails at
    the import, before the script runs:

        import { WIFI_MODE, WIFI_MODE_STATION } from 'odin.params.wifi';

    Each parameter gives a constant holding its name. Each of its values
    gives NAME_DESCRIPTION holding the value, each bit of its bit mask
    NAME_DESCRIPTION holding the bit as a number.
    """
    lines = [
        "// Generated by odin-param" + (f" from {source}" if source else "") + ". Do not edit.",
        "",
    ]
    seen = {}
    problems = []

    def add(ident, literal, what):
        if ident in seen:
            problems.append(f"{what} and {seen[ident]} both give the constant {ident}")
            return
        seen[ident] = what
        lines.append(f"export const {ident} = {literal};")

    for param in doc["parameters"]:
        name = param["name"]
        if "shortDesc" in param:
            lines.append("// " + param["shortDesc"].replace("\n", " "))
        add(name, json.dumps(name), f"parameter {name}")
        for item in param.get("values", []):
            ident = _ucode_ident(item["description"])
            if not ident:
                problems.append(f"{name}: the value {item['value']} has no usable description")
                continue
            add(f"{name}_{ident}", json.dumps(item["value"]), f"value '{item['description']}' of {name}")
        for item in param.get("bitmask", []):
            ident = _ucode_ident(item["description"])
            if not ident:
                problems.append(f"{name}: bit {item['index']} has no usable description")
                continue
            add(f"{name}_{ident}", hex(1 << item["index"]), f"bit '{item['description']}' of {name}")
        lines.append("")
    if problems:
        raise DefinitionError(problems)
    return "\n".join(lines)
