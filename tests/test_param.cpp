// SPDX-License-Identifier: Apache-2.0
// Tests of the library. Argument: the directory with the test definitions.

#include "odin/param.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include <unistd.h>

using namespace odin::param;

static int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static std::string slurp(const std::string &path)
{
    std::ifstream f(path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void spit(const std::string &path, const std::string &text)
{
    std::ofstream f(path);
    f << text;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    std::vector<std::string> problems;

    Schema schema;
    CHECK(schema.load_dir(argv[1], problems));
    CHECK(problems.empty());
    CHECK(schema.all().size() == 6);

    const Definition *mode = schema.find("WIFI_MODE");
    const Definition *chan = schema.find("WIFI_CHAN");
    const Definition *power = schema.find("WIFI_TXPWR");
    const Definition *opts = schema.find("WIFI_OPTS");
    const Definition *ssid = schema.find("WIFI_SSID");
    const Definition *pass = schema.find("WIFI_PASS");
    CHECK(mode && chan && power && opts && ssid && pass);
    CHECK(!schema.find("WIFI_MODE", 2));
    CHECK(!schema.find("NOPE"));
    if (failures)
        return 1;

    CHECK(mode->type == Type::Uint8 && !mode->extended && !mode->secret);
    CHECK(mode->owner == "odin-wifi");
    CHECK(power->type == Type::Float && std::get<float>(power->def) == 10.0f);
    CHECK(ssid->type == Type::String && ssid->extended && ssid->max_length == 32);
    CHECK(pass->secret && pass->extended);

    // Conversion and checks.
    Value v;
    CHECK(mode->convert(Input{std::int64_t{2}}, v) == Error::Ok && std::get<std::int64_t>(v) == 2);
    CHECK(mode->convert(Input{2.0}, v) == Error::Ok);
    CHECK(mode->convert(Input{2.5}, v) == Error::WrongType);
    CHECK(mode->convert(Input{std::string("2")}, v) == Error::WrongType);
    CHECK(mode->convert(Input{std::int64_t{3}}, v) == Error::NotAllowed);
    CHECK(mode->convert(Input{std::int64_t{300}}, v) == Error::OutOfRange);
    CHECK(mode->convert(Input{std::int64_t{-1}}, v) == Error::OutOfRange);
    CHECK(chan->convert(Input{std::int64_t{0}}, v) == Error::OutOfRange);
    CHECK(chan->convert(Input{std::int64_t{177}}, v) == Error::Ok);
    CHECK(chan->convert(Input{std::int64_t{178}}, v) == Error::OutOfRange);
    CHECK(power->convert(Input{std::int64_t{5}}, v) == Error::Ok && std::get<float>(v) == 5.0f);
    CHECK(power->convert(Input{20.5}, v) == Error::OutOfRange);
    CHECK(opts->convert(Input{std::int64_t{3}}, v) == Error::Ok);
    CHECK(opts->convert(Input{std::int64_t{4}}, v) == Error::NotAllowed);
    CHECK(ssid->convert(Input{std::string(32, 'x')}, v) == Error::Ok);
    CHECK(ssid->convert(Input{std::string(33, 'x')}, v) == Error::TooLong);
    CHECK(ssid->convert(Input{std::int64_t{1}}, v) == Error::WrongType);

    CHECK(to_json(Value{0.1f}) == "0.1");
    CHECK(to_json(Value{std::string("a\"b")}) == "\"a\\\"b\"");
    CHECK(to_json(Value{std::uint64_t{18446744073709551615ull}}) == "18446744073709551615");

    // 64-bit and double types, and a second component.
    Schema wide;
    const char *wide_json = R"({"version": 1, "component": 191, "owner": "test", "parameters": [
        {"name": "T_U64", "type": "Uint64", "default": 18446744073709551615},
        {"name": "T_I64", "type": "Int64", "default": -9223372036854775808},
        {"name": "T_DBL", "type": "Double", "default": 0.1, "min": -1, "max": 1},
        {"name": "T_RO", "type": "Int32", "default": 7, "readOnly": true}]})";
    CHECK(wide.load_text(wide_json, "wide", problems) && problems.empty());
    const Definition *u64 = wide.find("T_U64", 191);
    const Definition *i64 = wide.find("T_I64", 191);
    CHECK(u64 && i64 && !wide.find("T_U64"));
    if (u64 && i64) {
        CHECK(std::get<std::uint64_t>(u64->def) == 18446744073709551615ull);
        CHECK(u64->convert(Input{std::int64_t{-1}}, v) == Error::OutOfRange);
        CHECK(i64->convert(Input{std::uint64_t{1} << 63}, v) == Error::OutOfRange);
        CHECK(i64->convert(Input{std::int64_t{-5}}, v) == Error::Ok && std::get<std::int64_t>(v) == -5);
    }
    // A second definition of the same name is refused.
    CHECK(!wide.load_text(wide_json, "again", problems));
    CHECK(problems.size() == 4);
    problems.clear();
    CHECK(!wide.load_text("{", "broken", problems) && problems.size() == 1);
    problems.clear();

    // The store.
    char dir[] = "/tmp/odin-param-test-XXXXXX";
    if (!mkdtemp(dir))
        return 2;
    const std::string path = std::string(dir) + "/params.json";
    std::string problem;
    bool changed = false;
    {
        Store store(schema);
        CHECK(store.load(path, problems) && problems.empty());  // no file yet
        CHECK(std::get<std::int64_t>(*store.get("WIFI_MODE")) == 0);
        CHECK(store.is_default("WIFI_MODE"));
        CHECK(!store.get("NOPE"));
        CHECK(store.set("NOPE", Input{std::int64_t{1}}) == Error::UnknownParam);
        CHECK(store.set("WIFI_MODE", Input{std::int64_t{9}}, kAutopilot, &changed) == Error::NotAllowed && !changed);
        CHECK(store.set("WIFI_MODE", Input{std::int64_t{2}}, kAutopilot, &changed) == Error::Ok && changed);
        CHECK(store.set("WIFI_MODE", Input{std::int64_t{2}}, kAutopilot, &changed) == Error::Ok && !changed);
        CHECK(store.set("WIFI_TXPWR", Input{12.3}) == Error::Ok);
        CHECK(store.set("WIFI_SSID", Input{std::string("my \"net\"\t1")}) == Error::Ok);
        CHECK(store.set("WIFI_CHAN", Input{std::int64_t{40}}) == Error::Ok);
        CHECK(store.set("WIFI_CHAN", Input{std::int64_t{36}}, kAutopilot, &changed) == Error::Ok && changed);
        CHECK(store.is_default("WIFI_CHAN"));  // set back to the default: not stored
        CHECK(store.save(path, problem));
    }
    const std::string expected =
        "{\n"
        "  \"version\": 1,\n"
        "  \"components\": {\n"
        "    \"1\": {\n"
        "      \"WIFI_MODE\": 2,\n"
        "      \"WIFI_SSID\": \"my \\\"net\\\"\\t1\",\n"
        "      \"WIFI_TXPWR\": 12.3\n"
        "    }\n"
        "  }\n"
        "}\n";
    CHECK(slurp(path) == expected);
    if (slurp(path) != expected)
        std::printf("got:\n%s", slurp(path).c_str());
    {
        Store store(schema);
        CHECK(store.load(path, problems) && problems.empty());
        CHECK(std::get<std::int64_t>(*store.get("WIFI_MODE")) == 2);
        CHECK(std::get<float>(*store.get("WIFI_TXPWR")) == 12.3f);
        CHECK(std::get<std::string>(*store.get("WIFI_SSID")) == "my \"net\"\t1");
        CHECK(store.reset("WIFI_MODE", kAutopilot, &changed) == Error::Ok && changed);
        CHECK(store.reset("WIFI_MODE", kAutopilot, &changed) == Error::Ok && !changed);
        CHECK(store.save(path, problem));
        CHECK(slurp(path + ".bak") == expected);  // the file before is the backup
    }

    // Values without a definition, or refused by it, are kept and written back.
    spit(path, R"({"version": 1, "components": {
        "1": {"OLD_THING": {"a": [1, 2]}, "WIFI_CHAN": 999, "WIFI_MODE": 1},
        "42": {"OTHER": "x"}}})");
    {
        Store store(schema);
        CHECK(store.load(path, problems));
        CHECK(problems.size() == 1);  // WIFI_CHAN out of range
        problems.clear();
        CHECK(std::get<std::int64_t>(*store.get("WIFI_CHAN")) == 36);
        CHECK(std::get<std::int64_t>(*store.get("WIFI_MODE")) == 1);
        CHECK(store.save(path, problem));
        const std::string text = slurp(path);
        CHECK(text.find("\"OLD_THING\": {") != std::string::npos);
        CHECK(text.find("\"WIFI_CHAN\": 999") != std::string::npos);
        CHECK(text.find("\"42\": {") != std::string::npos);
        // Setting a value drops what was kept under its name.
        CHECK(store.set("WIFI_CHAN", Input{std::int64_t{44}}) == Error::Ok);
        CHECK(store.save(path, problem));
        CHECK(slurp(path).find("\"WIFI_CHAN\": 44") != std::string::npos);
    }

    // A broken file: the backup is used.
    spit(path, "{ \"version\": 1, \"compo");
    {
        Store store(schema);
        CHECK(store.load(path, problems));
        CHECK(problems.size() == 2);  // the broken file, and 999 kept in the backup
        problems.clear();
        CHECK(std::get<std::int64_t>(*store.get("WIFI_CHAN")) == 36);
        CHECK(std::get<std::int64_t>(*store.get("WIFI_MODE")) == 1);
    }
    // Broken file and no backup: an error, so the caller does not overwrite blindly.
    ::unlink((path + ".bak").c_str());
    {
        Store store(schema);
        CHECK(!store.load(path, problems));
        problems.clear();
    }

    // Read-only parameters.
    {
        Store store(wide);
        CHECK(store.set("T_RO", Input{std::int64_t{8}}, 191) == Error::ReadOnly);
        CHECK(store.set("T_U64", Input{std::uint64_t{5}}, 191) == Error::Ok);
        CHECK(store.set("T_DBL", Input{0.30000000000000004}, 191) == Error::Ok);
        CHECK(store.save(path, problem));
        Store again(wide);
        CHECK(again.load(path, problems) && problems.empty());
        CHECK(std::get<std::uint64_t>(*again.get("T_U64", 191)) == 5);
        CHECK(std::get<double>(*again.get("T_DBL", 191)) == 0.30000000000000004);
    }

    std::string cleanup = std::string("rm -rf ") + dir;
    if (std::system(cleanup.c_str()) != 0)
        failures++;

    std::printf(failures ? "%d check(s) failed\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
