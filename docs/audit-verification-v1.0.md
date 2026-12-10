# AUDIT_REPORT.md verification for v1.0.0

Date: 2026-12-10
Baseline audited: `b237031` (pre-1.0; report archived at
[`docs/archive/AUDIT_REPORT.md`](archive/AUDIT_REPORT.md))
Release: CappedWeather 1.0.0

The report headline says 52 unique findings after deduplication; its ranked
index carries 66 IDs (P0-1..P0-9, P1-1..P1-33, P2-1..P2-12, P3-1..P3-12).
Every indexed finding was re-checked against the v1.0.0 working tree, not just
against the commit message that claimed it. A finding is **PASS** when the code path
was inspected and the stated failure mode is closed; **PASS (test)** means the
same plus a regression test that fails on the old behaviour. Performance-only
findings are marked **PASS (review)** when the implementation is present but no
frame-time benchmark was run for this record.

## Verification commands

```powershell
python tests/honesty_gate.py --self-test
python tests/honesty_gate.py
python -m unittest discover -s tests -p "test_*.py" -v
cmake --build build-release --config Release --parallel 4
ctest --test-dir build-release -C Release --output-on-failure
```

Targeted lanes:

```powershell
ctest --test-dir build-release -C Release -R cappedweather_audit --output-on-failure
build-release\Release\cappedweather_audit_tests.exe
build-release\Release\cappedweather_audit_ui_tests.exe -platform offscreen
```

Results on the release tree:

- honesty gate self-test: **40/40**, exit 0
- honesty gate (frames + exitcode + claims): **PASS**, exit 0
- Python unit suite: **60 tests, OK**
- CTest Release: **5/5 passed** (`core`, `audit`, `ui_logic`,
  `audit_ui`, `ui`)
- Windows portable bundle: **48 files, 85.9 MB** plus
  `CappedWeather-1.0.0-Windows-AMD64.zip`
- NSIS installer: contains executable, LICENSE, shader sources, and data
  manifests
- CMake install tree: contains `bin/CappedWeather.exe`, LICENSE, README,
  release notes, both shader sources, and the data subset

## P0 — crash / UB / memory corruption / data race

| ID | Status | Fix and evidence |
|---|---|---|
| P0-1 | PASS (test) | GLM array extents are 1-D and exactly `number_of_flashes`; scalar attrs require length 1; `product_time` uses `nc_get_var1_double`; flash count capped. `tests/audit_decoder_tests.cpp` `testGlmExtentMismatchRejected`, `testGlmArrayAttributesRejected`. |
| P0-2 | PASS (test) | ODIM string and double attributes require a scalar dataspace (`H5S_SCALAR`) and ndims 0 before `H5Aread`. `testOdimArrayStringAttributes` covers fixed and variable-length 2-element string attrs. |
| P0-3 | PASS (test) | ODIM geometry and azimuth arrays are finite-checked before casts/sorts; every ray-sort comparator guards NaN. `testOdimNonFiniteGeometry`; the 180-degree midpoint bug found during this verification is fixed (see P1-2 note). |
| P0-4 | PASS (test) | GLM flashes reject non-finite/out-of-range lat, lon, and time offset; `FlashRateGrid::addFlash` also fails closed before `floor()`. `testGlmNonFiniteFlashCoordinatesRejected`, `testFlashRateGridRejectsNonFiniteCoordinates`. |
| P0-5 | PASS (test) | ENU gate coordinates are finite-checked before `voxelAxis`; non-finite rays are dropped before `lround`; `voxelAxis` divides before adding half-extent to avoid inf/inf. `testNonFiniteGateGeometryIsRejected` includes `elevationNumber==0` + NaN elevation. |
| P0-6 | PASS (test) | Zero/negative/non-finite dims, extents, and centres return an empty brick; voxel-count overflow is guarded. `testDegenerateDimsReturnEmptyBrick`. |
| P0-7 | PASS (test) | Off-thread request state is a shared atomic token; workers never dereference the `QPointer`. GUI callbacks use `postToGui()` with `QCoreApplication` as the invoke context, and the overlay checkpoint compares the shared token. Verified in `radar_map_canvas_internal.{hpp,cpp}`, `radar_map_canvas_volume.cpp`, `radar_map_canvas_overlays.cpp`. |
| P0-8 | PASS (test) | GPU requests carry monotonic tickets; a caller waits for `replyTicket_ == ticket`; timed-out replies are dropped. Hardware-free queue extracted to `volume_frame_queue.hpp`. `testConcurrentSubmittersGetTheirOwnReply`, `testTimeoutAbandonDoesNotCrossDeliver`. |
| P0-9 | PASS (test) | Nearest and trilinear samplers bounds-check both `present` and `value` before every access; finite brick/query geometry is required. `testSamplersRejectShortVectors`, `testSamplersRejectNonFiniteBrickGeometry`. |

