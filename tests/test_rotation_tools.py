"""Regression tests for the P3 verification-tool hardening (rotation + M5).

Covers P3-1..P3-3, P3-7..P3-12 and the hermetic quiet-control paths. All
fixtures are written under TemporaryDirectory; nothing is written to the repo.
"""

from __future__ import annotations

import contextlib
import datetime as dt
import io
import json
import os
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import m5_verify as mv  # noqa: E402
import rotation_sweep as rs  # noqa: E402
import rotation_verify as rv  # noqa: E402
import run_m5_suite as suite  # noqa: E402

UTC = dt.timezone.utc
SPC_HEADER = "Time,F_Scale,Location,County,State,Lat,Lon,Comments\n"
DETECTION_HEADER = rv.DETECTION_HEADER


def spc_row(hhmm: int, lat: float = 35.3, lon: float = -97.3,
            location: str = "TEST") -> str:
    return f"{hhmm},0,{location},COUNTY,OK,{lat},{lon},TEST REPORT\n"


def detection_row(when: str, kind: str = "TVS", lat: float = 35.3, lon: float = -97.3,
                  delta_v: str = "30", diameter: str = "1.2", depth: str = "3000",
                  tilts: str = "5") -> str:
    return (f"{when},KTLX20130520_190411_V06,{kind},{lat},{lon},"
            f"{delta_v},{diameter},{depth},{tilts}\n")


def warning_payload(issue: str, lat: float = 35.3, lon: float = -97.3,
                    ident: str | None = "T1") -> dict:
    ring = [[lon - 0.1, lat - 0.1], [lon + 0.1, lat - 0.1],
            [lon + 0.1, lat + 0.1], [lon - 0.1, lat + 0.1], [lon - 0.1, lat - 0.1]]
    feature = {
        "properties": {"phenomena": "TO", "issue": issue},
        "geometry": {"type": "Polygon", "coordinates": [ring]},
    }
    if ident is not None:
        feature["id"] = ident
    return {"type": "FeatureCollection", "features": [feature]}


def run_cli(module, argv: list[str]) -> tuple[int, str, str]:
    out, err = io.StringIO(), io.StringIO()
    with mock.patch.object(sys, "argv", [module.__name__, *argv]), \
            contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            code = module.main()
        except SystemExit as exc:
            code = exc.code if isinstance(exc.code, int) else 1
    return code, out.getvalue(), err.getvalue()


def sweep_argv(case: pathlib.Path, replay: pathlib.Path, output: pathlib.Path,
               *extra: str) -> list[str]:
    return [
        "--case", str(case), "--replay", str(replay), "--output", str(output),
        "--meso-dv", "10", "--tvs-dv", "25", "--min-reflect", "20",
        "--max-dv", "120", "--same-sign-boost", "0", "--min-gate", "5",
        "--single-tilt-tvs", "0", "--rot-span", "15", "--rot-shear", "0.0015",
        *extra,
    ]


