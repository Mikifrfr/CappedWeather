# Archived internal documents

These files are kept for provenance, not as current user documentation. They
describe the pre-1.0 development, audit, and validation work that produced the
v1.0.0 release. The copies here are snapshots; the originals at the repository
root (and under `docs/`) were removed during the v1.0.0 integration.

**The red-team audit is the pre-1.0 baseline.** `AUDIT_REPORT.md` was written
against baseline `b237031` before the release hardening work. Every finding in
it was either fixed between `b237031` and the v1.0.0 release commit or recorded
as accepted risk. Do not read it as a description of the shipped code; read it
as the input to the release.

| File | What it is |
|---|---|
| `AUDIT_REPORT.md` | 16-agent red-team audit of the pre-1.0 tree (52 verified findings: 9 P0, 24 P1, 14 P2, 12 P3). Baseline for v1.0.0 hardening. |
| `TODO.md` | Pre-release engineering backlog and open research items. |
| `IDEAS.md` | Uncommitted product/feature ideas and their trade-offs. |
| `FEATURE_INVENTORY.md` | Snapshot of every feature and where it lives in the tree, taken before the release split. Paths may be stale after v1.0.0. |
| `validation-2025-05-16.md` | Lightning-jump (LJA) validation record for the 2025-05-16 outbreak. |
| `validation-honesty-gate.md` | Design record for the static honesty gates in CI. |
| `rotation-validation.md` | Circulation/TVS detector validation on archived tornado cases, with the tuning history and limits. |
| `severe-hail-tds-validation.md` | Hail-core and polarimetric debris (TDS) validation. |
| `rainfall-validation.md` | Rainfall accumulation (Z-R, R(Z,ZDR), R(KDP)) validation record; documents the unscored comparison plan. |

Current documentation lives in `docs/` (technical references) and `README.md`
(user-facing overview, build, and download links). Release notes for v1.0.0 are
in `docs/release-notes-v1.0.0.md`.

## Data corpus

The multi-gigabyte replay/validation corpus under `data/` is source-only and is
not shipped in release packages. Release artifacts include only the small
manifests and warning GeoJSON needed to describe verification cases; see
`data/README.md` and the `install()` rules in `CMakeLists.txt`.
