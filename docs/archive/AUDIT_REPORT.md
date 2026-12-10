# CappedWeather Red-Team Audit

**Date:** 2026-12-10  
**Repository:** `C:\Users\brawl\Documents\CappedWeather`  
**Baseline:** `b237031` plus the uncommitted working-tree changes (`CMakeLists.txt`, `src/app/volume_canvas.cpp`, deleted probe tools).  
**Method:** 16 concurrent subagents — 4 shards × 4 adversarial personas (radar meteorologist, C++/GLSL memory & concurrency, frame-time/cache, chaos fuzzer & anti-overfit).  
**Read-only:** No source files were changed during the audit. This report is the only file written, at the user's request.

---

## Executive summary

The raw subagent corpus contained roughly 140 findings. After deduplication and line-by-line verification, **52 unique actionable issues** remain:

| Severity | Count | Meaning |
|---|---:|---|
| **P0** | 9 | Crash, undefined behavior, memory corruption, or real data race |
| **P1** | 24 | Broken meteorology, silent data corruption, or wrong rendered data |
| **P2** | 14 | Hot-loop/cache/UI-frame-time bottlenecks and resource leaks |
| **P3** | 12 | Verification weakness, overfit risk, or gate that can silently pass |

**Highest-risk themes**

1. **Decoder trust boundaries are too loose.** HDF5/netCDF lengths and dataspaces are trusted; malformed ODIM/GLM files can overrun heap/stack buffers or feed NaN into integer casts and `std::sort`.
2. **Non-finite geometry is not rejected at the reader.** NaN `nbins`, `nrays`, `rstart`, `startazA`, and `stopazA` reach UB in several layers.
3. **The 3D volume path has concurrency and data-model defects.** A `QPointer` is dereferenced off-thread, the GPU frame queue can return the wrong frame to the wrong caller, and velocity/CC collision policy is meteorologically wrong.
4. **Several meteorological algorithms use the wrong datum or range table.** VIL density uses MSL instead of AGL; circulation compares adjacent rays on different range tables; rainfall applies CC at the reflectivity gate index.
5. **Verification can pass empty or overfit runs.** Empty detections/truth, window-free SPC scoring, positive-only cases, and honesty-gate substring exemptions all produce green results.

---

## Ranked finding index

