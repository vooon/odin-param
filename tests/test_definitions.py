# SPDX-License-Identifier: Apache-2.0
import copy
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

import odin_param as op

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXAMPLE = ROOT / "examples" / "wifi.yaml"
FIXTURE = ROOT / "tests" / "data" / "wifi.yaml"


def doc(**param):
    base = {"name": "T_X", "type": "Int32", "default": 0}
    base.update(param)
    return {"version": 1, "parameters": [base]}


class Check(unittest.TestCase):
    def assertProblem(self, d, text):
        problems = op.check(d)
        self.assertTrue(any(text in p for p in problems), problems)

    def test_files_are_clean(self):
        self.assertEqual(op.check(op.load(EXAMPLE)), [])
        self.assertEqual(op.check(op.load(FIXTURE)), [])

    def test_good_variants(self):
        for d in (
            doc(type="Uint64", default=2**64 - 1),
            doc(type="Int64", default=-(2**63)),
            doc(type="Double", default=0.5, min=0, max=1),
            doc(type="String", default="abc", maxLength=3, secret=True),
            doc(type="Float", default=1, extended=True),
        ):
            self.assertEqual(op.check(d), [], d)

    def test_problems(self):
        self.assertProblem(doc(name="lower"), "name must be")
        self.assertProblem(doc(name="A" * 17), "name must be")
        self.assertProblem(doc(type="Bool"), "type must be")
        self.assertProblem(doc(type="Uint8", default=256), "does not fit")
        self.assertProblem(doc(default=1.5), "must be an integer")
        self.assertProblem(doc(default=True), "must be an integer")
        self.assertProblem(doc(min=1, default=0), "below min")
        self.assertProblem(doc(max=-1), "above max")
        self.assertProblem(doc(min=2, max=1, default=2), "min is above max")
        self.assertProblem(doc(type="String", default=1), "must be a string")
        self.assertProblem(doc(type="String", default="abcd", maxLength=3), "longer than maxLength")
        self.assertProblem(doc(type="String", default="", min=0), "does not apply")
        self.assertProblem(doc(maxLength=3), "for String only")
        self.assertProblem(doc(type="Double", default=0, extended=False), "needs the extended protocol")
        self.assertProblem(doc(values=[{"value": 1, "description": "one"}]), "not one of values")
        self.assertProblem(doc(type="Uint8", bitmask=[{"index": 8, "description": "x"}]), "does not fit")
        self.assertProblem(doc(type="Uint8", default=2, bitmask=[{"index": 0, "description": "x"}]),
                           "bits that bitmask does not define")
        self.assertProblem(doc(type="Float", default=0, bitmask=[{"index": 0, "description": "x"}]),
                           "needs an integer type")
        self.assertProblem(doc(colour="red"), "unknown key 'colour'")
        self.assertProblem(doc(secret="yes"), "must be true or false")
        self.assertProblem({"version": 2, "parameters": []}, "version must be")
        self.assertProblem({"version": 1, "component": 0, "parameters": []}, "component must be")
        d = doc()
        d["parameters"].append(copy.deepcopy(d["parameters"][0]))
        self.assertProblem(d, "defined twice")

    def test_duplicate_across_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b, c = (pathlib.Path(tmp) / n for n in ("a.yaml", "b.yaml", "c.yaml"))
            a.write_text(json.dumps(doc()))
            b.write_text(json.dumps(doc()))
            other = doc()
            other["component"] = 191
            c.write_text(json.dumps(other))
            op.load_all([a, c])  # the same name in another component is fine
            with self.assertRaises(op.DefinitionError) as ctx:
                op.load_all([a, b])
            self.assertIn("already defined", str(ctx.exception))

    def test_schema_file_agrees(self):
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed")
        schema = json.loads((ROOT / "schema" / "definition.schema.json").read_text())
        jsonschema.validate(op.load(EXAMPLE), schema)
        with self.assertRaises(jsonschema.ValidationError):
            jsonschema.validate(doc(name="lower"), schema)


