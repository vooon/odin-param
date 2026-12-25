// SPDX-License-Identifier: Apache-2.0

#include "odin/param.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <json-c/json.h>

namespace odin::param {

namespace {

struct TypeInfo {
    const char *name;
    bool integer;
    double low, high;  // of an integer type
};

const TypeInfo kTypes[] = {
    {"Uint8", true, 0, 255.0},
    {"Int8", true, -128.0, 127.0},
    {"Uint16", true, 0, 65535.0},
    {"Int16", true, -32768.0, 32767.0},
    {"Uint32", true, 0, 4294967295.0},
    {"Int32", true, -2147483648.0, 2147483647.0},
    {"Uint64", true, 0, 0},
    {"Int64", true, 0, 0},
    {"Float", false, 0, 0},
    {"Double", false, 0, 0},
    {"String", false, 0, 0},
};

const TypeInfo &info(Type type) { return kTypes[static_cast<std::size_t>(type)]; }

struct JsonFree {
    void operator()(json_object *o) const { json_object_put(o); }
};
using Json = std::unique_ptr<json_object, JsonFree>;

Json parse(std::string_view text, std::string &problem)
{
    std::unique_ptr<json_tokener, void (*)(json_tokener *)> tok(json_tokener_new(), json_tokener_free);
    // The terminator is passed too: without it the tokener cannot tell that
    // a bare number has ended.
    const std::string copy(text);
    json_object *obj = json_tokener_parse_ex(tok.get(), copy.c_str(), static_cast<int>(copy.size() + 1));
    json_tokener_error err = json_tokener_get_error(tok.get());
    if (err != json_tokener_success || !obj) {
        if (obj)
            json_object_put(obj);
        problem = err == json_tokener_success ? "not a JSON value" : json_tokener_error_desc(err);
        return nullptr;
    }
    return Json(obj);
}

bool read_file(const std::string &path, std::string &text)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    text = ss.str();
    return !f.bad();
}

// A JSON value as an outside value. Numbers keep what JSON gave: an integer
// stays an integer. Booleans, null, arrays and objects are not values.
bool to_input(json_object *obj, Input &in)
{
    switch (json_object_get_type(obj)) {
    case json_type_int: {
        std::int64_t i = json_object_get_int64(obj);
        // json-c holds numbers above INT64_MAX as unsigned.
        if (i == std::numeric_limits<std::int64_t>::max()) {
            std::uint64_t u = json_object_get_uint64(obj);
            if (u > static_cast<std::uint64_t>(i)) {
                in = u;
                return true;
            }
        }
        in = i;
        return true;
    }
    case json_type_double:
        in = json_object_get_double(obj);
        return true;
    case json_type_string:
        in = std::string(json_object_get_string(obj), json_object_get_string_len(obj));
        return true;
    default:
        return false;
    }
}

template <typename T>
std::string shortest(T v)
{
    char buf[40];
    auto res = std::to_chars(buf, buf + sizeof buf, v);
    std::string s(buf, res.ptr);
    // "1e+20" and "10" are numbers in JSON too; only inf and nan are not.
    return s;
}

json_object *to_json_object(const Value &value)
{
    struct Visitor {
        json_object *operator()(std::int64_t v) const { return json_object_new_int64(v); }
        json_object *operator()(std::uint64_t v) const { return json_object_new_uint64(v); }
        json_object *operator()(float v) const
        {
            // The shortest text that reads back as the same float, not the
            // seventeen digits of the double next to it.
            return json_object_new_double_s(v, shortest(v).c_str());
        }
        json_object *operator()(double v) const { return json_object_new_double_s(v, shortest(v).c_str()); }
        json_object *operator()(const std::string &v) const
        {
            return json_object_new_string_len(v.data(), static_cast<int>(v.size()));
        }
    };
    return std::visit(Visitor{}, value);
}

std::optional<double> number_of(json_object *obj)
{
    json_type t = json_object_get_type(obj);
    if (t != json_type_int && t != json_type_double)
        return std::nullopt;
    return json_object_get_double(obj);
}

bool flag(json_object *param, const char *key)
{
    json_object *v = nullptr;
    return json_object_object_get_ex(param, key, &v) && json_object_get_boolean(v);
}

bool load_param(json_object *param, Definition &def, std::string &problem)
{
    json_object *v = nullptr;
    if (!json_object_is_type(param, json_type_object)) {
        problem = "a parameter is not an object";
        return false;
    }
    if (!json_object_object_get_ex(param, "name", &v) || !json_object_is_type(v, json_type_string)) {
        problem = "a parameter has no name";
        return false;
    }
    def.name = json_object_get_string(v);
    if (def.name.empty() || def.name.size() > 16) {
        problem = def.name + ": the name must be 1 to 16 characters";
        return false;
    }
    std::optional<Type> type;
    if (json_object_object_get_ex(param, "type", &v) && json_object_is_type(v, json_type_string))
        type = type_from_name(json_object_get_string(v));
    if (!type) {
        problem = def.name + ": unknown or missing type";
        return false;
    }
    def.type = *type;
    def.reboot_required = flag(param, "rebootRequired");
    def.read_only = flag(param, "readOnly");
    def.is_volatile = flag(param, "volatile");
    def.secret = flag(param, "secret");
    def.extended = flag(param, "extended") || def.type == Type::Uint64 || def.type == Type::Int64 ||
                   def.type == Type::Double || def.type == Type::String;
    if (json_object_object_get_ex(param, "maxLength", &v)) {
        std::int64_t n = json_object_get_int64(v);
        if (n < 1 || n > static_cast<std::int64_t>(kStringMax)) {
            problem = def.name + ": maxLength out of range";
            return false;
        }
        def.max_length = static_cast<std::size_t>(n);
    }
    if (json_object_object_get_ex(param, "min", &v))
        def.min = number_of(v);
    if (json_object_object_get_ex(param, "max", &v))
        def.max = number_of(v);
    if (json_object_object_get_ex(param, "values", &v) && json_object_is_type(v, json_type_array) &&
        info(def.type).integer) {
        for (std::size_t i = 0; i < json_object_array_length(v); i++) {
            json_object *value = nullptr;
            if (json_object_object_get_ex(json_object_array_get_idx(v, i), "value", &value))
                def.values.push_back(json_object_get_int64(value));
        }
    }
    if (json_object_object_get_ex(param, "bitmask", &v) && json_object_is_type(v, json_type_array) &&
        info(def.type).integer) {
        std::uint64_t bits = 0;
        for (std::size_t i = 0; i < json_object_array_length(v); i++) {
            json_object *index = nullptr;
            if (json_object_object_get_ex(json_object_array_get_idx(v, i), "index", &index)) {
                std::int64_t n = json_object_get_int64(index);
                if (n >= 0 && n < 64)
                    bits |= std::uint64_t{1} << n;
            }
        }
        def.bits = bits;
    }
    Input in;
    if (!json_object_object_get_ex(param, "default", &v) || !to_input(v, in)) {
        problem = def.name + ": no usable default";
        return false;
    }
    if (Error e = def.convert(in, def.def); e != Error::Ok) {
        problem = def.name + ": the default is refused: " + error_text(e);
        return false;
    }
    return true;
}

bool by_key(const Definition &a, const Definition &b)
{
    return a.component != b.component ? a.component < b.component : a.name < b.name;
}

bool write_all(int fd, const std::string &text)
{
    std::size_t done = 0;
    while (done < text.size()) {
        ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

void sync_dir_of(const std::string &path)
{
    std::size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}

}  // namespace

const char *type_name(Type type) { return info(type).name; }

std::optional<Type> type_from_name(std::string_view name)
{
    for (std::size_t i = 0; i < std::size(kTypes); i++)
        if (name == kTypes[i].name)
            return static_cast<Type>(i);
    return std::nullopt;
}

const char *error_text(Error error)
{
    switch (error) {
    case Error::Ok: return "ok";
    case Error::UnknownParam: return "unknown parameter";
    case Error::WrongType: return "wrong type of value";
    case Error::OutOfRange: return "value out of range";
    case Error::NotAllowed: return "value not allowed";
    case Error::TooLong: return "value too long";
    case Error::ReadOnly: return "parameter is read-only";
    }
    return "?";
}

Error Definition::convert(const Input &in, Value &out) const
{
    if (type == Type::String) {
        const std::string *s = std::get_if<std::string>(&in);
        if (!s)
            return Error::WrongType;
        if (s->size() > max_length)
            return Error::TooLong;
        if (s->find('\0') != std::string::npos)
            return Error::NotAllowed;
        out = *s;
        return Error::Ok;
    }
    if (std::holds_alternative<std::string>(in))
        return Error::WrongType;

    if (!info(type).integer) {
        double d = std::visit(
            [](const auto &v) -> double {
                if constexpr (std::is_same_v<std::decay_t<decltype(v)>, std::string>)
                    return 0;
                else
                    return static_cast<double>(v);
            },
            in);
        if (!std::isfinite(d))
            return Error::OutOfRange;
        if (type == Type::Float && std::fabs(d) > std::numeric_limits<float>::max())
            return Error::OutOfRange;
        if ((min && d < *min) || (max && d > *max))
            return Error::OutOfRange;
        if (type == Type::Float)
            out = static_cast<float>(d);
        else
            out = d;
        return Error::Ok;
    }

    // An integer type. A double is accepted when it is a whole number, since
    // some senders know only one kind of number.
    bool negative = false;
    std::uint64_t magnitude = 0;
    if (const std::int64_t *i = std::get_if<std::int64_t>(&in)) {
        negative = *i < 0;
        magnitude = negative ? ~static_cast<std::uint64_t>(*i) + 1 : static_cast<std::uint64_t>(*i);
    } else if (const std::uint64_t *u = std::get_if<std::uint64_t>(&in)) {
        magnitude = *u;
    } else {
        double d = std::get<double>(in);
        if (!std::isfinite(d) || d != std::trunc(d))
            return Error::WrongType;
        if (std::fabs(d) >= 18446744073709551616.0)
            return Error::OutOfRange;
        negative = d < 0;
        magnitude = static_cast<std::uint64_t>(std::fabs(d));
    }

    if (type == Type::Uint64) {
        if (negative && magnitude)
            return Error::OutOfRange;
    } else if (type == Type::Int64) {
        const std::uint64_t limit = std::uint64_t{1} << 63;
        if (negative ? magnitude > limit : magnitude >= limit)
            return Error::OutOfRange;
    } else {
        double d = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
        if (d < info(type).low || d > info(type).high)
            return Error::OutOfRange;
    }
    double as_double = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
    if ((min && as_double < *min) || (max && as_double > *max))
        return Error::OutOfRange;

    if (type == Type::Uint64) {
        if (bits && (magnitude & ~*bits))
            return Error::NotAllowed;
        if (!values.empty() &&
            (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
             std::find(values.begin(), values.end(), static_cast<std::int64_t>(magnitude)) == values.end()))
            return Error::NotAllowed;
        out = magnitude;
        return Error::Ok;
    }
    std::int64_t i = negative ? static_cast<std::int64_t>(~magnitude + 1) : static_cast<std::int64_t>(magnitude);
    if (bits && (i < 0 || (static_cast<std::uint64_t>(i) & ~*bits)))
        return Error::NotAllowed;
    if (!values.empty() && std::find(values.begin(), values.end(), i) == values.end())
        return Error::NotAllowed;
    out = i;
    return Error::Ok;
}

std::string to_json(const Value &value)
{
    Json obj(to_json_object(value));
    return json_object_to_json_string_ext(obj.get(), JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
}

bool Schema::load_text(std::string_view json, const std::string &where, std::vector<std::string> &problems)
{
    std::string problem;
    Json doc = parse(json, problem);
    if (!doc || !json_object_is_type(doc.get(), json_type_object)) {
        problems.push_back(where + ": " + (doc ? "not an object" : problem));
        return false;
    }
    json_object *v = nullptr;
    if (!json_object_object_get_ex(doc.get(), "version", &v) || json_object_get_int(v) != 1) {
        problems.push_back(where + ": version must be 1");
        return false;
    }
    std::int64_t component = kAutopilot;
    if (json_object_object_get_ex(doc.get(), "component", &v))
        component = json_object_get_int64(v);
    if (component < 1 || component > 255) {
        problems.push_back(where + ": component must be 1 to 255");
        return false;
    }
    std::string owner;
    if (json_object_object_get_ex(doc.get(), "owner", &v) && json_object_is_type(v, json_type_string))
        owner = json_object_get_string(v);
    json_object *params = nullptr;
    if (!json_object_object_get_ex(doc.get(), "parameters", &params) ||
        !json_object_is_type(params, json_type_array)) {
        problems.push_back(where + ": no parameters");
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < json_object_array_length(params); i++) {
        Definition def;
        def.component = static_cast<std::uint8_t>(component);
        def.owner = owner;
        if (!load_param(json_object_array_get_idx(params, i), def, problem)) {
            problems.push_back(where + ": " + problem);
            ok = false;
            continue;
        }
        auto pos = std::lower_bound(defs_.begin(), defs_.end(), def, by_key);
        if (pos != defs_.end() && pos->component == def.component && pos->name == def.name) {
            problems.push_back(where + ": " + def.name + " is already defined by " +
                               (pos->owner.empty() ? "another file" : pos->owner));
            ok = false;
            continue;
        }
        defs_.insert(pos, std::move(def));
    }
    return ok;
}

bool Schema::load_file(const std::string &path, std::vector<std::string> &problems)
{
    std::string text;
    if (!read_file(path, text)) {
        problems.push_back(path + ": cannot read");
        return false;
    }
    return load_text(text, path, problems);
}

bool Schema::load_dir(const std::string &dir, std::vector<std::string> &problems)
{
    DIR *d = ::opendir(dir.c_str());
    if (!d) {
        problems.push_back(dir + ": " + std::strerror(errno));
        return false;
    }
    std::vector<std::string> names;
    while (dirent *e = ::readdir(d)) {
        std::string_view name = e->d_name;
        if (name.size() > 5 && name.substr(name.size() - 5) == ".json" && name[0] != '.')
            names.emplace_back(name);
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    bool ok = true;
    for (const std::string &name : names)
        ok = load_file(dir + "/" + name, problems) && ok;
    return ok;
}

const Definition *Schema::find(std::string_view name, std::uint8_t component) const
{
    auto pos = std::lower_bound(defs_.begin(), defs_.end(), name, [component](const Definition &d, std::string_view n) {
        return d.component != component ? d.component < component : std::string_view(d.name) < n;
    });
    if (pos == defs_.end() || pos->component != component || pos->name != name)
        return nullptr;
    return &*pos;
}

bool Store::load(const std::string &path, std::vector<std::string> &problems)
{
    values_.clear();
    kept_.clear();

    Json doc;
    bool any_file = false;
    for (const std::string &candidate : {path, path + ".bak"}) {
        if (::access(candidate.c_str(), F_OK) != 0)
            continue;
        any_file = true;
        std::string text, problem;
        if (!read_file(candidate, text)) {
            problems.push_back(candidate + ": cannot read");
            continue;
        }
        doc = parse(text, problem);
        json_object *v = nullptr;
        if (doc && json_object_is_type(doc.get(), json_type_object) &&
            json_object_object_get_ex(doc.get(), "version", &v) && json_object_get_int(v) == 1)
            break;
        problems.push_back(candidate + ": " + (doc ? "not a version 1 store" : problem));
        doc.reset();
    }
    if (!doc)
        return !any_file;  // nothing stored yet is fine

    json_object *components = nullptr;
    if (!json_object_object_get_ex(doc.get(), "components", &components) ||
        !json_object_is_type(components, json_type_object))
        return true;
    json_object_object_foreach(components, comp_key, comp_values)
    {
        char *end = nullptr;
        long comp = std::strtol(comp_key, &end, 10);
        if (*end || comp < 1 || comp > 255 || !json_object_is_type(comp_values, json_type_object)) {
            problems.push_back(std::string("component '") + comp_key + "' ignored");
            continue;
        }
        json_object_object_foreach(comp_values, name, raw)
        {
            Key key{static_cast<std::uint8_t>(comp), name};
            const Definition *def = schema_.find(name, key.first);
            Input in;
            Value value;
            Error e = Error::UnknownParam;
            if (def)
                e = to_input(raw, in) ? def->convert(in, value) : Error::WrongType;
            if (e == Error::Ok) {
                if (value != def->def)
                    values_[key] = std::move(value);
                continue;
            }
            if (def)
                problems.push_back(std::string(name) + ": stored value not used: " + error_text(e));
            kept_[key] = json_object_to_json_string_ext(raw, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        }
    }
    return true;
}

bool Store::save(const std::string &path, std::string &problem) const
{
    Json doc(json_object_new_object());
    json_object_object_add(doc.get(), "version", json_object_new_int(1));
    json_object *components = json_object_new_object();
    json_object_object_add(doc.get(), "components", components);

    // Both maps are ordered by component and name; merge them in that order.
    auto value = values_.begin();
    auto kept = kept_.begin();
    json_object *current = nullptr;
    int current_comp = -1;
    while (value != values_.end() || kept != kept_.end()) {
        // A kept entry can share its key with a set value only if the value
        // was set after the load; the set value wins.
        bool take_value = kept == kept_.end() || (value != values_.end() && value->first <= kept->first);
        const Key &key = take_value ? value->first : kept->first;
        if (key.first != current_comp) {
            current_comp = key.first;
            current = json_object_new_object();
            json_object_object_add(components, std::to_string(current_comp).c_str(), current);
        }
        if (take_value) {
            if (kept != kept_.end() && kept->first == key)
                ++kept;
            json_object_object_add(current, value->first.second.c_str(), to_json_object(value->second));
            ++value;
        } else {
            std::string ignored;
            Json raw = parse(kept->second, ignored);
            if (raw)
                json_object_object_add(current, kept->first.second.c_str(), raw.release());
            ++kept;
        }
    }

    std::string text = json_object_to_json_string_ext(
        doc.get(), JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_SPACED | JSON_C_TO_STRING_NOSLASHESCAPE);
    text += '\n';

    const std::string tmp = path + ".tmp";
    const std::string bak = path + ".bak";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        problem = tmp + ": " + std::strerror(errno);
        return false;
    }
    bool ok = write_all(fd, text) && ::fsync(fd) == 0;
    int saved = errno;
    ok = ::close(fd) == 0 && ok;
    if (!ok) {
        problem = tmp + ": " + std::strerror(saved);
        ::unlink(tmp.c_str());
        return false;
    }
    // The file in place becomes the backup without ever being absent.
    ::unlink(bak.c_str());
    if (::link(path.c_str(), bak.c_str()) != 0 && errno != ENOENT) {
        // A file system without hard links: go on without a backup.
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        problem = path + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    sync_dir_of(path);
    return true;
}

std::optional<Value> Store::get(std::string_view name, std::uint8_t component) const
{
    const Definition *def = schema_.find(name, component);
    if (!def)
        return std::nullopt;
    auto pos = values_.find(Key{component, std::string(name)});
    return pos != values_.end() ? pos->second : def->def;
}

bool Store::is_default(std::string_view name, std::uint8_t component) const
{
    return values_.find(Key{component, std::string(name)}) == values_.end();
}

Error Store::set(std::string_view name, const Input &in, std::uint8_t component, bool *changed)
{
    if (changed)
        *changed = false;
    const Definition *def = schema_.find(name, component);
    if (!def)
        return Error::UnknownParam;
    if (def->read_only)
        return Error::ReadOnly;
    Value value;
    if (Error e = def->convert(in, value); e != Error::Ok)
        return e;
    Key key{component, std::string(name)};
    auto pos = values_.find(key);
    const Value &before = pos != values_.end() ? pos->second : def->def;
    bool differs = before != value;
    if (value == def->def) {
        if (pos != values_.end())
            values_.erase(pos);
    } else {
        values_[key] = std::move(value);
    }
    // A set value replaces whatever was kept unused under this name.
    kept_.erase(key);
    if (changed)
        *changed = differs;
    return Error::Ok;
}

Error Store::reset(std::string_view name, std::uint8_t component, bool *changed)
{
    if (changed)
        *changed = false;
    const Definition *def = schema_.find(name, component);
    if (!def)
        return Error::UnknownParam;
    Key key{component, std::string(name)};
    kept_.erase(key);
    if (values_.erase(key) && changed)
        *changed = true;
    return Error::Ok;
}

}  // namespace odin::param