| ID | Sev | Area | Location | One-line finding |
|---|---|---|---|---|
| P0-1 | P0 | GLM | `src/core/glm_l2_reader.cpp:89,143,159` | netCDF variable extent can overrun heap/stack |
| P0-2 | P0 | ODIM | `src/core/odim_reader.cpp:154-177` | string attribute dataspace not checked → heap overflow |
| P0-3 | P0 | ODIM | `src/core/odim_reader.cpp:286-292,351-352,380` | NaN geometry reaches `size_t`/`llround`/`std::sort` |
| P0-4 | P0 | GLM | `src/core/glm_l2_reader.cpp:164-173` → `src/core/flash_rate_grid.cpp:21-22` | NaN flash lat/lon cast to `int` (UB) |
| P0-5 | P0 | Volume | `src/core/volume_brick.cpp:139-142` | NaN ENU coordinates cast to voxel index (UB) |
| P0-6 | P0 | Volume | `src/core/volume_brick.cpp:79` | zero/negative brick dimensions → clamp UB/OOB |
| P0-7 | P0 | UI/3D | `src/app/radar_map_canvas.cpp:5797-5804` | `QPointer` dereferenced on worker thread → UAF |
| P0-8 | P0 | UI/3D | `src/app/volume_canvas.cpp:937-960,979-988` | concurrent submitters can receive the wrong reply |
| P0-9 | P0 | Volume | `src/core/volume_brick.cpp:217,245-256` | samplers index `present`/`value` without size checks |
| P1-1 | P1 | ODIM | `src/core/odim_reader.cpp:337,551` | V2_4 `rstart` metres treated as km (1000×) |
| P1-2 | P1 | ODIM | `src/core/odim_reader.cpp:550-555,601,649` | bin start edge used as gate centre (½-bin shift) |
| P1-3 | P1 | ODIM | `src/core/odim_reader.cpp:408` | finite below-range values become `undetect` |
| P1-4 | P1 | ODIM | `src/core/odim_reader.cpp:252-268,595` | sector-limited sweep replicated from edge ray |
| P1-5 | P1 | ODIM | `src/core/odim_reader.cpp:296` | `data9+` moments silently ignored |
| P1-6 | P1 | ODIM | `src/core/odim_reader.cpp:345` | root-level `/how` ignored |
| P1-7 | P1 | GLM | `src/core/glm_l2_reader.cpp:89-113` | `_Unsigned="true"` ignored |
| P1-8 | P1 | GLM | `src/core/glm_l2_reader.cpp:173` | `flash_area` m² stored as km² |
| P1-9 | P1 | Velocity | `src/core/velocity_processing.cpp:40-67` | `previous` held across missing gates |
| P1-10 | P1 | Velocity | `src/core/velocity_processing.cpp:46-64` | raw >Nyquist folded to wrong interval |
| P1-11 | P1 | Velocity | `src/core/velocity_processing.cpp:80-85` | azimuthal pass joins across missing sectors |
| P1-12 | P1 | Circulation | `src/core/circulation_detector.cpp:37-55` | max REF of two rays bypasses echo guard |
| P1-13 | P1 | Circulation | `src/core/circulation_detector.cpp:102-107,129-131` | rayB compared on rayA range table |
| P1-14 | P1 | Circulation | `src/core/circulation_detector.cpp:209-235` | couplets merge across missing tilts |
| P1-15 | P1 | Shear | `src/core/shear_grid.cpp:95,117` | close-range noise becomes shear |
| P1-16 | P1 | Shear | `src/core/shear_grid.cpp:86-88` | no 0/360 wrap |
| P1-17 | P1 | Shear | `src/core/shear_grid.cpp:62-82` | velocity-only rays skip REF guard |
| P1-18 | P1 | Debris | `src/core/debris_detector.cpp:127-146` | one low-CC gate becomes TDS |
| P1-19 | P1 | Debris | `src/core/debris_detector.cpp:55-58` | 12° window misses close-range disc |
| P1-20 | P1 | Debris | `src/core/debris_detector.cpp:33-38` | lowest CC tilt may be all NODATA |
| P1-21 | P1 | Bright band | `src/core/bright_band.cpp:55-74` | bio/AP layer can set melting level |
| P1-22 | P1 | Hail | `src/core/hail_detector.cpp:32,63-68` | VIL density denominator is MSL, not AGL |
| P1-23 | P1 | ZDR | `src/core/zdr_column.cpp:107-110` | depth without vertical continuity |
| P1-24 | P1 | Rainfall | `src/core/derived_products.cpp:1041-1052` | CC veto uses REF gate index |
| P1-25 | P1 | SRH | `src/core/srh.cpp:63-73` | truncated layer labelled 0–3 km |
| P1-26 | P1 | TBSS | `src/core/tbss_detector.cpp:210-219` | azimuth width not circular |
| P1-27 | P1 | 3D | `src/app/radar_map_canvas.cpp:5836` | 3D velocity built from raw folded gates |
| P1-28 | P1 | 3D | `src/core/volume_brick.cpp:156-162` | max-wins for CC/velocity/ZDR |
| P1-29 | P1 | 3D | `src/app/shaders/volume.frag:86-91`; `src/app/volume_canvas.cpp:161-166` | metres added to normalized `uvw` |
| P1-30 | P1 | Spill | `src/core/volume_spill.cpp:90-119,165-168` | Nyquist omitted from spill format |
| P1-31 | P1 | 3D | `src/app/radar_map_canvas.cpp:1958-1963` | alpha ramp hides low CC |
| P1-32 | P1 | 3D | `src/core/volume_brick.cpp:183` | fill bridges across measured-clear layers |
| P1-33 | P1 | Level II | `src/core/level2_decoder.cpp:283` | moment block size ignored |
| P2-1 | P2 | ODIM | `src/core/odim_reader.cpp:431,195,270` | HDF5 lock/staging/rescan costs |
| P2-2 | P2 | ODIM | `src/core/odim_reader.cpp:595` | O(rays²) nearest-azimuth search |
| P2-3 | P2 | Velocity | `src/core/velocity_processing.cpp:41` | per-gate `nativeValue` + `.at()` |
| P2-4 | P2 | Level II | `src/core/level2_decoder.cpp:302` | zero-fill then rewrite every gate |
| P2-5 | P2 | Storm tracker | `src/core/storm_tracker.cpp:170-211` | uncapped feature matrix / O(n³) |
| P2-6 | P2 | Derived | `src/core/derived_products.cpp:886` | lookup cache rebuilt per interval |
| P2-7 | P2 | Bright band | `src/core/bright_band.cpp:85` | full sort for three quantiles |
| P2-8 | P2 | UI | `src/app/main_window.cpp:3650,3739,5239` | synchronous spill/scan/tilt work per tick |
| P2-9 | P2 | UI | `src/app/radar_map_canvas.cpp:3234,3294,5627,6526` | full-grid/full-widget repaint paths |
| P2-10 | P2 | Shader | `src/app/shaders/volume.frag:68-70,86-91` | redundant `uvw` + 7 fetches per shaded step |
| P2-11 | P2 | Volume | `src/app/volume_canvas.cpp:473,534,541` | dirty flags/resource failures/leaks |
| P2-12 | P2 | UI/3D | `src/app/radar_map_canvas.cpp:5907` | stale GPU failure marks current frame |
| P3-1 | P3 | Verify | `tools/rotation_sweep.py:80` | SPC truth not window-filtered |
| P3-2 | P3 | Verify | `tools/rotation_verify.py:80-92` | empty/bad detections score as zero |
| P3-3 | P3 | Verify | `tools/rotation_sweep.py:118`; `tools/m5_verify.py:183` | empty truth/detections still pass |
| P3-4 | P3 | Gate | `tests/honesty_gate.py:217` | test-command regex misses documented forms |
| P3-5 | P3 | Gate | `tests/honesty_gate.py:277,286` | `pipefail`/`PIPESTATUS` substring exemptions |
| P3-6 | P3 | Gate | `tests/honesty_gate.py:105,410` | unreadable file / unknown base silently passes |
| P3-7 | P3 | Verify | `tools/rotation_verify.py:109`; `tools/m5_verify.py:83` | ID-less features dedupe to `"None"` |
| P3-8 | P3 | Verify | `tools/rotation_verify.py:250`; `tools/rotation_sweep.py:40` | ROT/same-sign defaults not shipped config |
| P3-9 | P3 | Verify | `data/verification/cases.json:12-15` | disjoint windows gap counted as FAR |
| P3-10 | P3 | Verify | `data/rotation_cases/cases.json`; `data/verification/cases.json` | positive-only corpora |
| P3-11 | P3 | Verify | `tools/rotation_verify.py:143` | missing SPC header silently drops truth |
| P3-12 | P3 | Gate | `tests/honesty_gate.py:115`; `tools/rotation_sweep.py:109` | build dirs scanned / no sweep reuse |

---

## P0 — Crash, UB, memory corruption, data race

### P0-1 — GLM netCDF extents can overrun heap and stack

- **Locations:** `src/core/glm_l2_reader.cpp:89`, `:96-102`, `:143`, `:159`
- **Trigger:** A GLM LCFA file where `flash_lat`, `flash_lon`, `flash_time_offset_of_first_event`, `flash_energy`, `flash_area`, or `flash_id` has a declared length larger than `number_of_flashes`; or `scale_factor`/`add_offset`/`_FillValue` is an array; or `product_time` is not scalar.
- **Impact:** `readVarScaled()` allocates `count` doubles, then `nc_get_var_double()` writes the variable’s full extent. `nc_get_var_int()` does the same for `flash_id`. `nc_get_att_double()` writes the attribute’s full length into one `double`. This is a heap or stack overwrite from an untrusted file.
- **Fix:** Before every whole-array read, require `nc_inq_varndims == 1` and `nc_inq_dimlen == count`. Require `nc_inq_attlen == 1` for scalar attributes. Read `product_time` with `nc_get_var1_double`.

### P0-2 — ODIM string attribute dataspace not checked

