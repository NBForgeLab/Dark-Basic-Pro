"""Guard the isolated runner against false green reports."""
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import run_codegen_tests as runner


class RunnerVerdicts(unittest.TestCase):
    def run_fake(self, count, result, name="Suite.Case", exit_code=0):
        def fake(cmd, **kwargs):
            output = Path(cmd[2].split("json:", 1)[1])
            case = {"name": "Case", "status": "RUN", "result": result}
            output.write_text(json.dumps({"tests": count, "failures": 0, "errors": 0,
                "testsuites": [{"name": "Suite", "testsuite": [case] * count}]}))
            return subprocess.CompletedProcess(cmd, exit_code, "[==========] Running", "")

        with patch.object(subprocess, "run", fake):
            return runner.run_one("fake.exe", name)["status"]

    def test_only_one_completed_matching_case_passes(self):
        self.assertEqual(self.run_fake(1, "COMPLETED"), "PASS")
        for count, result, name in [(0, "COMPLETED", "Suite.Case"),
                                    (2, "COMPLETED", "Suite.Case"),
                                    (1, "SKIPPED", "Suite.Case"),
                                    (1, "COMPLETED", "Suite.Other")]:
            with self.subTest(count=count, result=result, name=name):
                self.assertNotEqual(self.run_fake(count, result, name), "PASS")

    def test_unknown_outcome_is_never_success(self):
        self.assertNotEqual(runner.classify_corpus("UNKNOWN", "mutant"), "PASS")
        self.assertNotEqual(runner.classify_corpus("REJECTED", "unknown"), "PASS")

    def test_clean_record_followed_by_crash_fails(self):
        record = json.dumps({"file": "a.dba", "outcome": "CLEAN", "status": "PASS", "bytes": 42})
        proc = subprocess.CompletedProcess([], 1, record, "")
        with patch.object(subprocess, "run", return_value=proc):
            self.assertNotEqual(runner.run_corpus_one("fake", "a.dba", "valid")["status"], "PASS")

    def test_corpus_requires_one_result_for_the_requested_file(self):
        record = json.dumps({"file": "a.dba", "outcome": "CLEAN", "status": "PASS", "bytes": 42})
        for output, expected in [(record, "PASS"), (record.replace("a.dba", "b.dba"), "ERROR"),
                                 (record + "\n" + record, "ERROR")]:
            proc = subprocess.CompletedProcess([], 0, output, "")
            with self.subTest(output=output), patch.object(subprocess, "run", return_value=proc):
                self.assertEqual(runner.run_corpus_one("fake", "a.dba", "valid")["status"], expected)

    def test_manifest_must_match_the_entire_corpus_once(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "a.dba").touch()
            valid = {"file": "a.dba", "kind": "valid"}
            manifest = root / "manifest.json"
            manifest.write_text(json.dumps({"files": [valid]}))
            self.assertEqual(runner.load_corpus_kinds(root), {"a": "valid"})
            for entries in [[], [valid, valid], [valid, {"file": "missing.dba", "kind": "valid"}],
                            [{"file": "a.dba", "kind": "unknown"}]]:
                manifest.write_text(json.dumps({"files": entries}))
                with self.subTest(entries=entries), self.assertRaises(ValueError):
                    runner.load_corpus_kinds(root)


if __name__ == "__main__":
    unittest.main()
