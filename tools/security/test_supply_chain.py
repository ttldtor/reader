# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Offline supply-chain contracts. Run python tools/security/test_supply_chain.py.
Uses temporary synthetic workflows and API doubles. No network or product process.
Exit 0 pass/help, 1 failed assertions, 2 invalid unittest arguments.
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import check_workflows as guard
import repository_settings as settings

ROOT = Path(__file__).resolve().parents[2]
PIN = "a" * 40


def workflow():
    return {
        "permissions": {"contents": "read"},
        "jobs": {"build": {"steps": [{
            "uses": "actions/checkout@" + PIN,
            "with": {"persist-credentials": "false"},
        }]}}
    }


class WorkflowPolicy(unittest.TestCase):
    def check(self, document, policy=None):
        return guard.check_document(document, "fixture.yml", policy or {}, workflow=True)

    def test_pinned_readonly_checkout(self):
        self.assertEqual(self.check(workflow()), [])

    def test_tag_and_short_sha_rejected(self):
        for ref in ("v4", "a" * 39, "a" * 41, "branch"):
            document = workflow()
            document["jobs"]["build"]["steps"][0]["uses"] = "actions/checkout@" + ref
            self.assertTrue(self.check(document))

    def test_checkout_credentials_must_be_disabled(self):
        for value in ("true", None):
            document = workflow()
            document["jobs"]["build"]["steps"][0]["with"]["persist-credentials"] = value
            self.assertTrue(self.check(document))

    def test_global_writes_rejected(self):
        document = workflow()
        document["permissions"] = {"contents": "write"}
        self.assertTrue(self.check(document))
        document["permissions"] = "write-all"
        self.assertTrue(self.check(document))

    def test_job_writes_need_explicit_policy(self):
        document = workflow()
        document["jobs"]["build"]["permissions"] = {"contents": "write"}
        self.assertTrue(self.check(document))
        self.assertEqual(self.check(document, {"fixture.yml/build": ["contents"]}), [])

    def test_attestation_needs_both_scoped_permissions(self):
        document = workflow()
        job = document["jobs"]["build"]
        job["steps"] = [{"uses": "actions/attest@" + PIN}]
        policy = {"fixture.yml/build": ["id-token", "attestations"]}
        for permissions in ({}, {"id-token": "write"}):
            job["permissions"] = permissions
            self.assertTrue(self.check(document, policy))
        job["permissions"] = {"id-token": "write", "attestations": "write"}
        self.assertEqual(self.check(document, policy), [])

    def test_duplicate_yaml_keys_rejected(self):
        with self.assertRaises(ValueError):
            guard.load_yaml("permissions:\n  contents: read\n  contents: write\n")

    def test_full_checkout_policy(self):
        files, errors = guard.check_root(ROOT)
        self.assertGreater(len(files), 2)
        self.assertEqual(errors, [])

    def test_provenance_gates_release(self):
        document = guard.load_yaml((ROOT / ".github/workflows/release.yml").read_text())
        jobs = document["jobs"]
        consumer = jobs["draft"] if "draft" in jobs else jobs["publish"]
        self.assertIn("provenance", consumer["needs"])
        job = jobs["provenance"]
        self.assertEqual(job["permissions"]["attestations"], "write")
        self.assertEqual(job["permissions"]["id-token"], "write")
        self.assertTrue(any(step.get("uses", "").startswith("actions/attest@") for step in job["steps"]))

    def test_help_requires_no_inputs(self):
        for name in ("check_workflows.py", "repository_settings.py"):
            process = subprocess.run([sys.executable, "-B", str(Path(__file__).parent / name), "--help"],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual(process.returncode, 0, process.stderr)
            self.assertIn(b"Exit 0", process.stdout)


class RepositorySettings(unittest.TestCase):
    def test_observed_disabled_and_unknown_remain_distinct(self):
        disabled = settings.inspect("example/project", lambda _: {"enabled": False})
        self.assertEqual(disabled["private_vulnerability_reporting"], "disabled")
        self.assertEqual(disabled["secret_scanning"], "unknown")
        unavailable = settings.inspect("example/project", lambda _: None)
        self.assertEqual(unavailable["private_vulnerability_reporting"], "unknown")

    def test_only_metadata_and_reporting_endpoints_are_read(self):
        calls = []
        def read(endpoint):
            calls.append(endpoint)
            if endpoint.endswith("/private-vulnerability-reporting"):
                return {"enabled": True}
            return {"security_and_analysis": {
                "secret_scanning": {"status": "enabled"},
                "secret_scanning_push_protection": {"status": "enabled"},
            }}
        report = settings.inspect("example/project", read)
        self.assertEqual(calls, ["repos/example/project", "repos/example/project/private-vulnerability-reporting"])
        self.assertEqual(report["secret_scanning"], "enabled")
        self.assertEqual(report["secret_scanning_push_protection"], "enabled")
        self.assertEqual(report["private_vulnerability_reporting"], "enabled")


if __name__ == "__main__":
    unittest.main()