- **Location:** `src/core/odim_reader.cpp:154-177`
- **Trigger:** An ODIM file whose `what/quantity` or any other string attribute read by `readAttrString()` is a 2+-element fixed-length or variable-length string array.
- **Impact:** For a fixed-length array, `H5Aread` writes `element_size * count` bytes into a `std::string` of `element_size` bytes. For a variable-length array, it writes multiple `char*` pointers into one `char*`. Heap/stack overflow.
- **Fix:** Open the attribute dataspace and reject `H5Sget_simple_extent_ndims(space) != 0` before reading.

### P0-3 — Non-finite ODIM geometry reaches integer casts and sort comparators

- **Locations:** `src/core/odim_reader.cpp:286-292`, `:351-352`, `:380`; downstream sorts include `src/core/velocity_processing.cpp:74`, `src/core/circulation_detector.cpp:76`, `src/core/derived_products.cpp:103`, `src/core/shear_grid.cpp:40`.
- **Trigger:** `where/nbins = NaN`, `where/nrays = NaN`, `where/rstart = NaN/Inf`, or `how/startazA`/`how/stopazA` containing NaN/Inf.
- **Impact:** NaN passes the `<`/`>` range checks. `static_cast<std::size_t>(NaN)` and `llround(NaN)` are undefined. NaN azimuths violate strict weak ordering in `std::sort`, which is UB and can read/write past the range.
- **Fix:** Finite-check `elevation`, `nbins`, `nrays`, `rstart`, and `rscale` before use. Reject non-finite values in `readAttrDoubleArray()`. Add finite guards to every ray-sort comparator.

### P0-4 — GLM non-finite flash coordinates reach `int` casts

- **Locations:** `src/core/glm_l2_reader.cpp:164-173`; `src/core/flash_rate_grid.cpp:21-22`
- **Trigger:** `flash_lat`/`flash_lon` contains NaN or Inf; the fill check is an equality test and NaN never equals the fill value.
- **Impact:** `FlashRateGrid::addFlash()` does `static_cast<int>(std::floor(NaN))`, which is UB. A hostile or corrupted GLM file can crash or corrupt the cell map.
- **Fix:** Reject non-finite or out-of-range latitude/longitude/time offset before creating a `LightningFlash`.

### P0-5 — NaN ENU coordinates in `buildVolumeBrick`

- **Location:** `src/core/volume_brick.cpp:139-142`
- **Trigger:** A decoded chunk (including a corrupt `.cwdv` spill file) with NaN `azimuthDegrees` or `elevationDegrees`.
- **Impact:** `std::fabs(NaN) > halfExtent` is false, so the NaN gate passes the bounds test. `voxelAxis()` then does `static_cast<int>(std::floor(NaN))`, which is UB.
- **Fix:** Reject `!std::isfinite(localX) || !std::isfinite(localY) || !std::isfinite(point.z)` before `voxelAxis`.

### P0-6 — Zero/negative `VolumeBrickDims`

- **Location:** `src/core/volume_brick.cpp:79` (uses `voxelAxis` at `:26-30`)
- **Trigger:** `buildVolumeBrick(chunk, product, dims)` with `nx`, `ny`, or `nz <= 0`.
- **Impact:** `std::clamp(index, 0, count - 1)` with `count - 1 == -1` violates the precondition (UB). The resulting `-1` index wraps to `SIZE_MAX` in `brickFlatIndex`, producing OOB writes at `:152`/`:160`.
- **Fix:** At function entry, return an empty brick when any dimension is non-positive or any extent is non-positive.

### P0-7 — `QPointer` dereferenced from the volume worker thread

- **Location:** `src/app/radar_map_canvas.cpp:5797-5804`
- **Trigger:** Close/destroy the `RadarMapCanvas` or its `MainWindow` while a volume render worker is between the `!guard` check and `guard->volumeRequestId_`.
- **Impact:** `QPointer` is not thread-safe; its `operator->` returns a raw pointer. The object can be deleted concurrently, causing a use-after-free.
- **Fix:** Move the request counter to `std::shared_ptr<std::atomic<int>>` captured by the worker. The worker must never dereference the `QObject`; only GUI-thread queued callbacks may.

### P0-8 — GPU frame queue can return the wrong caller’s frame

- **Location:** `src/app/volume_canvas.cpp:937-960`, `:979-988`
- **Trigger:** Two concurrent `submit()` callers. Waiter B wakes first after the GPU thread clears `inFlight_`, installs its request and sets `pending_ = true`; waiter A then observes B’s `pending_` and returns B’s `reply_`.
- **Impact:** A 3D panel can receive another panel’s image/camera. This is a logical data race despite the mutex.
- **Fix:** Assign each request a monotonically increasing ticket; each caller waits for `replyTicket_ == ticket`.

### P0-9 — Volume samplers trust vector lengths

- **Locations:** `src/core/volume_brick.cpp:217` (`sampleBrickNearest`), `:245-256` (`sampleBrickTrilinear`)
- **Trigger:** A hand-built `VolumeBrick` with `nx*ny*nz` larger than `present.size()` or `value.size()`; the header explicitly allows hand-built bricks with an empty mask.
- **Impact:** OOB reads/writes from `brick.present[flat]` / `brick.value[flat]`.
- **Fix:** Check `flat < present.size()` and `flat < value.size()` before every access.

---

## P1 — Broken meteorology / silent corruption

### P1-1 — ODIM V2_4 `rstart` units

- **Location:** `src/core/odim_reader.cpp:337`, `:551`
- **Trigger:** `Conventions = ODIM_H5/V2_4` with nonzero `where/rstart`.
- **Impact:** ODIM ≤2.3 defines `rstart` in km; V2.4 defines it in metres. The reader always stores it as km and multiplies by 1000 again. A 125 m first gate becomes 125,000 m and saturates the `int16` clamp. Whole-volume range/beam geometry is wrong.
- **Fix:** Read the file-level `Conventions`; for `V2_4`, divide `rstart` by 1000 before storing `rangeStartKm`.

### P1-2 — `rstart` edge used as gate centre