class WindowFilterTest(unittest.TestCase):
    """P3-1: truth and detections are filtered to the case window."""

    def test_reports_and_warnings_window_filter(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            reports = root / "spc_rpts.csv"
            reports.write_text(SPC_HEADER + spc_row(2000) + spc_row(2300),
                               encoding="utf-8")
            warnings = root / "warnings.geojson"
            warnings.write_text(json.dumps({"type": "FeatureCollection", "features": [
                warning_payload("2013-05-20T20:00:00Z", ident="IN")["features"][0],
                warning_payload("2013-05-20T23:00:00Z", ident="OUT")["features"][0],
            ]}), encoding="utf-8")
            window = rv.parse_window("2013-05-20T19:00:00Z", "2013-05-20T21:00:00Z")
            events = rv.load_reports(reports, dt.date(2013, 5, 20), window=window)
            self.assertEqual([event.time.hour for event in events], [20])
            warns = rv.load_warnings(warnings, {"TO"}, window)
            self.assertEqual(len(warns), 1)

    def test_detections_window_filter_and_empty_after_filter(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "detections.csv"
            path.write_text(
                DETECTION_HEADER + "\n"
                + detection_row("2013-05-20T19:50:00Z")
                + detection_row("2013-05-20T23:30:00Z"),
                encoding="utf-8",
            )
            window = rv.parse_window("2013-05-20T19:00:00Z", "2013-05-20T21:00:00Z")
            detections = rv.load_detections(path, {"TVS", "MESO"}, window)
            self.assertEqual(len(detections), 1)
            self.assertEqual(detections[0].time.hour, 19)
            with self.assertRaises(ValueError):
                rv.load_detections(path, {"TVS", "MESO"},
                                   rv.parse_window("2013-05-20T22:00:00Z",
                                                   "2013-05-20T23:00:00Z"))

    def test_cli_reports_window_filter_scores_only_in_window_truth(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            detections = root / "detections.csv"
            detections.write_text(
                DETECTION_HEADER + "\n" + detection_row("2013-05-20T19:50:00Z"),
                encoding="utf-8",
            )
            reports = root / "spc_rpts.csv"
            reports.write_text(SPC_HEADER + spc_row(2000) + spc_row(2300),
                               encoding="utf-8")
            code, out, _ = run_cli(rv, [
                "--detections", str(detections), "--reports", str(reports),
                "--convective-date", "2013-05-20",
                "--window-start", "2013-05-20T19:00:00Z",
                "--window-end", "2013-05-20T21:00:00Z",
                "--lead-min", "-10", "--lead-max", "45", "--radius-km", "15",
            ])
            self.assertEqual(code, 0)
            payload = json.loads(out)
            self.assertEqual(payload["events"], 1)
            self.assertEqual(payload["hits"], 1)

    def test_sweep_refuses_reports_outside_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = root / "case"
            case.mkdir()
            (case / "spc_rpts.csv").write_text(SPC_HEADER + spc_row(2300),
                                               encoding="utf-8")
            (root / "cases.json").write_text(json.dumps({"cases": [{
                "id": "case", "radar": "KTLX", "radar_lat": 35.3,
                "radar_lon": -97.3, "radar_elev_m": 389.0,
                "window_start": "2013-05-20T19:00:00Z",
                "window_end": "2013-05-20T21:00:00Z",
                "convective_date": "2013-05-20",
            }]}), encoding="utf-8")
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing.exe",
                                                  root / "out"))
            self.assertEqual(code, 2)
            self.assertIn("no events in the case window", err)


class DetectionValidationTest(unittest.TestCase):
    """P3-2: empty/unparseable/nonphysical detections fail closed."""

    def _load(self, text: str, kinds: set[str] | None = None,
              window=(None, None), allow_empty: bool = False):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = pathlib.Path(directory.name) / "detections.csv"
        path.write_text(text, encoding="utf-8")
        return rv.load_detections(path, kinds or {"TVS", "MESO"}, window,
                                  allow_empty=allow_empty)

    def test_header_only_csv_raises(self):
        with self.assertRaises(ValueError):
            self._load(DETECTION_HEADER + "\n")

    def test_missing_column_header_raises(self):
        header = "volume_time,volume_file,kind,lat,lon,delta_v_mps,diameter_km,tilts\n"
        with self.assertRaises(ValueError):
            self._load(header + "\n")

    def test_no_rows_for_allowed_kinds_raises(self):
        row = detection_row("2013-05-20T19:50:00Z", kind="ROT", delta_v="16",
                            diameter="17", depth="")
        with self.assertRaises(ValueError):
            self._load(DETECTION_HEADER + "\n" + row, {"TVS", "MESO"})

    def test_missing_and_zero_physical_fields_raise(self):
        for delta, diameter, depth in (("30", "1.2", ""), ("30", "", "3000"),
                                       ("", "1.2", "3000"), ("30", "1.2", "0"),
                                       ("30", "0", "3000")):
            with self.subTest(delta=delta, diameter=diameter, depth=depth):
                row = detection_row("2013-05-20T19:50:00Z", delta_v=delta,
                                    diameter=diameter, depth=depth)
                with self.assertRaises(ValueError):
                    self._load(DETECTION_HEADER + "\n" + row)

    def test_negative_or_nonfinite_delta_v_raises(self):
        for delta in ("-30", "nan", "inf"):
            with self.subTest(delta=delta):
                row = detection_row("2013-05-20T19:50:00Z", delta_v=delta)
                with self.assertRaises(ValueError):
                    self._load(DETECTION_HEADER + "\n" + row)

    def test_null_case_allows_empty_detections_and_scores_zero(self):
        detections = self._load(DETECTION_HEADER + "\n", allow_empty=True)
        self.assertEqual(detections, [])
        metrics = rv.verify(detections, [], null_case=True)
        self.assertEqual((metrics.events, metrics.eligible_detections,
                          metrics.false_alarm_detections, metrics.pod,
                          metrics.far, metrics.csi), (0, 0, 0, 0.0, 0.0, 0.0))

    def test_cli_header_only_null_case_exits_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "detections.csv"
            path.write_text(DETECTION_HEADER + "\n", encoding="utf-8")
            code, out, _ = run_cli(rv, [
                "--detections", str(path), "--null-case",
                "--window-start", "2013-05-20T19:00:00Z",
                "--window-end", "2013-05-20T21:00:00Z",
            ])
            self.assertEqual(code, 0)
            payload = json.loads(out)
            self.assertEqual(payload["events"], 0)
            self.assertEqual(payload["eligible_detections"], 0)
            self.assertEqual(payload["pod"], 0.0)
            self.assertEqual(payload["far"], 0.0)


class EmptyTruthTest(unittest.TestCase):
    """P3-3: empty truth/JUMP_START rows fail unless explicitly null."""

    def test_verify_rejects_empty_sets(self):
        with self.assertRaises(ValueError):
            rv.verify([], [])
        with self.assertRaises(ValueError):
            mv.verify([], [])

    def test_empty_truth_null_control_scores_zero(self):
        rotation = rv.verify([], [], null_case=True)
        self.assertEqual((rotation.events, rotation.eligible_detections,
                          rotation.false_alarm_detections), (0, 0, 0))
        self.assertEqual((rotation.pod, rotation.far, rotation.csi), (0.0, 0.0, 0.0))
        lightning = mv.verify([], [], null_case=True)
        self.assertEqual((lightning.warnings, lightning.eligible_jumps,
                          lightning.false_alarm_jumps), (0, 0, 0))
        self.assertEqual((lightning.pod, lightning.far, lightning.csi), (0.0, 0.0, 0.0))

    def test_header_only_jump_csv_raises(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "events.csv"
            path.write_text(mv.JUMP_HEADER + "\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                mv.load_jumps(path)
            self.assertEqual(mv.load_jumps(path, allow_empty=True), [])

    def test_rotation_cli_without_truth_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            detections = pathlib.Path(tmp) / "detections.csv"
            detections.write_text(
                DETECTION_HEADER + "\n" + detection_row("2013-05-20T19:50:00Z"),
                encoding="utf-8",
            )
            code, _, err = run_cli(rv, ["--detections", str(detections)])
            self.assertEqual(code, 2)
            self.assertIn("no events loaded", err)

    def test_rotation_cli_empty_warnings_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            detections = root / "detections.csv"
            detections.write_text(
                DETECTION_HEADER + "\n" + detection_row("2013-05-20T19:50:00Z"),
                encoding="utf-8",
            )
            warnings = root / "warnings.geojson"
            warnings.write_text('{"type":"FeatureCollection","features":[]}',
                                encoding="utf-8")
            code, _, err = run_cli(rv, ["--detections", str(detections),
                                        "--warnings", str(warnings)])
            self.assertEqual(code, 2)
            self.assertIn("no warning events", err)

    def test_m5_cli_empty_warnings_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            events = root / "events.csv"
            events.write_text(
                mv.JUMP_HEADER + "\n"
                + "2013-05-20T19:50:00Z,JUMP_START,35.3,-97.3,3.0,30.0,1,1\n",
                encoding="utf-8",
            )
            warnings = root / "warnings.geojson"
            warnings.write_text('{"type":"FeatureCollection","features":[]}',
                                encoding="utf-8")
            code, _, _ = run_cli(mv, ["--events", str(events),
                                      "--warnings", str(warnings)])
            self.assertEqual(code, 2)

    def test_sweep_without_truth_or_case_dir_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "cases.json").write_text(json.dumps({"cases": [{
                "id": "case", "radar": "KTLX", "radar_lat": 35.3,
                "radar_lon": -97.3, "radar_elev_m": 389.0,
                "window_start": "2013-05-20T19:00:00Z",
                "window_end": "2013-05-20T21:00:00Z",
            }]}), encoding="utf-8")
            code, _, _ = run_cli(rs, sweep_argv(root / "case",
                                                root / "missing.exe", root / "out"))
            self.assertEqual(code, 2)


class HeaderAndBomTest(unittest.TestCase):
    """P3-11: BOM'd input decodes; missing/renamed/truncated headers raise."""

    def test_bom_spc_header_decodes(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "spc_rpts.csv"
            path.write_text("\ufeff" + SPC_HEADER + spc_row(2000), encoding="utf-8")
            reports = rv.load_reports(path, dt.date(2013, 5, 20))
            self.assertEqual(len(reports), 1)
            self.assertEqual(reports[0].time, dt.datetime(2013, 5, 20, 20, 0, tzinfo=UTC))

    def test_missing_renamed_truncated_spc_header_raises(self):
        for text in ("Time,Fscale,Location,County,State,Lat,Lon\n",
                     "Time,F_Scal,Location,County,State,Lat,Lon\n",
                     "Time,Speed,Location,County,State,Lat,Lon\n"):
            with self.subTest(header=text.splitlines()[0]):
                with tempfile.TemporaryDirectory() as tmp:
                    path = pathlib.Path(tmp) / "spc_rpts.csv"
                    path.write_text(text, encoding="utf-8")
                    with self.assertRaises(ValueError):
                        rv.load_reports(path, dt.date(2013, 5, 20))

    def test_bom_detection_and_jump_headers_decode(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            detections = root / "detections.csv"
            detections.write_text(
                "\ufeff" + DETECTION_HEADER + "\n"
                + detection_row("2013-05-20T19:50:00Z"),
                encoding="utf-8",
            )
            self.assertEqual(len(rv.load_detections(detections, {"TVS"})), 1)
            events = root / "events.csv"
            events.write_text(
                "\ufeff" + mv.JUMP_HEADER + "\n"
                + "2013-05-20T19:50:00Z,JUMP_START,35.3,-97.3,3.0,30.0,1,1\n",
                encoding="utf-8",
            )
            self.assertEqual(len(mv.load_jumps(events)), 1)


class AnonymousIdentifierTest(unittest.TestCase):
    """P3-7: ID-less features get unique anonymous IDs, not one 'None'."""

    def test_id_less_features_are_not_deduped(self):
        payload = {"type": "FeatureCollection", "features": [
            warning_payload("2013-05-20T20:00:00Z", ident=None)["features"][0],
            warning_payload("2013-05-20T20:05:00Z", lat=35.4, ident=None)["features"][0],
        ]}
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "warnings.geojson"
            path.write_text(json.dumps(payload), encoding="utf-8")
            lightning = mv.load_warnings(path, {"TO"})
            rotation = rv.load_warnings(path, {"TO"})
        self.assertEqual(len(lightning), 2)
        self.assertEqual(len({warning.identifier for warning in lightning}), 2)
        self.assertEqual(len(rotation), 2)
        self.assertNotEqual(rotation[0].label, rotation[1].label)


class DefaultsTest(unittest.TestCase):
    """P3-8: defaults match the shipped detector (no ROT, same-sign 0)."""

    def test_default_constants(self):
        self.assertEqual(rv.DEFAULT_KINDS, "TVS,MESO")
        self.assertEqual(rs.DEFAULT_KINDS, "TVS,MESO")
        self.assertIn(0.0, rs.floats(rs.DEFAULT_SAME_SIGN_BOOST))

    def test_cli_default_kinds_exclude_rot(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "detections.csv"
            path.write_text(
                DETECTION_HEADER + "\n"
                + detection_row("2013-05-20T19:50:00Z", kind="ROT", delta_v="16",
                                diameter="17", depth="")
                + detection_row("2013-05-20T19:51:00Z", kind="TVS"),
                encoding="utf-8",
            )
            code, out, _ = run_cli(rv, [
                "--detections", str(path), "--null-case",
                "--window-start", "2013-05-20T19:00:00Z",
                "--window-end", "2013-05-20T21:00:00Z",
            ])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(out)["eligible_detections"], 1)


class CoverageWindowTest(unittest.TestCase):
    """P3-9: jumps outside every declared window are not scored as FAR."""

    def test_disjoint_windows_keep_only_declared_intervals(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            cases_dir = root / "data" / "verification"
            cases_dir.mkdir(parents=True)
            (root / "warnings.geojson").write_text(json.dumps({
                "type": "FeatureCollection",
                "features": [
                    warning_payload("2025-05-16T22:30:00Z", lat=38.0,
                                    lon=-100.0, ident="W1")["features"][0],
                    warning_payload("2025-05-17T04:00:00Z", lat=38.0,
                                    lon=-100.0, ident="W2")["features"][0],
                ],
            }), encoding="utf-8")
            script = root / "emit_jumps.py"
            script.write_text(
                "print('time,kind,latitude,longitude,sigma_level,flash_rate_per_min')\n"
                "print('2025-05-16T22:00:00Z,JUMP_START,38.0,-100.0,3.0,30.0')\n"
                "print('2025-05-16T23:30:00Z,JUMP_START,38.0,-100.0,3.0,30.0')\n"
                "print('2025-05-17T03:00:00Z,JUMP_START,38.0,-100.0,3.0,30.0')\n"
                "print('2025-05-17T03:30:00Z,JUMP_START,38.5,-100.0,3.0,30.0')\n",
                encoding="utf-8",
            )
            cases = cases_dir / "cases.json"
            cases.write_text(json.dumps({"cases": [{
                "id": "case", "glm_dir": "emit_jumps.py",
                "warnings": "warnings.geojson", "phenomena": ["TO"],
                "lead_min": 0, "lead_max": 120, "radius_km": 35,
                "domain_margin_deg": 1.0,
                "coverage_windows": [
                    ["2025-05-16T19:00:00Z", "2025-05-16T23:00:00Z"],
                    ["2025-05-17T02:00:00Z", "2025-05-17T05:00:00Z"],
                ],
            }]}), encoding="utf-8")
            output = root / "out"
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", sys.executable,
                "--output", str(output), "--cell", "0.25", "--min-rate", "8",
                "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 0, err)
            result = json.loads((output / "m5-results.json").read_text(
                encoding="utf-8"))["results"][0]
            # 22:00 hits W1, 03:00 hits W2, 03:30 is an in-window false alarm.
            # 23:30 lies in the gap and must not be scored at all.
            self.assertEqual(result["eligible_jumps"], 3)
            self.assertEqual(result["hits"], 2)
            self.assertEqual(result["false_alarm_jumps"], 1)


class HermeticNullControlTest(unittest.TestCase):
    """P3-10 + integrator: quiet controls run with no data/replayer; non-null fails."""

    def _suite_case(self, root: pathlib.Path, null_case: bool,
                    glm_dir: str) -> pathlib.Path:
        cases_dir = root / "data" / "verification"
        cases_dir.mkdir(parents=True)
        cases = cases_dir / "cases.json"
        cases.write_text(json.dumps({"cases": [{
            "id": "quiet", "glm_dir": glm_dir,
            "null_case": null_case, "expect_no_truth": null_case,
        }]}), encoding="utf-8")
        return cases

    def test_suite_null_case_missing_data_runs_without_replayer(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            cases = self._suite_case(root, True, "data/glm/does-not-exist")
            output = root / "out"
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(output), "--cell", "0.25", "--min-rate", "8",
                "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 0, err)
            payload = json.loads((output / "m5-results.json").read_text(
                encoding="utf-8"))
            result = payload["results"][0]
            self.assertEqual(result["warnings"], 0)
            self.assertEqual(result["hits"], 0)
            self.assertEqual(result["eligible_jumps"], 0)
            self.assertEqual(result["false_alarm_jumps"], 0)
            self.assertEqual((result["pod"], result["far"], result["csi"]),
                             (0.0, 0.0, 0.0))
            self.assertTrue(result["cases"][0]["null_case"])

    def test_suite_nonnull_missing_data_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            cases = self._suite_case(root, False, "data/glm/does-not-exist")
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(root / "out"), "--cell", "0.25",
                "--min-rate", "8", "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 2)
            self.assertIn("replay data missing", err)

    def test_suite_null_case_empty_data_dir_runs_hermetically(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "data" / "glm" / "empty").mkdir(parents=True)
            cases = self._suite_case(root, True, "data/glm/empty")
            output = root / "out"
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(output), "--cell", "0.25", "--min-rate", "8",
                "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 0, err)
            result = json.loads((output / "m5-results.json").read_text(
                encoding="utf-8"))["results"][0]
            self.assertEqual((result["warnings"], result["eligible_jumps"],
                              result["false_alarm_jumps"]), (0, 0, 0))
            self.assertEqual((result["pod"], result["far"], result["csi"]),
                             (0.0, 0.0, 0.0))

    def test_suite_nonnull_empty_data_dir_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "data" / "glm" / "empty").mkdir(parents=True)
            cases = self._suite_case(root, False, "data/glm/empty")
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(root / "out"), "--cell", "0.25",
                "--min-rate", "8", "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 2)
            self.assertIn("replay data missing", err)

    def test_suite_nonnull_missing_replayer_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            glm_dir = root / "data" / "glm"
            glm_dir.mkdir(parents=True)
            (glm_dir / "OR_GLM-L2-LCFA_G16_s20250517180000.nc").write_bytes(b"dummy")
            cases = self._suite_case(root, False, "data/glm")
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(root / "out"), "--cell", "0.25",
                "--min-rate", "8", "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 2)
            self.assertIn("replay failed", err)

    def _sweep_manifest(self, root: pathlib.Path, case_id: str,
                        null_case: bool) -> pathlib.Path:
        case_dir = root / case_id
        case_dir.mkdir()
        (root / "cases.json").write_text(json.dumps({"cases": [{
            "id": case_id, "radar": "KTLX", "radar_lat": 35.3,
            "radar_lon": -97.3, "radar_elev_m": 389.0,
            "window_start": "2013-05-20T19:00:00Z",
            "window_end": "2013-05-20T21:00:00Z",
            "null_case": null_case, "expect_no_truth": null_case,
        }]}), encoding="utf-8")
        return case_dir

    def test_sweep_null_case_missing_volumes_runs_without_replayer(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = self._sweep_manifest(root, "quiet", True)
            output = root / "out"
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing-replay.exe",
                                                  output))
            self.assertEqual(code, 0, err)
            result = json.loads((output / "sweep-results.json").read_text(
                encoding="utf-8"))["results"][0]
            self.assertEqual(result["detections"], 0)
            self.assertEqual(result["null_pod"], 0.0)
            self.assertEqual(result["null_far"], 0.0)
            self.assertEqual(result["null_detections"], 0)
            self.assertTrue(result["null_case"])
            self.assertEqual(
                (output / "detections-meso10-tvs25-ref20-max120-ssb0-mg5-st0-rs15-rh0.0015.csv"
                 ).read_text(encoding="utf-8"),
                DETECTION_HEADER + "\n",
            )

    def test_sweep_nonnull_missing_volumes_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = self._sweep_manifest(root, "case", False)
            (case / "warnings.geojson").write_text(
                json.dumps(warning_payload("2013-05-20T20:00:00Z")),
                encoding="utf-8",
            )
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing-replay.exe",
                                                  root / "out"))
            self.assertEqual(code, 2)
            self.assertIn("no replayable volumes", err)

    def test_sweep_nonnull_missing_replayer_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = self._sweep_manifest(root, "case", False)
            (case / "warnings.geojson").write_text(
                json.dumps(warning_payload("2013-05-20T20:00:00Z")),
                encoding="utf-8",
            )
            (case / "KTLX20130520_190411_V06").write_bytes(b"not a volume")
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing-replay.exe",
                                                  root / "out"))
            self.assertEqual(code, 2)
            self.assertIn("replay failed", err)

    def test_verify_null_cli_with_header_only_detections(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "detections.csv"
            path.write_text(DETECTION_HEADER + "\n", encoding="utf-8")
            code, out, err = run_cli(rv, ["--detections", str(path), "--null-case"])
            self.assertEqual(code, 0, err)
            metrics = json.loads(out)
            self.assertEqual(metrics["events"], 0)
            self.assertEqual(metrics["eligible_detections"], 0)
            self.assertEqual((metrics["pod"], metrics["far"], metrics["csi"]),
                             (0.0, 0.0, 0.0))

    @unittest.skipUnless(os.name == "nt", "fake replayer is a .bat")
    def test_sweep_nonnull_empty_replay_output_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = self._sweep_manifest(root, "case", False)
            (case / "warnings.geojson").write_text(
                json.dumps(warning_payload("2013-05-20T20:00:00Z")),
                encoding="utf-8",
            )
            (case / "KTLX20130520_190411_V06").write_bytes(b"not a volume")
            replay = root / "empty.bat"
            replay.write_text("@echo off\r\necho " + DETECTION_HEADER + "\r\n",
                              encoding="ascii")
            code, _, err = run_cli(rs, sweep_argv(case, replay, root / "out"))
            self.assertEqual(code, 2)
            self.assertIn("no detections", err)

    @unittest.skipUnless(os.name == "nt", "fake replayer is a .bat")
    def test_sweep_nonnull_replay_failure_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case = self._sweep_manifest(root, "case", False)
            (case / "warnings.geojson").write_text(
                json.dumps(warning_payload("2013-05-20T20:00:00Z")),
                encoding="utf-8",
            )
            (case / "KTLX20130520_190411_V06").write_bytes(b"not a volume")
            replay = root / "fail.bat"
            replay.write_text("@echo off\r\nexit /b 3\r\n", encoding="ascii")
            code, _, err = run_cli(rs, sweep_argv(case, replay, root / "out"))
            self.assertEqual(code, 2)
            self.assertIn("replay failed", err)


class ShippedCorpusNullTest(unittest.TestCase):
    """P3-10: the null entries actually shipped in both corpora run hermetically."""

    def _null_case(self, relative: str) -> dict:
        cases = json.loads((ROOT / relative).read_text(encoding="utf-8"))["cases"]
        null_cases = [case for case in cases if case.get("null_case")]
        self.assertEqual(len(null_cases), 1)
        self.assertTrue(null_cases[0].get("expect_no_truth"))
        return null_cases[0]

    def test_shipped_m5_null_case_runs_hermetically(self):
        null_case = self._null_case("data/verification/cases.json")
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            cases = root / "data" / "verification" / "cases.json"
            cases.parent.mkdir(parents=True)
            cases.write_text(json.dumps({"cases": [null_case]}), encoding="utf-8")
            output = root / "out"
            code, _, err = run_cli(suite, [
                "--cases", str(cases), "--replay", str(root / "missing-replay.exe"),
                "--output", str(output), "--cell", "0.25", "--min-rate", "8",
                "--window", "720", "--resolution", "60",
            ])
            self.assertEqual(code, 0, err)
            result = json.loads((output / "m5-results.json").read_text(
                encoding="utf-8"))["results"][0]
            self.assertEqual(result["warnings"], 0)
            self.assertEqual(result["eligible_jumps"], 0)
            self.assertEqual(result["false_alarm_jumps"], 0)
            self.assertEqual((result["pod"], result["far"], result["csi"]),
                             (0.0, 0.0, 0.0))
            self.assertEqual(result["cases"][0]["id"], null_case["id"])
            self.assertTrue(result["cases"][0]["null_case"])

    def test_shipped_rotation_null_case_runs_hermetically(self):
        null_case = self._null_case("data/rotation_cases/cases.json")
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "cases.json").write_text(json.dumps({"cases": [null_case]}),
                                             encoding="utf-8")
            output = root / "out"
            code, _, err = run_cli(rs, sweep_argv(root / null_case["id"],
                                                  root / "missing-replay.exe",
                                                  output))
            self.assertEqual(code, 0, err)
            result = json.loads((output / "sweep-results.json").read_text(
                encoding="utf-8"))["results"][0]
            self.assertEqual(result["detections"], 0)
            self.assertEqual(result["null_detections"], 0)
            self.assertEqual((result["null_pod"], result["null_far"]),
                             (0.0, 0.0))
            self.assertTrue(result["null_case"])


