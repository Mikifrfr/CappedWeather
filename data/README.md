# Runtime and verification data

Release packages ship a deliberately small subset of this directory:

| Path | Shipped | Purpose |
|---|---|---|
| `verification/cases.json` | yes | Case manifest for the GLM lightning-jump verification replay. |
| `verification/*-warnings.geojson` | yes (two files, ~1.5 MB) | Warning truth polygons for the same cases. |
| `rotation_cases/cases.json` | yes | Manifest describing the archived rotation/tornado replay cases (radar, UTC window, SPC report file). |
| `rotation_cases/<case>/` | no | Raw Archive-II volumes, TDS sweep products, and extracted frames. |
| `moore_replay/`, `mayfield_replay/`, `tbss_replay/`, `vad_replay/` | no | Raw replay corpora used by local verification tools. |

The raw replay corpus is **source-only**: it is roughly 1.9 GB, comes from the
public NOAA Archive-II bucket, and is reproducible with the fetch tools in
`tools/`. Packaging it would multiply every download for data that the
installed application does not read at runtime.

The manifests are shipped because they document exactly which cases the
verification claims in `docs/archive/` refer to, and because they are small
enough that a release artifact can carry its own provenance.

Do not add multi-megabyte binaries here without updating the explicit
`install(FILES ...)` list in `CMakeLists.txt` and the package-content checks in
`packaging/`.
