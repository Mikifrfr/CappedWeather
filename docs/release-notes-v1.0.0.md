# CappedWeather v1.0.0 release notes

**Released:** 2026-12-10

This is the first supported 1.0 release: the real-data-only Level II / OPERA
viewer that had been shipping as 0.7.x, hardened by a full red-team audit and
with release packaging that verifies its own contents.

## Audit hardening

The pre-1.0 tree was audited by 16 concurrent adversarial reviewers
(meteorology, C++/GLSL memory and concurrency, frame time/cache, chaos
fuzzing). The resulting 52 verified findings are recorded in
[`docs/archive/AUDIT_REPORT.md`](archive/AUDIT_REPORT.md); that report is the
pre-1.0 baseline, not a description of this release. Fixes landed for every
P0 and P1 finding:

- **Decoder trust boundaries.** ODIM HDF5 dataspaces, string attributes, and
  GLM netCDF extents are validated before use; non-finite geometry is rejected
  before it reaches integer casts, sorts, or voxel indexing.
- **3D volume lifecycle.** The off-thread `QPointer` dereference is gone, GPU
  frame replies are matched to their submitter, stale failures cannot poison a
  later request, and velocity/CC collision policy no longer mixes datums.
- **Meteorology.** VIL density uses AGL heights; circulation range tables are
  matched by slant range; rainfall's CC veto indexes the same gate as the
  reflectivity value; ODIM gate centres use first-gate centres and V2.4
  `rstart` metres; debris/shear/TVS gates require the moments they claim.
- **Verification.** Empty truth, empty detections, missing SPC headers, and
  unreadable diffs now fail instead of producing a green run; quiet null
  controls were added so a detector cannot score well by firing everywhere.
- **Hot paths.** Level II gate reads reserve and index inline; ODIM azimuth
  matching, spill/tilt caches, bright-band quantiles, and raster repaint caches
  were reworked to remove per-frame allocations and scans.

The regression lanes live in `tests/audit_*` and run in CI as
`cappedweather_audit_tests` and `cappedweather_audit_ui_tests`.

## Packaging and release engineering

- `project(CappedWeather VERSION 1.0.0)`; the application, About box, update
  check, macOS `Info.plist`, and CPack all derive from it.
- Every package now contains the executable, `LICENSE`, the README, the GLSL
  shader sources, and a small `data/` subset (verification manifests and
  warning GeoJSON). The ~1.9 GB raw replay corpus remains source-only.
- New `packaging/windows-bundle.ps1` builds a portable Windows folder plus
  `CappedWeather-1.0.0-Windows-AMD64.zip`, closing over Qt and vcpkg runtime
  DLLs and failing if the executable, Qt platform/TLS plugins, shaders, data,
  or license are missing.
- Linux (`packaging/linux-appdir.sh`) and macOS (`packaging/macos-bundle.sh`)
  copy and then check for shaders and data before writing their tarballs; the
  macOS bundle carries them in `Contents/Resources`.
- Release builds require Qt Shader Tools (`qtshadertools`) and set
  `CAPPEDWEATHER_REQUIRE_SHADER_TOOLS=ON`, so a tag build cannot silently ship
  an HLSL/D3D11-only 3D volume path.

## Source layout

The three largest translation units were split along existing feature
boundaries without behavior changes: `tests/core_tests.cpp` into six themed test
translation units behind one runner, `src/app/main_window.cpp` into dialog /
export / network / panel / playback groups, and `src/app/radar_map_canvas.cpp`
into volume, overlay, and raster-cache groups. Public headers are unchanged;
the only new CMake targets are the audit regression lanes.

## Upgrading

Settings, palettes, cached data, and case packs are compatible with 0.7.x.
Windows users can install over an older NSIS install or replace a portable
folder; Linux/macOS users replace the extracted folder/app. As always, no
synthetic frames: nothing renders until real data decodes.