class SweepReuseTest(unittest.TestCase):
    """P3-12: existing detection CSVs are reused unless --force."""

    def _setup(self, root: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path]:
        case = root / "case"
        case.mkdir()
        (case / "warnings.geojson").write_text(
            json.dumps(warning_payload("2013-05-20T20:00:00Z")), encoding="utf-8")
        (case / "KTLX20130520_190411_V06").write_bytes(b"not a volume")
        (root / "cases.json").write_text(json.dumps({"cases": [{
            "id": "case", "radar": "KTLX", "radar_lat": 35.3,
            "radar_lon": -97.3, "radar_elev_m": 389.0,
            "window_start": "2013-05-20T19:00:00Z",
            "window_end": "2013-05-20T21:00:00Z",
        }]}), encoding="utf-8")
        output = root / "out"
        output.mkdir()
        cached = output / (
            "detections-meso10-tvs25-ref20-max120-ssb0-mg5-st0-rs15-rh0.0015.csv")
        cached.write_text(DETECTION_HEADER + "\n"
                          + detection_row("2013-05-20T19:50:00Z"),
                          encoding="utf-8")
        return case, output, cached

    def test_existing_detections_are_reused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case, output, _ = self._setup(root)
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing-replay.exe",
                                                  output))
            self.assertEqual(code, 0, err)
            result = json.loads((output / "sweep-results.json").read_text(
                encoding="utf-8"))["results"][0]
            self.assertEqual(result["detections"], 1)
            self.assertEqual(result["warn_hits"], 1)

    def test_force_ignores_existing_detections(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            case, output, _ = self._setup(root)
            code, _, err = run_cli(rs, sweep_argv(case, root / "missing-replay.exe",
                                                  output, "--force"))
            self.assertEqual(code, 2)
            self.assertIn("replay failed", err)


class PositiveCorpusTest(unittest.TestCase):
    """P3-10: the shipped positive rotation cases still load and score."""

    def test_moore_positive_case_scores(self):
        base = ROOT / "data" / "rotation_cases" / "20130520-ktlx-moore"
        cfg = next(case for case in json.loads(
            (ROOT / "data" / "rotation_cases" / "cases.json").read_text(
                encoding="utf-8"))["cases"] if case["id"] == base.name)
        window = rv.parse_window(cfg["window_start"], cfg["window_end"])
        detections = rv.load_detections(base / "detections-v3.csv",
                                        {"TVS", "MESO"}, window)
        warnings = rv.load_warnings(base / "warnings.geojson", {"TO"}, window)
        reports = rv.load_reports(base / "spc_rpts.csv",
                                  dt.date.fromisoformat(cfg["convective_date"]),
                                  window=window)
        self.assertGreater(len(detections), 0)
        self.assertGreater(len(warnings), 0)
        self.assertGreater(len(reports), 0)
        metrics = rv.verify(detections, warnings, -10, 45, 15)
        self.assertGreater(metrics.hits, 0)


if __name__ == "__main__":
    unittest.main()