- **Locations:** `src/core/odim_reader.cpp:550-555`, `:601`, `:649`; also `:581`, `:665`
- **Trigger:** Every ODIM sweep with nonzero `rstart` or `rscale`.
- **Impact:** `rstart` is the start edge of the first bin, but it is used as the gate-0 centre. At 250 m spacing every gate is reported 125 m too close, shifting beam heights, VIL/echo-top sampling, and velocity resampling.
- **Fix:** Use `rstart*1000 + rscale/2` for the first gate and every slant-range resample origin.

### P1-3 — `packGate` sends finite below-range values to `undetect`

- **Location:** `src/core/odim_reader.cpp:408`
- **Trigger:** A real gate below the packing span, e.g. VRADH below ≈−63.75 m/s or ZDR/KDP below −32.
- **Impact:** The strongest inbound velocity gate (or negative ZDR) is relabelled as below-threshold and disappears instead of saturating.
- **Fix:** Clamp to `kEncodedFirstValid` (2) when the value is finite and not explicitly flagged below-threshold.

### P1-4 — Sector-limited sweep replicated from its edge ray

- **Locations:** `src/core/odim_reader.cpp:252-268`, `:595`
- **Trigger:** `sweep.rayCount != geometry->rayCount` plus a sector-limited or gappy velocity/dual-pol sweep.
- **Impact:** `nearestRayForAzimuth()` always returns a ray, with no maximum distance. Every geometry ray in the missing sector receives the edge ray’s gates as real data.
- **Fix:** Return `std::optional<size_t>` and reject when the nearest azimuth is more than ~1.5 beamwidths away; fill with `kEncodedMissing`.

### P1-5 — ODIM `data9+` moments ignored

- **Location:** `src/core/odim_reader.cpp:296`
- **Trigger:** A dataset with more than eight `dataN` groups; the documented NL PVOL carries nine moments.
- **Impact:** The ninth moment (often ZDR or KDP) is never opened and is silently absent. If DBZH is in `data9`, the whole sweep is unusable.
- **Fix:** Extend the loop to 16 or 32; the group-validity checks already handle missing indices.

### P1-6 — Root-level `/how` ignored

- **Location:** `src/core/odim_reader.cpp:345`
- **Trigger:** A spec-legal PVOL that puts `how/startazA` or `how/NI` only at `/how`, not `datasetN/how`.
- **Impact:** Azimuths fall back to uniform-from-north; Nyquist reads 0, so dealiasing uses the 25 m/s panel default instead of the true interval.
- **Fix:** Read root `/how` as a fallback, with dataset-level attributes overriding.

### P1-7 — GLM `_Unsigned="true"` ignored

- **Location:** `src/core/glm_l2_reader.cpp:89-113`
- **Trigger:** Any current GLM LCFA file. `flash_time_offset_of_first_event`, `flash_energy`, and `flash_area` are signed storage with `_Unsigned="true"`; raw codes ≥32768 are negative when read as `double`.
- **Impact:** Roughly 169 of 283 flashes in a current GOES-19 file decode before the scan instead of after it; energy/area become negative.
- **Fix:** Inspect `nc_inq_vartype` and `_Unsigned`; add 65536 (short) or 2³² (int) to negative raw values before scale/offset.

### P1-8 — GLM `flash_area` unit error

- **Location:** `src/core/glm_l2_reader.cpp:173`
- **Trigger:** Every GLM LCFA file; `flash_area:units = "m2"`.
- **Impact:** The value is stored directly in `areaKm2`, so every footprint is 1,000,000× too large.
- **Fix:** Multiply by `1e-6`.

### P1-9 — Velocity `previous` held across missing gates

- **Location:** `src/core/velocity_processing.cpp:40-67`
- **Trigger:** A run of code-0/1 gates (no data/range folded) between valid velocity gates.
- **Impact:** The first valid gate after the gap is unfolded against a stale pre-gap value and can snap by a whole `2*Nyquist` interval.
- **Fix:** On `!native`, set `previous = missing` and continue.

### P1-10 — Raw values outside Nyquist are folded to the wrong interval

- **Location:** `src/core/velocity_processing.cpp:46-64`
- **Trigger:** Dealiased/StormRelative mode with raw 80 m/s at Nyquist 25, or 100 m/s after 30.
- **Impact:** `closestFold()` turns 80 into −20 and 100 into 50. The physical guard only applies when `abs(raw) <= nyquist`.
- **Fix:** If `abs(raw) > nyquist`, keep raw when physically plausible, otherwise mark missing; do not conditional-fold it.

### P1-11 — Azimuthal unfold joins across missing sectors

- **Location:** `src/core/velocity_processing.cpp:80-85`
- **Trigger:** Partial volume with rays at, e.g., 100° and 200° adjacent in sorted order.
- **Impact:** The first ray after the gap is unfolded against a distant ray and can snap by `2*Nyquist`.
- **Fix:** Reject when circular azimuth gap > 1.5 × beamwidth.

### P1-12 — Circulation REF guard takes the maximum of two rays

- **Location:** `src/core/circulation_detector.cpp:37-55`
- **Trigger:** A couplet at a reflectivity gradient: one velocity gate in 45 dBZ echo, the other in <5 dBZ or a ray with an empty REF field.
- **Impact:** `best = std::max(best, *value)` passes as long as either ray is in echo. The convective-core veto is bypassed.
- **Fix:** Require both rays to carry REF; use the lower value (or `found == 2` + `min`).

### P1-13 — Adjacent rays compared on different range tables

- **Locations:** `src/core/circulation_detector.cpp:102-107`, `:129-131`
- **Trigger:** Mixed first-gate/spacing radials in one elevation group (assembled split cuts or mixed-resolution merge).
- **Impact:** Both velocities are read at the same gate index using rayA’s range table. A radial velocity gradient across that mismatch is read as an azimuthal couplet.
- **Fix:** Map rayB’s gate with `gateIndexForSlantRange(slant, rayB...)`.

### P1-14 — Circulation columns merge across missing tilts

- **Location:** `src/core/circulation_detector.cpp:209-235`
- **Trigger:** Couplets only on 0.5° and 19.5°, within `verticalAlignKm` horizontally, with no couplets between.
- **Impact:** `perTilt` contains only couplet-bearing tilts, so the two become adjacent and merge into a deep column that passes meso/TVS depth gates.
- **Fix:** Carry elevation number; allow at most one skipped tilt between column members.

