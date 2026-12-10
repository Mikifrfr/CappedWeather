"""Regression tests for the honesty-gate hardening (P3-4, P3-5, P3-6, P3-12).

These are unit-level mutations of the same gates the self-test exercises, so a
future edit that weakens the regex or the fail-closed paths turns red here too.
"""

from __future__ import annotations

import contextlib
import io
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))

import honesty_gate as gate  # noqa: E402

PIPE_TEST = "./build/Release/cappedweather_core_tests"
WORKFLOW_HEADER = "jobs:\n  t:\n    steps:\n"


class ExitcodeGateTest(unittest.TestCase):
    """P3-4/P3-5: documented commands are inspected, bypasses are not exempt."""

    def _findings(self, name: str, text: str) -> list[gate.Finding]:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            findings, _ = gate.gate_exitcode(root)
        return findings

    def _workflow(self, command: str) -> list[gate.Finding]:
        return self._findings(
            ".github/workflows/ci.yml",
            WORKFLOW_HEADER + f"      - run: {command}\n",
        )

    def test_inline_run_ctest_pipe_is_flagged(self):
        findings = self._workflow("ctest --test-dir build | tee test.log")
        self.assertEqual(len(findings), 1)

    def test_inline_run_m5_verify_pipe_is_flagged(self):
        findings = self._workflow(
            "python tools/m5_verify.py --events e.csv --warnings w.geojson | tee v.log")
        self.assertEqual(len(findings), 1)

    def test_quoted_run_scalar_is_still_a_command(self):
        findings = self._workflow('"ctest --test-dir build | tee test.log"')
        self.assertEqual(len(findings), 1)

    def test_quoted_command_text_is_not_a_command(self):
        findings = self._workflow('echo "ctest --test-dir build | tee test.log"')
        self.assertEqual(findings, [])

    def test_comment_pipefail_does_not_exempt(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\n# set -o pipefail\n" + PIPE_TEST + " | tee log\n",
        )
        self.assertEqual(len(findings), 1)

    def test_echo_pipefail_does_not_exempt(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\necho 'set -o pipefail'\n" + PIPE_TEST + " | tee log\n",
        )
        self.assertEqual(len(findings), 1)

    def test_later_pipefail_does_not_exempt(self):
        for script in (
            "#!/bin/sh\n" + PIPE_TEST + " | tee log\nset -o pipefail\n",
            "#!/bin/sh\n" + PIPE_TEST + " | tee log; set -o pipefail\n",
        ):
            with self.subTest(script=script):
                self.assertEqual(len(self._findings("run.sh", script)), 1)

    def test_pipestatus_one_does_not_exempt(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\n" + PIPE_TEST + " | tee log\nstatus=${PIPESTATUS[1]}\n",
        )
        self.assertEqual(len(findings), 1)

    def test_pipestatus_zero_exempts(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\n" + PIPE_TEST + " | tee log\nstatus=${PIPESTATUS[0]}\n",
        )
        self.assertEqual(findings, [])

    def test_pipestatus_zero_in_comment_does_not_exempt(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\n" + PIPE_TEST + " | tee log\n# status=${PIPESTATUS[0]}\n",
        )
        self.assertEqual(len(findings), 1)

    def test_pipefail_before_pipeline_exempts(self):
        findings = self._findings(
            "run.sh",
            "#!/bin/sh\nset -euo pipefail\n" + PIPE_TEST + " | tee log\n",
        )
        self.assertEqual(findings, [])

    def test_build_trees_are_prefix_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            for name in ("build-merge", "cmake-build-debug", "_CPack_Packages",
                         "BUILD-release"):
                path = root / name / "ci.yml"
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(
                    WORKFLOW_HEADER + "      - run: ctest | tee test.log\n",
                    encoding="utf-8",
                )
            findings, scanned = gate.gate_exitcode(root)
        self.assertEqual((findings, scanned), ([], 0))


class FailClosedTest(unittest.TestCase):
    """P3-6: unreadable files and unresolved bases must fail, never skip."""

    def test_unreadable_files_fail_both_scanned_gates(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "run.sh").write_text("#!/bin/sh\n" + PIPE_TEST + "\n",
                                         encoding="utf-8")
            (root / "tests").mkdir()
            (root / "tests" / "bad_map.cpp").write_text("void f() {}\n",
                                                        encoding="utf-8")
            with mock.patch.object(gate, "read_text",
                                   side_effect=OSError("simulated permission denied")):
                frame_findings, _ = gate.gate_frames(root)
                exit_findings, _ = gate.gate_exitcode(root)
                with contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(io.StringIO()):
                    code = gate.main(["--root", str(root), "--gate", "frames"])
        self.assertEqual(len(frame_findings), 1)
        self.assertIn("cannot read", frame_findings[0].message)
        self.assertEqual(len(exit_findings), 1)
        self.assertEqual(code, 1)

    def _git_root(self, directory: str) -> pathlib.Path:
        root = pathlib.Path(directory) / "repo"
        root.mkdir()
        proc = subprocess.run(["git", "-C", str(root), "init", "-q"],
                              capture_output=True, text=True)
        if proc.returncode != 0:
            self.skipTest("git unavailable")
        return root

    def test_unknown_base_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self._git_root(tmp)
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                code = gate.main(["--root", str(root), "--gate", "claims",
                                  "--base", "definitely-not-a-ref"])
        self.assertEqual(code, 2)
        self.assertIn("unknown diff base", err.getvalue())

    def test_empty_base_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self._git_root(tmp)
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                code = gate.main(["--root", str(root), "--gate", "claims",
                                  "--base", ""])
        self.assertEqual(code, 2)
        self.assertIn("empty diff base", err.getvalue())

    def test_missing_scan_root_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = pathlib.Path(tmp) / "does-not-exist"
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                code = gate.main(["--root", str(missing), "--gate", "frames"])
        self.assertEqual(code, 2)
        self.assertIn("not a directory", err.getvalue())


class SelfTestTest(unittest.TestCase):
    """The gate's own mutation suite stays green and covers every bypass."""

    def test_self_test_passes(self):
        self.assertEqual(gate.self_test(), 0)


if __name__ == "__main__":
    unittest.main()
