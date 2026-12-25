// SPDX-License-Identifier: Apache-2.0
//
// odin-param: parameter definitions and the store of their values.
//
// A Schema holds the definitions read from the JSON files of a directory.
// A Store holds the values that differ from the defaults and keeps them in
// one JSON file. Only one process, the parameter service, writes that file;
// other processes use the Schema for definitions and checks and ask the
// service for values.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace odin::param {

inline constexpr std::uint8_t kAutopilot = 1;
// A PARAM_EXT value is 128 bytes, one of them the terminator.
inline constexpr std::size_t kStringMax = 127;

enum class Type : std::uint8_t {
    Uint8, Int8, Uint16, Int16, Uint32, Int32, Uint64, Int64, Float, Double, String,
};

const char *type_name(Type type);
std::optional<Type> type_from_name(std::string_view name);

// A value in the form its type calls for: the integers of up to 32 bits and
// Int64 as std::int64_t, Uint64 as std::uint64_t, Float as float, Double as
// double, String as std::string.
using Value = std::variant<std::int64_t, std::uint64_t, float, double, std::string>;

// A value as it arrives from outside (JSON, ubus, a command line), before it
// is checked against a definition.
using Input = std::variant<std::int64_t, std::uint64_t, double, std::string>;

enum class Error {
    Ok,
    UnknownParam,
    WrongType,       // a string for a number, a fraction for an integer, ...
    OutOfRange,      // outside the type or outside min and max
    NotAllowed,      // not one of the listed values, or a bit that is not defined
    TooLong,         // a string above maxLength
    ReadOnly,
};

const char *error_text(Error error);

struct Definition {
    std::string name;
    std::string owner;
    Type type = Type::Int32;
    std::uint8_t component = kAutopilot;
    Value def;
    std::optional<double> min;
    std::optional<double> max;
    std::vector<std::int64_t> values;   // allowed values, if the definition lists them
    std::optional<std::uint64_t> bits;  // allowed bits, if the definition has a bit mask
    std::size_t max_length = kStringMax;
    bool reboot_required = false;
    bool read_only = false;
    bool is_volatile = false;
    bool secret = false;    // interfaces hide the value unless asked to show it
    bool extended = false;  // needs the extended parameter protocol

    // Check an outside value and bring it into the form of this type.
    Error convert(const Input &in, Value &out) const;
};

// Text of a value as a JSON value (strings quoted and escaped).
std::string to_json(const Value &value);

class Schema {
public:
    // Read every *.json of a directory, in name order. Returns false if the
    // directory cannot be read or a file is not a valid definition; problems
    // are appended to `problems`, the other files are still loaded.
    bool load_dir(const std::string &dir, std::vector<std::string> &problems);
    bool load_file(const std::string &path, std::vector<std::string> &problems);
    // The same from text; `where` names the source in problems.
    bool load_text(std::string_view json, const std::string &where, std::vector<std::string> &problems);

    const Definition *find(std::string_view name, std::uint8_t component = kAutopilot) const;
    // All definitions, ordered by component and name.
    const std::vector<Definition> &all() const { return defs_; }

private:
    std::vector<Definition> defs_;
};

class Store {
public:
    explicit Store(const Schema &schema) : schema_(schema) {}

    // Read the values. A missing file is an empty store and not an error. If
    // the file cannot be parsed, the backup next to it (".bak") is tried.
    // Values without a definition, or that their definition no longer
    // accepts, are kept as they are and written back on save.
    bool load(const std::string &path, std::vector<std::string> &problems);
    // Write the values: temporary file, sync, the old file becomes the
    // backup, rename. Returns false and leaves the old file on failure.
    bool save(const std::string &path, std::string &problem) const;

    // The value in force: the stored one or the default.
    std::optional<Value> get(std::string_view name, std::uint8_t component = kAutopilot) const;
    bool is_default(std::string_view name, std::uint8_t component = kAutopilot) const;
    // Check and set. Setting the default value removes the stored entry.
    // `changed` tells whether the value in force is now different.
    Error set(std::string_view name, const Input &value, std::uint8_t component = kAutopilot,
              bool *changed = nullptr);
    // Back to the default.
    Error reset(std::string_view name, std::uint8_t component = kAutopilot, bool *changed = nullptr);

    const Schema &schema() const { return schema_; }

private:
    using Key = std::pair<std::uint8_t, std::string>;

    const Schema &schema_;
    std::map<Key, Value> values_;       // known and valid, different from the default
    std::map<Key, std::string> kept_;   // JSON text of what we hold but do not use
};

}  // namespace odin::param