class Generate(unittest.TestCase):
    def setUp(self):
        self.docs = op.load_all([FIXTURE])

    def test_json_round_trip(self):
        self.assertEqual(json.loads(op.to_json(self.docs[0])), self.docs[0])

    def test_board_json_is_current(self):
        # tests/data/wifi.json is what the C++ tests load.
        self.assertEqual((ROOT / "tests" / "data" / "wifi.json").read_text(), op.to_json(self.docs[0]))

    def test_mavlink(self):
        out = json.loads(op.to_mavlink(self.docs))
        names = [p["name"] for p in out["parameters"]]
        self.assertEqual(names, ["WIFI_CHAN", "WIFI_MODE", "WIFI_OPTS", "WIFI_TXPWR"])
        upstream = {"Uint8", "Int8", "Uint16", "Int16", "Uint32", "Int32", "Float"}
        for p in out["parameters"]:
            self.assertIn(p["type"], upstream)
            self.assertFalse(set(p) & op.OUR_PARAM_KEYS)
        self.assertEqual(json.loads(op.to_mavlink(self.docs, component=191))["parameters"], [])
        full = json.loads(op.to_mavlink(self.docs, with_extended=True))
        by_name = {p["name"]: p for p in full["parameters"]}
        self.assertTrue(by_name["WIFI_PASS"]["secret"] and by_name["WIFI_PASS"]["extended"])

    def test_header_compiles(self):
        header = op.to_header(self.docs[0], source="wifi.yaml")
        self.assertIn('inline constexpr Param<float> WIFI_TXPWR{2, "WIFI_TXPWR", 10.0f, 0.0f, 20.0f, true, true};',
                      header)
        cxx = os.environ.get("TEST_CXX", "c++")
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / "params.hpp").write_text(header)
            (tmp / "use.cpp").write_text(
                '#include "params.hpp"\n'
                "static_assert(odin::params::WIFI_CHAN.def == 36 && odin::params::WIFI_CHAN.max == 177);\n"
                "static_assert(odin::params::kCount == 6 && odin::params::WIFI_PASS.index == 5);\n"
                "static_assert(odin::params::kTable[2].type == odin::params::Type::Float);\n"
                "int main() { return 0; }\n")
            try:
                subprocess.run([cxx, "-std=c++26", "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "use.cpp"],
                               cwd=tmp, check=True, capture_output=True, text=True)
            except FileNotFoundError:
                self.skipTest("no C++ compiler")
            except subprocess.CalledProcessError as e:
                self.fail(e.stderr)

    def test_ucode(self):
        module = op.to_ucode(self.docs[0], source="wifi.yaml")
        # tests/data/wifi_params.uc is what the ucode test imports.
        self.assertEqual((ROOT / "tests" / "data" / "wifi_params.uc").read_text(), module)
        self.assertIn('export const WIFI_MODE = "WIFI_MODE";', module)
        self.assertIn("export const WIFI_MODE_ACCESS_POINT = 1;", module)
        self.assertIn("export const WIFI_OPTS_HIDE_THE_NETWORK_NAME = 0x2;", module)

    def test_ucode_refuses_clashing_names(self):
        d = {"version": 1, "parameters": [
            {"name": "T_A", "type": "Uint8", "default": 0,
             "values": [{"value": 0, "description": "B"}]},
            {"name": "T_A_B", "type": "Uint8", "default": 0},
        ]}
        self.assertEqual(op.check(d), [])
        with self.assertRaises(op.DefinitionError) as ctx:
            op.to_ucode(d)
        self.assertIn("T_A_B", str(ctx.exception))
        d["parameters"][0]["values"] = [{"value": 0, "description": "one!"}, {"value": 1, "description": "One"}]
        with self.assertRaises(op.DefinitionError):
            op.to_ucode(d)

    def test_schema_hash_follows_names_and_types(self):
        d = copy.deepcopy(self.docs[0])
        before = op.schema_hash(d)
        d["parameters"][0]["default"] = 1
        self.assertEqual(op.schema_hash(d), before)
        d["parameters"][0]["type"] = "Uint16"
        self.assertNotEqual(op.schema_hash(d), before)


if __name__ == "__main__":
    unittest.main()
