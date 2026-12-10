#!/usr/bin/env python3
"""Score rotation detections against TOR warnings and/or SPC tornado reports.

Mirrors tools/m5_verify.py semantics so rotation numbers are directly
comparable to the lightning-jump validation in docs/archive/validation-2025-05-16.md:
POD / FAR / CSI + lead-time distribution.

Detection CSV (from tools/rotation_replay --csv):
  volume_time,volume_file,kind,lat,lon,delta_v_mps,diameter_km,depth_m,tilts

Truth sources (either or both):
  --warnings data/rotation_cases/<id>/warnings.geojson  (via tools/fetch_verification_truth.py, phenomena TO)
  --reports  data/rotation_cases/<id>/spc_rpts.csv      (SPC filtered reports, --report-kind selects
     tornado/wind/hail section; hail honors --min-size-in, inches)
  --convective-date YYYY-MM-DD  (needed to resolve SPC HHMM times; 12Z boundary like the app)

Matching:
  A truth event (warning issue time / report time) is a HIT when at least one
  unmatched detection of an allowed --kinds set falls within --radius-km and
  the detection time is within [lead-min, lead-max] minutes BEFORE the event.
  Earliest unmatched precursor wins (same rule as m5_verify).

Examples:
  python tools/rotation_verify.py --detections data/rotation_cases/20130520-ktlx-moore/detections.csv --reports data/rotation_cases/20130520-ktlx-moore/spc_rpts.csv --convective-date 2013-05-20
  python tools/rotation_verify.py --detections out.csv --warnings warnings.geojson --phenomena TO --kinds TVS,MESO --radius-km 15
"""

from __future__ import annotations

import argparse
import csv
import datetime as dt
import json
import math
import pathlib
import statistics
from dataclasses import asdict, dataclass

UTC = dt.timezone.utc

# Exact header tools/rotation_replay --csv writes; also the header used when a
# quiet control has no replayable volumes and must be scored as zero detections.
DETECTION_HEADER = (
    "volume_time,volume_file,kind,lat,lon,delta_v_mps,diameter_km,depth_m,tilts,"
    "min_cc,max_ref_dbz"
)
DETECTION_KEY_COLUMNS = ("volume_time", "kind", "lat", "lon")
DETECTION_PHYSICAL_COLUMNS = ("delta_v_mps", "depth_m", "diameter_km")
DEFAULT_KINDS = "TVS,MESO"


@dataclass(frozen=True)
class Detection:
    time: dt.datetime
    kind: str
    lat: float
    lon: float


@dataclass(frozen=True)
class Event:
    time: dt.datetime
    label: str
    lat: float | None
    lon: float | None
    poly: list[list[tuple[float, float]]] | None  # lon/lat rings for warnings


@dataclass
class Metrics:
    events: int
    hits: int
    misses: int
    eligible_detections: int
    hit_detections: int
    false_alarm_detections: int
    pod: float
    far: float
    csi: float
    lead_min: float | None
    lead_median: float | None
    lead_max: float | None


def parse_time(value: str) -> dt.datetime:
    parsed = dt.datetime.fromisoformat(value.replace("Z", "+00:00"))
    return (parsed if parsed.tzinfo else parsed.replace(tzinfo=UTC)).astimezone(UTC)


def parse_window(start: str | None, end: str | None) -> tuple[dt.datetime | None, dt.datetime | None]:
    window_start = parse_time(start) if start else None
    window_end = parse_time(end) if end else None
    if window_start is not None and window_end is not None and window_start >= window_end:
        raise ValueError("window start must be before window end")
    return window_start, window_end


def in_window(when: dt.datetime, window: tuple[dt.datetime | None, dt.datetime | None]) -> bool:
    start, end = window
    return (start is None or when >= start) and (end is None or when < end)


def _detection_float(row: dict, field: str, path: pathlib.Path, line: int,
                     required: bool) -> float | None:
    raw = str(row.get(field, "")).strip()
    if not raw:
        if required:
            raise ValueError(f"{path}:{line}: missing {field} for a TVS/MESO detection")
        return None
    try:
        value = float(raw)
    except ValueError:
        raise ValueError(f"{path}:{line}: invalid {field} {raw!r}") from None
    if not math.isfinite(value):
        raise ValueError(f"{path}:{line}: non-finite {field} {raw!r}")
    if value < 0.0:
        raise ValueError(f"{path}:{line}: negative {field} {value:g}")
    return value


