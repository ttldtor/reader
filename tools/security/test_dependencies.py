# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Offline dependency-tool contracts. Run python tools/security/test_dependencies.py.
Uses temporary synthetic repositories, never the network or product executables.
Exit 0 pass/help, 1 test failure. --help does not need working inputs.
"""
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
import dependencies as subject


class InventoryContracts(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / "cmake").mkdir()
        (self.root / "vendor/example").mkdir(parents=True)
        self.source = "FetchContent_Declare(example URL https://example.invalid/a.zip)\n"
        (self.root / "cmake/Dependencies.cmake").write_text(self.source)
        self.inventory = {
            "project": "Example", "components": [{
                "id": "example", "name": "Example", "version": "v1", "role": "runtime library",
                "source": "https://example.invalid/public",
                "evidence": ["cmake/Dependencies.cmake"],
                "query": {"package": {"name": "https://example.invalid/public", "ecosystem": "GIT"},
                          "version": "v1"}}],
            "metadata": {"cmake/Dependencies.cmake": hashlib.sha256(self.source.encode()).hexdigest()},
            "cmake_roots": ["cmake"], "fetchcontent": {"cmake/Dependencies.cmake:example": ["example"]},
            "vendor_roots": {"vendor": {"example": ["example"]}}, "limitations": ["partial"]}

    def load(self):
        path = self.root / "inventory.json"
        path.write_text(json.dumps(self.inventory))
        return subject.load_inventory(self.root, path)

    def test_current_source_metadata(self):
        self.assertEqual(self.load()["project"], "Example")

    def test_changed_metadata_fails(self):
        (self.root / "cmake/Dependencies.cmake").write_text(self.source + "# changed\n")
        with self.assertRaisesRegex(ValueError, "metadata changed"):
            self.load()

    def test_new_fetchcontent_fails(self):
        (self.root / "cmake/Additional.cmake").write_text("FetchContent_Declare(new_dependency URL public)\n")
        with self.assertRaisesRegex(ValueError, "FetchContent inventory drift"):
            self.load()

    def test_new_vendor_fails(self):
        (self.root / "vendor/unknown").mkdir()
        with self.assertRaisesRegex(ValueError, "Vendor directory"):
            self.load()

    def test_duplicate_identity_fails(self):
        self.inventory["components"].append(copy.deepcopy(self.inventory["components"][0]))
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            self.load()

    def test_unknown_coverage_reference_fails(self):
        self.inventory["fetchcontent"]["cmake/Dependencies.cmake:example"] = ["absent"]
        with self.assertRaisesRegex(ValueError, "unknown component"):
            self.load()

    def test_unqueried_requires_reason(self):
        del self.inventory["components"][0]["query"]
        with self.assertRaisesRegex(ValueError, "coverage reason"):
            self.load()

    def test_path_escape_fails(self):
        with self.assertRaisesRegex(ValueError, "escapes"):
            subject.repository_path(self.root, "../outside")

    def test_sbom_graph_and_incomplete_composition(self):
        document = subject.make_sbom(self.load())
        self.assertEqual(document["bomFormat"], "CycloneDX")
        self.assertEqual(document["specVersion"], "1.6")
        self.assertEqual(document["dependencies"], [{"ref": "application", "dependsOn": ["example"]}])
        self.assertEqual(document["compositions"][0]["aggregate"], "incomplete")

    def bundled_child(self, commit=None):
        parent = self.inventory["components"][0]
        child = {"id": "child", "parent": parent["id"], "name": "Child", "version": "2",
                 "role": "adaptation", "evidence": [subject.BUNDLED_SOURCES], "source": parent["source"]}
        record = {"parent": parent["id"], "parent_version": parent["version"],
                  "parent_query": parent["query"], "version": "2", "upstream": parent["source"]}
        if commit:
            child["query"] = {"commit": commit}
            record["commit"] = commit
        else:
            child["unqueried_reason"] = "hard fork"
        path = self.root / subject.BUNDLED_SOURCES
        path.parent.mkdir(parents=True)
        text = json.dumps({"child": record})
        path.write_text(text)
        self.inventory["metadata"][subject.BUNDLED_SOURCES] = hashlib.sha256(text.encode()).hexdigest()
        self.inventory["components"].append(child)
        return child

    def test_bundled_query_and_sbom_use_verified_commit(self):
        child = self.bundled_child("a" * 40)
        component = subject.make_sbom(self.load())["components"][1]
        self.assertIn({"name": "dependency:osv-commit", "value": "a" * 40}, component["properties"])
        child["query"]["commit"] = "b" * 40
        with self.assertRaisesRegex(ValueError, "identity changed"):
            self.load()

    def test_parent_update_requires_new_bundled_evidence(self):
        self.bundled_child("a" * 40)
        self.inventory["components"][0]["query"]["version"] = "v2"
        with self.assertRaisesRegex(ValueError, "parent changed"):
            self.load()

    def test_hard_fork_cannot_use_unverified_commit(self):
        child = self.bundled_child()
        self.assertEqual(self.load()["components"][1]["unqueried_reason"], "hard fork")
        child["query"] = {"commit": "c" * 40}
        with self.assertRaisesRegex(ValueError, "identity changed"):
            self.load()

    def test_no_overwrite(self):
        path = self.root / "result.json"
        subject.write_new(path, {"original": True})
        with self.assertRaises(FileExistsError):
            subject.write_new(path, {})
        self.assertEqual(json.loads(path.read_text()), {"original": True})


class AdvisoryContracts(unittest.TestCase):
    def setUp(self):
        self.item = {"id": "public", "query": {"commit": "a" * 40}}

    def test_pagination_collects_all_and_keeps_query(self):
        requests = []
        def fetch(payload):
            requests.append(copy.deepcopy(payload))
            return ({"vulns": [{"id": "FIRST"}], "next_page_token": "next"} if len(requests) == 1
                    else {"vulns": [{"id": "SECOND"}]})
        result = subject.query_component(self.item, fetch)
        self.assertEqual(result["status"], "matched")
        self.assertEqual([x["id"] for x in result["advisories"]], ["FIRST", "SECOND"])
        self.assertEqual(requests[1]["page_token"], "next")
        self.assertNotIn("page_token", result["query"])

    def test_empty_page_with_token_is_not_success(self):
        responses = iter([{"next_page_token": "next"}, {"vulns": [{"id": "FOUND"}]}])
        result = subject.query_component(self.item, lambda payload: next(responses))
        self.assertEqual(result["status"], "matched")

    def test_withdrawn_advisories_are_ignored(self):
        result = subject.query_component(self.item, lambda payload: {"vulns": [{"id": "OLD", "withdrawn": "date"}]})
        self.assertEqual(result["status"], "no-match")

    def test_repeated_token_is_error(self):
        result = subject.query_component(self.item, lambda payload: {"next_page_token": "same"})
        self.assertEqual(result["status"], "error")

    def test_malformed_advisory_is_error(self):
        result = subject.query_component(self.item, lambda payload: {"vulns": [{}]})
        self.assertEqual(result["status"], "error")

    def test_network_failure_is_error(self):
        def fail(payload):
            raise OSError("offline")
        self.assertEqual(subject.query_component(self.item, fail)["status"], "error")

    def test_unqueried_component_never_uses_network(self):
        item = {"id": "unknown", "unqueried_reason": "No revision available"}
        self.assertEqual(subject.query_component(item, lambda payload: self.fail("network"))["status"], "unqueried")

    def test_report_retains_partial_coverage(self):
        report = subject.audit({"project": "Example", "components": [self.item], "limitations": ["gap"]},
                               lambda payload: {})
        self.assertEqual(report["coverage"], "partial")
        self.assertEqual(report["results"][0]["status"], "no-match")


class CommandContracts(unittest.TestCase):
    def test_help_requires_no_input_and_writes_nothing(self):
        script = Path(subject.__file__).resolve()
        with tempfile.TemporaryDirectory() as directory:
            for arguments in (["--help"], ["sbom", "--help"], ["audit", "--help"]):
                result = subprocess.run([sys.executable, "-B", script, *arguments], cwd=directory,
                                        capture_output=True, text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_real_repository_inventory(self):
        root = Path(subject.__file__).resolve().parents[2]
        inventory = subject.load_inventory(root, root / "tools/security/inventory.json")
        self.assertGreater(len(inventory["components"]), 10)


if __name__ == "__main__":
    unittest.main()