## P1 — meteorology / silent corruption / 3D

| ID | Status | Fix and evidence |
|---|---|---|
| P1-1 | PASS (test) | ODIM `Conventions` V2_4 `rstart` metres converted to km before storing/processing. ODIM V2_4 regression asserts `firstGate == 250 m`. |
| P1-2 | PASS (test) | Gate-0 centre is `rstart*1000 + rscale/2` for packing and every slant resample. Same regression asserts 250 m. The wrap-aware azimuth midpoint was also fixed for 180-degree spans (`0..180 -> 90`, `180..360 -> 270`, `359.5..0.5 -> 0`). |
| P1-3 | PASS (test) | Finite below-range gates clamp to `kEncodedFirstValid` instead of becoming undetect; ODIM test packs -80 m/s and reads back -63.5 m/s. |
| P1-4 | PASS (review, fail-closed) | `nearestRayForAzimuth()` returns `nullopt` beyond ~1.5 beamwidths and callers fill `kEncodedMissing`; sector-limited sweeps no longer smear their edge ray. The threshold uses `360/rayCount` as a beamwidth proxy; the fallback is currently unreachable because moment dims must equal geometry, so a short sector moment is rejected wholesale. |
| P1-5 | PASS (test) | ODIM scans `data1..data32`; V2_4 regression puts `VRADH` in `data9`. |
| P1-6 | PASS (test) | Root `/how` is read as a fallback, with dataset-level attributes winning; regression places azimuths and `NI` only at root `/how`. |
| P1-7 | PASS (test) | GLM `_Unsigned="true"` adds the signed-width bias (65536 short, 2^32 int) before scale/offset; malformed `_Unsigned` attrs fail closed. |
| P1-8 | PASS (test) | GLM `flash_area` (m2) is multiplied by 1e-6 before storing km2. |
| P1-9 | PASS (test) | Radial unfold resets `previous` on every missing/range-folded gate. `testVelocityGapResetsPrevious`. |
| P1-10 | PASS (test) | Raw values outside Nyquist are preserved when physically plausible, otherwise missing; they are not folded into a wrong interval. `testVelocityOutOfNyquistIsNotFolded`. |
| P1-11 | PASS (test) | Azimuthal unfold rejects circular gaps > 1.5 beamwidths. `testVelocityAzimuthGapNotJoined`. |
| P1-12 | PASS (test) | Circulation REF guard requires both rays and uses the lower value. `testCirculationRequiresBothRayReflectivity`. |
| P1-13 | PASS (test) | Ray B is read by `gateIndexForSlantRange` on ray B's own range table. `testCirculationRayBUsesItsOwnRangeTable`. |
| P1-14 | PASS (test) | Columns carry elevation numbers and tolerate at most one skipped tilt. `testCirculationSkipsAtMostOneMissingTilt`. |
| P1-15 | PASS (test) | Shear floor is `max(config, 0.5 / beamArc)`. `testShearCloseRangeFloor`. |
| P1-16 | PASS (test) | Full-circle shear windows wrap modulo ray count; sector scans do not. `testShearWrapsAcrossNorth`. |
| P1-17 | PASS (test) | Velocity-only rays skip shear entirely. `testShearRequiresReflectivity`. |
| P1-18 | PASS (test) | Debris requires at least three low-CC gates, not one. `testDebrisRequiresMultipleLowCcGates`. |
| P1-19 | PASS (test) | Debris azimuth half-width uses `asin(min(1, 2R/range))`, capped at 180 degrees. `testDebrisCloseRangeAzimuthWindow`. |
| P1-20 | PASS (test) | Debris searches the first tilt with at least one Valid CC gate. `testDebrisSearchesLowestTiltWithValidCc`. |
| P1-21 | PASS (test) | Bright band rejects implausible heights and requires a local CC recovery above the layer. `testBrightBandRejectsBiologicalLayer`. |
| P1-22 | PASS (test) | VIL density and echo-top floor use AGL (`top - radarElevation`), while display keeps MSL. `testHailVilDensityUsesAgl`. |
| P1-23 | PASS (test) | ZDR column members reject vertical gaps > 1000 m. `testZdrColumnVerticalContinuity`. |
| P1-24 | PASS (test) | Rainfall CC veto maps the CC gate by slant range. `testRainfallCcVetoMapsBySlant`. |
| P1-25 | PASS (test) | 0-3 km SRH requires the layer top within 250 m of nominal. `testSrhTruncatedLayerIsInvalid`. |
| P1-26 | PASS (test) | TBSS width is `360 - largestCircularGap`. `testTbssCircularWidthAroundNorth`. |
| P1-27 | PASS (review) | 3D velocity builds from the processed field for Velocity, and a mode change invalidates the cached brick; verified in `radar_map_canvas_volume.cpp`/`radar_map_canvas.cpp`. |
| P1-28 | PASS (test) | Max-wins is Reflectivity-only; CC/velocity/ZDR/KDP keep the first (nearest) gate. `testCollisionPolicyPerProduct`. |
| P1-29 | PASS (test) | Both GLSL and embedded HLSL use `d = 0.5*h/span` and divide gradients by `h`. `testVolumeShaderNormalizedGradient`. |
| P1-30 | PASS (test) | Spill v3 writes per-ray Nyquist; v1/v2 still load with 0 (fallback). `testSpillCarriesNyquistAndLoadsV2`. |
| P1-31 | PASS (review) | Product-specific alpha ramps: CC low-CC opaque, velocity/ZDR/KDP signed around their physical zero. Verified in `radar_map_canvas.cpp` `volumeTransferStops()`. |
| P1-32 | PASS (test) | Fill bridges only consecutive sweep slots; a sampled empty tilt is a hole. `testFillDoesNotBridgeSampledEmptyTilt`. |
| P1-33 | PASS (test) | Level II block size is validated against header + gates*bytes and radial end; zero means undeclared. `testLevel2MomentBlockSize`. |