### P1-15 — Close-range shear noise

- **Locations:** `src/core/shear_grid.cpp:95`, `:117`
- **Trigger:** 0.5° rays at 5 km slant; x ≈ 44 m. A 0.26 m/s difference gives |shear| ≈ 0.006 s⁻¹, above `minShearPerSecond = 0.006`.
- **Impact:** Sub-m/s velocity noise near the radar becomes high shear with near-zero fit residual.
- **Fix:** `minShear = max(config.minShearPerSecond, 0.5 / beamArc)` where `beamArc = slant * Δaz`.

### P1-16 — Shear window has no 0/360 wrap

- **Location:** `src/core/shear_grid.cpp:86-88`
- **Trigger:** Full-circle scan with a meso centred on the first/last ray or on north.
- **Impact:** `rj < 0`/`rj >= n` skips the cross-north neighbour; the fit is one-sided or falls below `minSamples`.
- **Fix:** For full-circle scans, wrap `rj = (ri + dr + n) % n`.

### P1-17 — Velocity-only rays skip the 35 dBZ guard

- **Location:** `src/core/shear_grid.cpp:62-82`
- **Trigger:** A velocity-bearing ray without a reflectivity moment (velocity-only ODIM sweep or split cut).
- **Impact:** The `if (hasRefl)` guard is skipped entirely, so shear cells are emitted in clear air despite the documented convective-core guard.
- **Fix:** `if (!hasRefl) continue;`

### P1-18 — Single low-CC gate becomes a TDS

- **Location:** `src/core/debris_detector.cpp:127-146`
- **Trigger:** One gate with CC 0.79 and REF 30 inside the disc; outer annulus median CC 0.96.
- **Impact:** `bestCc <= 0.80` and `minContrast` pass, so one noisy or non-meteorological gate becomes debris.
- **Fix:** Count low-CC gates and require ≥3 (or a spatial run) before accepting.

### P1-19 — Debris azimuth window too narrow at close range

- **Location:** `src/core/debris_detector.cpp:55-58`
- **Trigger:** Parent circulation within roughly 24 km of the radar (e.g. 10 km range needs ~30° half-width but gets 13°).
- **Impact:** Gates beside a near-radar vortex are never examined; TDS is missed.
- **Fix:** Use `asin(min(1, 2*searchRadiusKm/rangeKm))` with a 180° cap when range ≤ reach.

### P1-20 — Debris only searches the lowest CC tilt

- **Location:** `src/core/debris_detector.cpp:33-38`
- **Trigger:** Lowest elevation has a non-empty CC field but every encoded gate is NODATA/folded; a higher elevation carries usable CC.
- **Impact:** TDS is empty because the valid higher tilt is never searched.
- **Fix:** Select the first tilt with at least one `momentGateState == Valid` gate.

### P1-21 — Bright-band pool accepts bio/AP layers

- **Location:** `src/core/bright_band.cpp:55-74`
- **Trigger:** Nocturnal biological/AP layer at ~1 km with CC 0.90–0.95, REF ~25 dBZ, >2000 gates, full azimuth coverage, tight IQR.
- **Impact:** The median is reported as a “Good” melting level near 1 km.
- **Fix:** Reject implausible heights (≈1.5–6 km) and require a local CC minimum/vertical gradient.

### P1-22 — Hail VIL density uses MSL top, not AGL

- **Locations:** `src/core/hail_detector.cpp:32`, `:63-68`
- **Trigger:** Radar at 2 km elevation; a 3 km MSL top is only 1 km AGL but passes `minEchoTopMeters = 3000`; conversely a 10 km AGL storm at 12 km MSL gets a ~17% low VILD.
- **Impact:** Shallow high-VIL columns can reach tier 1–2; severe high-based storms can miss.
- **Fix:** Compute `topAgl = topMeters - radarElevationMeters` and use AGL for both the floor and density denominator; keep `echoTopMslMeters` as MSL for display.

### P1-23 — ZDR column depth without vertical continuity

- **Location:** `src/core/zdr_column.cpp:107-110`
- **Trigger:** High ZDR at 1 km and 4 km, with no qualifying gates between 1.5 and 3.5 km, within 5 km horizontally.
- **Impact:** The column reports ~3 km depth and two tilts, passing `minDepthMeters`/`minTopMslMeters`.
- **Fix:** Sort member heights and reject gaps >1000 m.

### P1-24 — Rainfall CC veto uses the REF gate index

- **Location:** `src/core/derived_products.cpp:1041-1052`
- **Trigger:** CC `firstGate`/`gateSpacing` differs from REF (ODIM per-moment geometry or assembled split-cut parts).
- **Impact:** The veto tests CC at the wrong physical range, suppressing real rain or passing non-meteorological gates.
- **Fix:** Map the CC gate by slant, as the ZDR/KDP path already does.

### P1-25 — SRH layer labelled 0–3 km but truncated

- **Location:** `src/core/srh.cpp:63-73`
- **Trigger:** VAD rows at 0.5, 1.5, 2.5 km AGL.
- **Impact:** The 0–3 km layer integrates only to 2.5 km but passes the 1500 m span/two-pair checks and is reported as 0–3 km.
- **Fix:** Require the layer top to be within ~250 m of the nominal top before marking it valid.

### P1-26 — TBSS cluster width not circular

- **Location:** `src/core/tbss_detector.cpp:210-219`
- **Trigger:** Three-ray cluster at 359°, 0°, 1°.
- **Impact:** `maxAz - minAz = 358°`, exceeding `maxClusterWidthDeg = 8`, so a narrow valid cluster is rejected.
- **Fix:** Compute `width = 360 - largestCircularGap`.

### P1-27 — 3D velocity uses raw folded gates

- **Location:** `src/app/radar_map_canvas.cpp:5836`
- **Trigger:** Select Velocity plus Dealiased/Storm-relative and enter 3D.
- **Impact:** The 2D overlay uses `processedVelocity_`, but the 3D brick is built from the raw `DecodedChunk`; the same couplet is painted with wrong inbound/outbound values.
- **Fix:** Build the brick from processed velocity for `ProductKind::Velocity`; rebuild when the velocity mode changes.