def load_detections(path: pathlib.Path, kinds: set[str],
                    window: tuple[dt.datetime | None, dt.datetime | None] = (None, None),
                    allow_empty: bool = False) -> list[Detection]:
    out = []
    # utf-8-sig: a BOM must not hide the header from DictReader.
    with path.open(newline="", encoding="utf-8-sig") as stream:
        reader = csv.DictReader(stream)
        fieldnames = [str(name).strip() for name in (reader.fieldnames or [])]
        missing = [column for column in DETECTION_KEY_COLUMNS if column not in fieldnames]
        if kinds & {"TVS", "MESO"}:
            missing += [column for column in DETECTION_PHYSICAL_COLUMNS
                        if column not in fieldnames]
        if missing:
            raise ValueError(
                f"{path}: missing detection column(s): {', '.join(missing)}"
            )
        for line, row in enumerate(reader, 2):
            kind = str(row.get("kind") or "").strip().upper()
            if kinds and kind not in kinds:
                continue
            try:
                when = parse_time(str(row.get("volume_time") or ""))
                lat, lon = float(str(row.get("lat") or "")), float(str(row.get("lon") or ""))
            except (ValueError, TypeError) as exc:
                raise ValueError(f"{path}:{line}: invalid detection row: {exc}") from None
            if not (math.isfinite(lat) and math.isfinite(lon)
                    and -90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
                raise ValueError(f"{path}:{line}: invalid detection position {lat:g},{lon:g}")
            required = kind in ("TVS", "MESO")
            if required:
                delta_v = _detection_float(row, "delta_v_mps", path, line, True)
                depth = _detection_float(row, "depth_m", path, line, True)
                diameter = _detection_float(row, "diameter_km", path, line, True)
                if delta_v is None or delta_v <= 0.0:
                    raise ValueError(
                        f"{path}:{line}: {kind} delta_v_mps must be a cyclonic (positive) value"
                    )
                if depth is None or depth <= 0.0:
                    raise ValueError(f"{path}:{line}: {kind} depth_m must be positive")
                if diameter is None or diameter <= 0.0:
                    raise ValueError(f"{path}:{line}: {kind} diameter_km must be positive")
            else:
                for field in DETECTION_PHYSICAL_COLUMNS:
                    _detection_float(row, field, path, line, False)
            out.append(Detection(when, kind, lat, lon))
    if not out and not allow_empty:
        raise ValueError(f"{path}: no detections for kinds {','.join(sorted(kinds))}")
    detections = sorted((d for d in out if in_window(d.time, window)), key=lambda d: d.time)
    if not detections and not allow_empty:
        raise ValueError(f"{path}: no detections inside the requested window")
    return detections


def geometry_polygons(geometry: dict) -> list[list[tuple[float, float]]]:
    kind = geometry.get("type")
    coords = geometry.get("coordinates") or []
    raw = [coords] if kind == "Polygon" else coords if kind == "MultiPolygon" else []
    return [[(float(p[0]), float(p[1])) for p in poly[0]] for poly in raw if poly and poly[0]]


def _feature_identifier(feature: dict, properties: dict, index: int) -> str:
    ident = feature.get("id")
    if ident is None or not str(ident).strip():
        ident = properties.get("product_id")
    if ident is None or not str(ident).strip():
        return f"anonymous-{index}"
    return str(ident).strip()


def load_warnings(path: pathlib.Path, phenomena: set[str],
                  window: tuple[dt.datetime | None, dt.datetime | None] = (None, None)
                  ) -> list[Event]:
    payload = json.loads(path.read_text(encoding="utf-8"))
    out, seen = [], set()
    for index, feat in enumerate(payload.get("features", [])):
        props = feat.get("properties") or {}
        if str(props.get("phenomena", "")).upper() not in phenomena:
            continue
        ident = _feature_identifier(feat, props, index)
        if ident in seen:
            continue
        issue = props.get("issue") or props.get("polygon_begin")
        polys = geometry_polygons(feat.get("geometry") or {})
        if not issue or not polys:
            continue
        seen.add(ident)
        issued = parse_time(issue)
        if not in_window(issued, window):
            continue
        out.append(Event(issued, f"{props.get('phenomena')} {ident[-12:]}",
                         None, None, polys))
    return sorted(out, key=lambda e: e.time)


def load_reports(path: pathlib.Path, convective_date: dt.date,
                 report_kind: str = "tornado", min_size_in: float = 0.0,
                 window: tuple[dt.datetime | None, dt.datetime | None] = (None, None)
                 ) -> list[Event]:
    """SPC yymmdd_rpts.csv block reader (tornado / wind / hail sections).

    Tornado block starts at Time,F_Scale (pre-2012: Time,F-Scale) and ends at
    the next Time,Speed header; wind runs to Time,Size; hail runs to EOF.
    Hail rows carry a Size column in inches; --min-size-in filters sub-severe.
    """
    if report_kind not in ("tornado", "wind", "hail"):
        raise ValueError(f"unknown report kind {report_kind!r}")
    # Decode with utf-8-sig: SPC files can carry a BOM before the first header.
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    # Tornado starts at Time,F_Scale (pre-2012: Time,F-Scale); each block ends
    # at the next section header. A missing requested header must fail loudly.
    tornado_idx = next((i for i, line in enumerate(lines)
                        if line.startswith("Time,F_Scale") or line.startswith("Time,F-Scale")), -1)
    wind_idx = next((i for i, line in enumerate(lines) if line.startswith("Time,Speed")), -1)
    hail_idx = next((i for i, line in enumerate(lines) if line.startswith("Time,Size")), -1)
    starts = {"tornado": tornado_idx, "wind": wind_idx, "hail": hail_idx}
    start = starts[report_kind]
    if start < 0:
        raise ValueError(f"{path}: missing SPC {report_kind} section header")
    if report_kind == "tornado":
        later = [index for index in (wind_idx, hail_idx) if index > start]
        end = min(later) if later else len(lines)
    elif report_kind == "wind":
        end = hail_idx if hail_idx > start else len(lines)
    else:
        end = len(lines)
    if start >= end:
        return []
    out = []
    reader = csv.DictReader(lines[start:end])
    for row in reader:
        try:
            hhmm = int(str(row.get("Time", "")).strip())
            lat, lon = float(row.get("Lat", "")), float(row.get("Lon", ""))
        except (ValueError, TypeError):
            continue
        if not (0 <= hhmm <= 2359 and hhmm % 100 < 60):
            continue
        if report_kind == "hail" and min_size_in > 0.0:
            try:
                size = float(str(row.get("Size", "")).strip())
            except (ValueError, TypeError):
                continue
            if size < min_size_in:
                continue
        day = convective_date + (dt.timedelta(days=1) if hhmm < 1200 else dt.timedelta(0))
        t = dt.datetime(day.year, day.month, day.day, hhmm // 100, hhmm % 100, tzinfo=UTC)
        if not in_window(t, window):
            continue
        out.append(Event(t, f"{row.get('Location','')} {row.get('State','')} {hhmm:04d}",
                         lat, lon, None))
    return sorted(out, key=lambda e: e.time)


def haversine_km(a_lat: float, a_lon: float, b_lat: float, b_lon: float) -> float:
    r = 6371.0
    p1, p2 = math.radians(a_lat), math.radians(b_lat)
    dp, dl = p2 - p1, math.radians(b_lon - a_lon)
    h = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * r * math.asin(math.sqrt(h))


def point_in_ring(lon: float, lat: float, ring: list[tuple[float, float]]) -> bool:
    inside, j = False, len(ring) - 1
    for i, (xi, yi) in enumerate(ring):
        xj, yj = ring[j]
        if (yi > lat) != (yj > lat):
            if lon < (xj - xi) * (lat - yi) / ((yj - yi) or 1e-12) + xi:
                inside = not inside
        j = i
    return inside


def dist_to_event_km(det: Detection, ev: Event) -> float:
    if ev.poly:
        best = math.inf
        for ring in ev.poly:
            if point_in_ring(det.lon, det.lat, ring):
                return 0.0
            for i, p in enumerate(ring):
                q = ring[(i + 1) % len(ring)]
                # local equirectangular segment distance
                sx = 111.195 * math.cos(math.radians(det.lat))
                ax, ay = (p[0] - det.lon) * sx, (p[1] - det.lat) * 111.195
                bx, by = (q[0] - det.lon) * sx, (q[1] - det.lat) * 111.195
                dx, dy = bx - ax, by - ay
                t = max(0.0, min(1.0, -(ax * dx + ay * dy) / (dx * dx + dy * dy or 1e-12)))
                best = min(best, math.hypot(ax + t * dx, ay + t * dy))
        return best
    assert ev.lat is not None and ev.lon is not None
    return haversine_km(det.lat, det.lon, ev.lat, ev.lon)


def verify(dets: list[Detection], events: list[Event], lead_min: float = 0.0,
           lead_max: float = 45.0, radius_km: float = 15.0,
           null_case: bool = False) -> Metrics:
    if not events:
        if not null_case:
            raise ValueError("event set is empty")
        # Quiet control: there is no truth to hit; every eligible detection is
        # a false alarm and POD is undefined (reported as 0 for a stable JSON shape).
        false_alarms = len(dets)
        return Metrics(0, 0, 0, len(dets), 0, false_alarms, 0.0,
                       false_alarms / len(dets) if dets else 0.0, 0.0,
                       None, None, None)
    if not dets:
        raise ValueError("detection set is empty")
    first = min(e.time for e in events) - dt.timedelta(minutes=lead_max)
    last = max(e.time for e in events) - dt.timedelta(minutes=lead_min)
    eligible = [d for d in dets if first <= d.time <= last]
    used: set[int] = set()
    leads: list[float] = []
    for ev in events:
        cands = []
        for i, d in enumerate(eligible):
            if i in used:
                continue
            lead = (ev.time - d.time).total_seconds() / 60.0
            if lead_min <= lead <= lead_max and dist_to_event_km(d, ev) <= radius_km:
                cands.append((d.time, i, lead))
        if cands:
            _, i, lead = min(cands)
            used.add(i)
            leads.append(lead)
    hits, misses = len(leads), len(events) - len(leads)
    fa = len(eligible) - len(used)
    return Metrics(len(events), hits, misses, len(eligible), len(used), fa,
                   hits / len(events), fa / len(eligible) if eligible else 0.0,
                   hits / (hits + misses + fa) if hits + misses + fa else 0.0,
                   min(leads) if leads else None,
                   statistics.median(leads) if leads else None,
                   max(leads) if leads else None)


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--detections", type=pathlib.Path, required=True)
    p.add_argument("--warnings", type=pathlib.Path)
    p.add_argument("--reports", type=pathlib.Path)
    p.add_argument("--convective-date")
    p.add_argument("--phenomena", default="TO")
    p.add_argument("--kinds", default=DEFAULT_KINDS)
    p.add_argument("--report-kind", default="tornado", choices=("tornado", "wind", "hail"),
                   help="which SPC report section --reports scores")
    p.add_argument("--min-size-in", type=float, default=0.0,
                   help="hail reports below this size (inches) are dropped from truth")
    p.add_argument("--lead-min", type=float, default=0.0)
    p.add_argument("--lead-max", type=float, default=45.0)
    p.add_argument("--radius-km", type=float, default=15.0)
    p.add_argument("--radar", default=None,
                   help="LAT,LON filter: keep only SPC reports within --max-range-km of the radar")
    p.add_argument("--max-range-km", type=float, default=150.0)
    p.add_argument("--window-start", default=None,
                   help="ISO UTC start of the replay window (inclusive)")
    p.add_argument("--window-end", default=None,
                   help="ISO UTC end of the replay window (exclusive)")
    p.add_argument("--null-case", action="store_true",
                   help="explicit quiet control: allow empty truth/detections and score FAR only")
    p.add_argument("--json-out", type=pathlib.Path)
    args = p.parse_args()
    try:
        window = parse_window(args.window_start, args.window_end)
    except ValueError as exc:
        p.error(str(exc))
    kinds = {k.strip().upper() for k in args.kinds.split(",") if k.strip()}
    dets = load_detections(args.detections, kinds, window, allow_empty=args.null_case)
    events: list[Event] = []
    if args.warnings:
        loaded = load_warnings(args.warnings,
                               {s.strip().upper() for s in args.phenomena.split(",") if s.strip()},
                               window)
        if not loaded and not args.null_case:
            p.error(f"no warning events loaded from {args.warnings}")
        events += loaded
    if args.reports:
        if not args.convective_date:
            p.error("--convective-date is required with --reports")
        cd = dt.date.fromisoformat(args.convective_date)
        loaded = load_reports(args.reports, cd, args.report_kind, args.min_size_in, window)
        if not loaded and not args.null_case:
            p.error(f"no SPC {args.report_kind} reports loaded from {args.reports}")
        events += loaded
    if args.radar:
        try:
            rlat, rlon = (float(x) for x in args.radar.split(","))
        except ValueError:
            p.error("--radar must be LAT,LON")
        before = len(events)
        kept = []
        for ev in events:
            if ev.poly is not None:
                # Domain-filter warnings too: a polygon hundreds of km from
                # the radar (Mayfield had 80 spanning 4 states) can never be
                # matched by single-radar detections and only deflates POD.
                # Keep it when any vertex is within range (elongated tracks).
                inside = False
                for ring in ev.poly:
                    for lon, lat in ring:
                        if haversine_km(rlat, rlon, lat, lon) <= args.max_range_km:
                            inside = True
                            break
                    if inside:
                        break
                if inside:
                    kept.append(ev)
                continue
            if ev.lat is not None and haversine_km(rlat, rlon, ev.lat, ev.lon) <= args.max_range_km:
                kept.append(ev)
        events = kept
        print(f"radar filter: {before} -> {len(events)} events within "
              f"{args.max_range_km:g} km", flush=True)
    if not events and not args.null_case:
        p.error("no events loaded (pass --warnings and/or --reports, or --null-case)")
    events.sort(key=lambda e: e.time)
    m = verify(dets, events, args.lead_min, args.lead_max, args.radius_km,
               null_case=args.null_case)
    print(json.dumps(asdict(m), indent=2))
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(asdict(m), indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