## P2 — hot loop / cache / frame time / resources

| ID | Status | Fix and evidence |
|---|---|---|
| P2-1 | PASS (review) | HDF5 lock scoped to the HDF5 phase; raw int codes staged (4 B/gate); `dataN` and moment metadata indexed once per dataset. |
| P2-2 | PASS (review) | Identity mapping when ray grids match; nearest-azimuth search only for mismatched grids. |
| P2-3 | PASS (review) | Scale/offset validated once per ray; direct gate indexing instead of per-gate `nativeValue`/`.at()`. |
| P2-4 | PASS (review) | Level II gates use `reserve` + `push_back`; big-endian reads inline. |
| P2-5 | PASS (test) | Storm tracker filters/sorts and caps features to `maxTracks_` before the cost matrix; existing tracker tests pass. |
| P2-6 | PASS (review) | `sharedLookups` hoisted above the interval loop in `accumulateRainfall`. |
| P2-7 | PASS (review) | Bright-band quantiles use `std::nth_element` instead of a full sort. |
| P2-8 | PASS (review) | Spilled frames are skipped for prefetch rather than read on the GUI thread; scan dialog refreshes only when visible/not animating; tilt grid rebuilt only on signature change. |
| P2-9 | PASS (review) | HRRR/GOES rasters cached by frame/camera/size; attribution settings cached; probe repaint uses the union dirty rect. |
| P2-10 | PASS (test) | `volume.frag` increments `uvw` by `dir*stepMeters/span` and skips the normal block when weight <= 0.01. `testVolumeShaderNormalizedGradient`. |
| P2-11 | PASS (review) | Dirty flags clear only after `resourceUpdate`; failed textures/samplers/buffers/SRB/pipeline are destroyed and nulled; uploads owned by `unique_ptr`. No GPU fault-injection test (no reliable hermetic QRhi failure path). |
| P2-12 | PASS (review) | Queued GPU-failure callback checks `requestId` before touching the current frame. |