### P1-28 — Max-wins collision policy for every product

- **Location:** `src/core/volume_brick.cpp:156-162`
- **Trigger:** Any non-reflectivity product with overlapping gates in a voxel (routine at long range or between tilts).
- **Impact:** CC keeps the highest CC (hides a 0.2 debris gate under a 0.9 meteorological gate), velocity keeps the most outbound gate, ZDR/KDP keep the largest positive value.
- **Fix:** Use max only for Reflectivity; use nearest-range (or first) for CC/velocity/ZDR/KDP.

### P1-29 — `gTexel` metres added to normalized `uvw`

- **Locations:** `src/app/shaders/volume.frag:86-91`; `src/app/volume_canvas.cpp:161-166` (HLSL)
- **Trigger:** Any GPU 3D frame.
- **Impact:** `gTexel` is full voxel span in metres (e.g. ~1172), but `uvw` is 0–1. `uvw + vec3(h.x,0,0)` clamps to the box face; the normal degenerates to zero or a whole-box edge difference. The volume becomes ambient-only/flat.
- **Fix:** Use `vec3 d = 0.5 * h / span;` and divide the differences by `h` for the physical gradient.

### P1-30 — Spill format omits per-ray Nyquist

- **Locations:** `src/core/volume_spill.cpp:90-119`, `:165-168`
- **Trigger:** Spill and reload an OPERA C-band volume with `how/NI ≈ 6 m/s`, then select Dealiased velocity.
- **Impact:** The reloaded ray has Nyquist 0, so `processVelocity` falls back to the 25 m/s panel default. Gates unfold at the wrong interval and false couplets appear.
- **Fix:** Bump the spill format to v3; write/read `nyquistMetersPerSecond`.

### P1-31 — Alpha ramp hides low CC

- **Location:** `src/app/radar_map_canvas.cpp:1958-1963`
- **Trigger:** 3D RHOHV over a debris ball (CC 0.2–0.3), negative ZDR/KDP, or low-reflectivity echo.
- **Impact:** The single rising `rampAlpha` maps CC 0.2 to v01 ≈ 0.19, below `edge0 = 0.24`, so alpha is 0. The debris signature visible in 2D is absent in 3D.
- **Fix:** Use product-specific alpha ramps: CC high at low CC, signed ramps for ZDR/KDP.

### P1-32 — Vertical fill bridges across measured-clear layers

- **Location:** `src/core/volume_brick.cpp:183`
- **Trigger:** Valid gates at 0.5° and 9.9° while the 1.5–8.5° gates are encoded 0/1 in that column.
- **Impact:** The fill creates a continuous false elevated column marked “interpolated” but rendered at full weight.
- **Fix:** Bridge only consecutive sweep IDs; a sampled empty tilt is a hole, not a gap.

### P1-33 — Level II moment block size ignored

- **Location:** `src/core/level2_decoder.cpp:283`
- **Trigger:** A radial whose moment block declares `blockSize < 28 + gates*bytesPerGate` but the radial still extends past the payload.
- **Impact:** The gate loop reads the next block’s tag/header bytes as gates, silently corrupting the moment.
- **Fix:** Read `blockSize` at `blockOffset+4`; reject when `blockSize < kDataHeaderSize + gates*bytesPerGate` or `blockOffset + blockSize > radialEnd`.

---

## P2 — Hot-loop, cache, UI-frame-time

### P2-1 — ODIM HDF5 lock held across pure-CPU packing; 9 B/gate staging; repeated moment metadata scans

- **Locations:** `src/core/odim_reader.cpp:431`, `:195`, `:270`
- **Impact:** Every concurrent OPERA/GLM/GOES/HRRR decode collapses to one thread for the whole ODIM decode. All moments of all elevations are staged as `double` + `char` (~230 MB for a 6-moment × 10-tilt PVOL). Each `readMomentSweep()` rescans `data1..data8` and re-reads five `where` attributes.
- **Fix:** Scope the lock to actual HDF5 calls; keep raw codes + calibration instead of `double` staging; index `dataN` groups once per dataset.

### P2-2 — O(rays²) nearest-azimuth search for velocity on identical grids

- **Location:** `src/core/odim_reader.cpp:595`
- **Impact:** `nearestRayForAzimuth` scans every source ray for every output ray, even when velocity and geometry share `rayCount` and azimuths.
- **Fix:** Use identity mapping when grids match; otherwise build an azimuth index.

### P2-3 — Per-gate `nativeValue()` and `.at()` in velocity loop

- **Location:** `src/core/velocity_processing.cpp:41`
- **Impact:** Out-of-line optional-returning call plus two bounds-checked `std::array::at()` per gate across 4–10M gates; blocks vectorization.
- **Fix:** Hoist scale/offset validation out of the loop; index the arrays directly.

### P2-4 — Level II zero-fill then rewrite

- **Location:** `src/core/level2_decoder.cpp:302`
- **Impact:** `field.resize(*gates)` value-initializes every gate (5–18 MB of dead stores per chunk) before the loop overwrites them; 16-bit path calls out-of-line `readBigEndian16` per gate.
- **Fix:** `reserve` + `push_back`; inline the big-endian read.

### P2-5 — Storm tracker builds uncapped O(n³) Hungarian matrix

- **Location:** `src/core/storm_tracker.cpp:170-211`
- **Impact:** `featureCount` comes from the uncapped feature extractor. 10k features allocate an ~800 MB `n×n` matrix and run O(n³) before `maxTracks_` is applied; `update()` runs on the GUI-thread completion path.
- **Fix:** Sort/cap features to `maxTracks_` before matrix allocation.

### P2-6 — Derived-product lookup cache dies every interval volume

- **Location:** `src/core/derived_products.cpp:886`
- **Impact:** `ColumnProfiles` is constructed per interval volume; its geometry-keyed `lookupCache_` is rebuilt 40× for a 40-volume rainfall window. Each build calls `slantRangeForSurfaceDistance` per gate with 36 binary-search iterations.
- **Fix:** Hoist `sharedLookups` above the interval loop and pass a reference.

### P2-7 — Bright-band full sort on GUI thread