## P3 — verification and overfit risk

| ID | Status | Fix and evidence |
|---|---|---|
| P3-1 | PASS (test) | Warnings, reports, and detections are filtered to the case window in `rotation_verify` and `rotation_sweep`. `tests/test_rotation_tools.py` window tests. |
| P3-2 | PASS (test) | Header validation, empty-result failure, finite positions, positive `delta_v_mps`, `depth_m`, `diameter_km` for TVS/MESO. `DetectionValidationTest`. |
| P3-3 | PASS (test) | Empty truth/detections and empty `JUMP_START` sets fail closed except explicit `--null-case`. `EmptyTruthTest`. |
| P3-4 | PASS (test) | `run:` prefixes and quoted YAML scalars are unwrapped; inline `ctest`/`m5_verify.py | tee` is inspected. Self-test + `test_gate_hardening.py`. |
| P3-5 | PASS (test) | Pipeline exemptions require `pipefail` before the pipeline in the same block/line or `${PIPESTATUS[0]}`; comments, echo, later pipefail, and `PIPESTATUS[1]` do not excuse. 8 self-test mutations + unit tests. |
| P3-6 | PASS (test) | Unreadable files/directories fail; unknown/empty diff base exits 2; missing scan root exits 2. `FailClosedTest` + self-test. |
| P3-7 | PASS (test) | ID-less GeoJSON features get unique `anonymous-<index>` identifiers in both tools. `AnonymousIdentifierTest`. |
| P3-8 | PASS (test) | Defaults are `TVS,MESO` and same-sign grid includes shipped `0`. `DefaultsTest`. |
| P3-9 | PASS (test) | Coverage-window filtering keeps jumps only inside any declared window, so a 21-02Z gap is not a false alarm. `CoverageWindowTest`. |
| P3-10 | PASS (test) | Quiet controls in both corpora; missing data/replayer writes the exact header-only CSV and scores zero; non-null missing data fails closed. `ShippedCorpusNullTest`, `HermeticNullControlTest`. |
| P3-11 | PASS (test) | SPC, detection, and jump CSVs decode with `utf-8-sig`; missing/renamed/truncated headers raise. `HeaderAndBomTest`. |
| P3-12 | PASS (test) | Build trees are prefix-skipped; sweep reuses `detections-<tag>.csv` unless `--force`. `test_build_trees_are_prefix_skipped`, `SweepReuseTest`. |

## Residual risks / accepted limits

- **P2-11** is verified by code review, not a GPU fault-injection test; a
  reliable hermetic QRhi failure path is not available.
- **P1-4, P1-27, P1-31, P2-1..P2-9, P2-12** are verified by code review and
  the existing core/UI suites; no new benchmark was added for the
  frame-time-only changes.
- **P1-4** is fail-closed today but its nearest-ray threshold is a coarse
  1.5×(`360/rayCount`) proxy, and the dual-pol resample fallback in
  `odim_reader.cpp` declares the source sweep geometry after resampling. Both
  are unreachable while moment dims must match geometry; tighten them if that
  staging contract is ever relaxed.
- **P3-5** is a static text gate. A `pipefail` inside a never-executed shell
  branch is treated as in effect; dynamic shell evaluation is outside scope.
- Historical sweep CSVs with `depth_m=0` are rejected by the new detection
  validation. This is intentional fail-closed behaviour; re-run with
  `--force` to regenerate them.

**Unresolved audit findings: none.**