- **Location:** `src/core/bright_band.cpp:85`
- **Impact:** The full height list (often 10⁵–10⁶ doubles) is sorted only to read q25/median/q75. `populateScanDialog` calls this synchronously on the GUI thread.
- **Fix:** Use `std::nth_element` for the three order statistics.

### P2-8 — Per-tick synchronous spill, scan-dialog, and tilt-grid work

- **Locations:** `src/app/main_window.cpp:3650`, `:3739`, `:5239`
- **Impact:** `showFrame` faults spilled frames through `frameChunk()` (whole-file read + spill eviction) on the GUI thread. `refreshScanDialog()` runs `processVelocity` + VAD over the whole volume every tick. `rebuildTiltGrid()` deletes and reallocates every tilt button every tick.
- **Fix:** Skip non-resident frames and let prefetch own the fault; skip scan refresh while animating/hidden; cache a tilt-grid signature and only rebuild on change.

### P2-9 — Full-grid/full-widget repaint paths

- **Locations:** `src/app/radar_map_canvas.cpp:3234`, `:3294`, `:5627`, `:6526`
- **Impact:** HRRR walks the entire grid with `lambertInverse` + `screenPoint` + `fillRect` per ≥5 dBZ cell on every repaint. GOES allocates/clears a full-widget `QImage` every paint. Probe hover repaints the whole canvas. Attribution constructs `QSettings` and reads the registry every paint.
- **Fix:** Cache rasters keyed by frame/camera/size; dirty-rect the probe; cache basemap settings/attribution once.

### P2-10 — Shader redundant `uvw` and 7 fetches per shaded step

- **Locations:** `src/app/shaders/volume.frag:68-70`, `:86-91`
- **Impact:** `uvw` recomputes 3 divides + 6 mul/add every step; every shaded sample does 6 extra 3D fetches + divisions for the normal, even when `(1-alpha)*gate` is negligible.
- **Fix:** Increment `uvw` by `dir*stepMeters/span`; skip the normal block when `(1-alpha)*gate <= 0.01`.

### P2-11 — Volume renderer dirty flags and resource failure handling

- **Locations:** `src/app/volume_canvas.cpp:473`, `:534`, `:541`
- **Impact:** `volumeDirty_`/`lutDirty_` are cleared before `resourceUpdate`; any later failure loses the upload forever. `lut_`, `ubuf_`, `srb_` remain non-null after failed `create()`, so retry guards are bypassed. `updates` and half-created textures leak on error returns.
- **Fix:** Queue the update then clear dirty flags; delete/reset failed resources; `delete updates` on every error path.

### P2-12 — Stale GPU failure marks the current frame

- **Location:** `src/app/radar_map_canvas.cpp:5907`
- **Impact:** The queued failure lambda does not check `requestId`. A superseded render that fails after a product/box change marks the new frame CPU and sets `volumeGpuFailed_` for later Auto frames.
- **Fix:** Capture `requestId` and return if it no longer matches.

---

## P3 — Verification and overfit risk

### P3-1 — SPC truth not filtered to the replay window

- **Location:** `tools/rotation_sweep.py:80`
- **Impact:** `load_reports` returns the whole 12Z–12Z SPC day; the sweep filters only by radar distance. In the Hackleburg case, 46 of 90 in-range reports are outside 19–23Z and become un-hittable misses.
- **Fix:** Filter warnings and reports to `cfg["window_start"]..window_end`; apply the same window to detections.

### P3-2 — Empty detections score as zero, not failure

- **Location:** `tools/rotation_verify.py:80-92`
- **Impact:** `load_detections` silently drops every unparseable row and never fails on zero rows. A header-only CSV yields `pod=0, far=0, csi=0` and exit 0. It also ignores `delta_v_mps`, `depth_m`, `diameter_km`, and cyclonic sign, so any allowed-kind row is a hit.
- **Fix:** Raise when the result is empty; validate physical fields and sign for TVS/MESO.

### P3-3 — Empty truth or empty jumps still produce a pass

- **Locations:** `tools/rotation_sweep.py:118`; `tools/m5_verify.py:183`
- **Impact:** If both truth files are missing, the sweep runs every combo, writes all-zero/NaN results, prints a winner, and exits 0. An events CSV with only the header produces zeroed metrics and exit 0.
- **Fix:** Refuse to score when both truth sets are empty, and when no `JUMP_START` rows are present.

### P3-4 — Honesty gate misses documented test commands

- **Location:** `tests/honesty_gate.py:217`
- **Impact:** `TEST_CMD_RE` only matches at line start or after `;&(`, `then`, `do`. The documented `python tools/m5_verify.py ... | tee` and inline `run: ctest ... | tee` forms are never inspected.
- **Fix:** Strip `run:` and match the command anywhere in the line.

### P3-5 — `pipefail` / `PIPESTATUS` substring exemptions

- **Location:** `tests/honesty_gate.py:277`, `:286`
- **Impact:** A comment, `echo`, later `set -o pipefail`, or `${PIPESTATUS[1]}` suppresses the finding even though no correct status is read.
- **Fix:** Require `set -o pipefail` before the pipeline and `PIPESTATUS[0]`.

### P3-6 — Unreadable file or unknown diff base silently passes

- **Locations:** `tests/honesty_gate.py:105`, `:410`
- **Impact:** `read_text` converts any `OSError` to empty text. An unknown/empty `--base` returns `skipped`; `main` prints PASS and exits 0.
- **Fix:** Fail on unreadable scanned files; fail when the claims gate cannot resolve its base.

### P3-7 — ID-less GeoJSON features dedupe to `"None"`

- **Locations:** `tools/rotation_verify.py:109`; `tools/m5_verify.py:83`
- **Impact:** `str(feature.get("id") or props.get("product_id"))` becomes the literal `"None"`. The first ID-less warning is kept and every later one is dropped; 80 polygons become one event.
- **Fix:** Generate a unique anonymous ID when both fields are missing.

### P3-8 — Sweep defaults do not match the shipped detector

- **Locations:** `tools/rotation_verify.py:250`; `tools/rotation_sweep.py:40`
- **Impact:** Default `--kinds TVS,MESO,ROT` includes the rejected ROT family. Default `--same-sign-boost 1.8` enables the experiment the shipped `CirculationConfig::sameSignBoost = 0` disables. The sweep can never evaluate the shipped configuration.
- **Fix:** Default `TVS,MESO`; default same-sign grid to `"0,1.8"` or `0`.

### P3-9 — Disjoint coverage-window gap counted as false alarms

- **Location:** `data/verification/cases.json:12-15`; consumer `tools/run_m5_suite.py:65-67`
- **Impact:** 2025-05-16 declares 19–21Z and 02–05Z, but the suite filters jumps only to `earliest..latest` (19–05Z). A 21–02Z jump is eligible and counted as FAR while gap warnings were filtered out.
- **Fix:** Keep jumps only when `any(start <= t < end for windows)`.

### P3-10 — Positive-only corpora cannot expose a lookup table

- **Locations:** `data/rotation_cases/cases.json`; `data/verification/cases.json`
- **Impact:** Both corpora contain only tornado-outbreak days; `verify()` rejects empty event sets. A lookup table emitting one jump at each warning centroid at its issue time scores POD 1/FAR 0. No null/quiet day can expose it.
- **Fix:** Add a quiet/null case and score zero-detection/zero-truth explicitly.

### P3-11 — Missing SPC header silently deletes truth

- **Location:** `tools/rotation_verify.py:143`
- **Impact:** A UTF-8 BOM (`\ufeffTime,F_Scale`), renamed column, or truncated header makes `load_reports` return `[]`. With `--warnings` also supplied, the run continues on warnings only and exits 0.
- **Fix:** Decode with `utf-8-sig`; raise when the requested section header is absent.

### P3-12 — Build trees scanned; sweep reruns every replay

- **Locations:** `tests/honesty_gate.py:115`; `tools/rotation_sweep.py:109`
- **Impact:** `SKIP_DIRS` exact-match walks `build-merge`, `build-release`, and `_CPack_Packages`, making `gate_exitcode` ~30× slower. The sweep ignores existing `detections-<tag>.csv` and re-decodes all volumes for every tuning run.
- **Fix:** Prefix-skip build directories; reuse detection CSVs unless `--force`.

---

## Additional verified issues folded into the sections above

The following were reported by multiple agents and are already covered by the rows above; they are listed here for traceability:

- **NaN-azimuth sort UB** also affects `src/core/derived_products.cpp:103`, `src/core/shear_grid.cpp:40`, `src/core/shear_grid.cpp:179`, and `src/core/bright_band.cpp:27`. The root fix is P0-3 at the reader; comparator guards are defense-in-depth.
- **ODIM `rstart` V2_4 unit bug** was independently confirmed against the EUMETNET ODIM_H5 v2.4 spec and Py-ART/xradar version handling.
- **GLM `_Unsigned`** was independently confirmed against real LCFA headers (`flash_area`, `flash_energy`, `flash_time_offset_of_first_event` use `_Unsigned="true"`).
- **`flash_area` m²** was independently confirmed against NOAA/NCEI GLM LCFA documentation.
- **`volume.frag` `gTexel` bug** appears in both the GLSL and embedded HLSL copies.
- **`volume_spill` Nyquist omission** is the same defect independently found by the 3D-radar and chaos agents.
- **`data/verification` 2025-05-16/18 cases** are the only two verification cases; both are positive outbreak days.
- **`tests/honesty_gate.py`** findings overlap heavily across the Python-correctness, anti-overfit, and radar-verification agents; the table keeps one canonical row per defect.

---

## Cross-cutting recommendations

1. **Add a decoder validation layer.** Centralize finite/range checks for HDF5/netCDF metadata, variable extents, and dataspaces. Reject malformed inputs with a typed error instead of allowing NaN/Inf into geometry or integer casts.
2. **Make sentinel handling explicit.** `NODATA`, `UNDETECT`, and `range folded` must never enter arithmetic or voxel indexing. A single `MomentGateState` gate at the reader boundary would prevent most P0/P1 issues.
3. **Separate observer geometry from product geometry.** ODIM moments can have different `rstart`/`rscale`; every cross-moment operation should map by slant range, not by gate index.
4. **Move 3D request state off the `QObject`.** The worker thread should see only immutable/shared state and an atomic generation counter. GUI-thread callbacks should be the only code that touches `RadarMapCanvas`.
5. **Define collision policy per product.** Reflectivity can use max; CC should preserve holes; velocity should use nearest range; ZDR/KDP need signed, nearest-range selection.
6. **Make verification fail closed.** Empty detections, empty truth, missing headers, unresolved diff bases, and unreadable files must be failures, not zeroed metrics or `skipped`.
7. **Add negative controls.** A quiet day with zero warnings and zero detections, plus a shuffled/lookup-table baseline, is necessary to prove the detectors are not fitting the two committed outbreak cases.

---

## Audit provenance

| Shard | Personas | Main contribution |
|---|---|---|
| 1 — Decoders & Sentinels | Radar met, C++ memory, frame-time, chaos | netCDF/HDF5 overflows, NaN geometry, GLM `_Unsigned`, ODIM units, velocity dealiasing |
| 2 — Severe & Dual-Pol | Radar met, C++ memory, frame-time, chaos | VIL/AGL, circulation range tables, shear noise, debris/TDS, ZDR/SRH/TBSS |
| 3 — 3D Volume & UI | Radar met, C++ memory, frame-time, chaos | 3D raw velocity, max-wins, `gTexel`, spill Nyquist, QPointer UAF, GPU reply race |
| 4 — Verification & Gates | Radar met, Python correctness, frame-time, anti-overfit | Window filtering, empty-score passes, honesty-gate bypasses, positive-only corpora |

**Uncertain / not promoted to P0–P1**

- ZDR absolute calibration bias (`src/core/zdr_column.cpp:43`) is a real meteorological sensitivity, but the project has no calibration input; treat as a product limitation rather than a code bug.
- 3D height datum (`volume_brick.cpp:20`) is relative to the radar by design; only the axis label/MSL interpretation is ambiguous. Not promoted.
- The ODIM `data9+` and root `/how` issues are spec-legal but rare in the committed fixtures; kept at P1/P2 because they silently drop data.

---

*End of report.*
