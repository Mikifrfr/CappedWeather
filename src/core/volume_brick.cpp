#include "core/volume_brick.hpp"

#include "core/level2_decoder.hpp"
#include "core/radar_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace cappedweather {

EnuPoint gateEnu(const double azimuthDegrees, const double slantMeters,
                 const double elevationDegrees) {
    const BeamGeometry beam = standardBeamGeometry(slantMeters, elevationDegrees);
    const double azimuthRadians = azimuthDegrees * std::numbers::pi / 180.0;
    EnuPoint point;
    point.x = beam.surfaceDistanceMeters * std::sin(azimuthRadians);
    point.y = beam.surfaceDistanceMeters * std::cos(azimuthRadians);
    point.z = beam.heightAboveRadarMeters;
    return point;
}

namespace {

int voxelAxis(const double coord, const double halfExtent, const int count) {
    // Normalize by dividing before adding the offset: `coord + halfExtent`
    // overflows to infinity for a hostile half extent, and inf/inf is NaN,
    // which floor() to int would then make undefined. Callers bound coord to
    // +/-halfExtent first, so (coord/halfExtent + 1)/2 is exactly [0, 1].
    const double normalized = (coord / halfExtent + 1.0) * 0.5;
    const int index = static_cast<int>(std::floor(normalized * static_cast<double>(count)));
    return std::clamp(index, 0, count - 1);
}

} // namespace

std::size_t brickFlatIndex(const VolumeBrick& brick, const int ix, const int iy, const int iz) {
    return (static_cast<std::size_t>(iz) * static_cast<std::size_t>(brick.ny) +
            static_cast<std::size_t>(iy)) *
               static_cast<std::size_t>(brick.nx) +
           static_cast<std::size_t>(ix);
}

std::optional<BrickIndex> brickIndexOf(const VolumeBrick& brick, const double xMeters,
                                       const double yMeters, const double zMeters) {
    if (brick.nx <= 0 || brick.ny <= 0 || brick.nz <= 0 ||
        !std::isfinite(brick.topMeters) || !std::isfinite(brick.halfExtentMeters) ||
        !(brick.topMeters > 0.0) || !(brick.halfExtentMeters > 0.0) ||
        !std::isfinite(brick.centerXMeters) || !std::isfinite(brick.centerYMeters)) {
        return std::nullopt;
    }
    if (!std::isfinite(xMeters) || !std::isfinite(yMeters) || !std::isfinite(zMeters)) {
        return std::nullopt;
    }
    const double localX = xMeters - brick.centerXMeters;
    const double localY = yMeters - brick.centerYMeters;
    // A finite query against a finite centre can still overflow to infinity,
    // and fabs(inf) > halfExtent is true so that gate is closed; a NaN centre
    // would instead pass fabs(NaN) > halfExtent and reach voxelAxis(). Check the
    // derived coordinates themselves, not only their inputs.
    if (!std::isfinite(localX) || !std::isfinite(localY)) {
        return std::nullopt;
    }
    if (std::fabs(localX) > brick.halfExtentMeters || std::fabs(localY) > brick.halfExtentMeters ||
        zMeters < 0.0 || zMeters > brick.topMeters) {
        return std::nullopt;
    }
    BrickIndex index;
    index.ix = voxelAxis(localX, brick.halfExtentMeters, brick.nx);
    index.iy = voxelAxis(localY, brick.halfExtentMeters, brick.ny);
    index.iz = std::clamp(
        static_cast<int>(std::floor(zMeters / brick.topMeters * static_cast<double>(brick.nz))), 0,
        brick.nz - 1);
    index.flat = brickFlatIndex(brick, index.ix, index.iy, index.iz);
    return index;
}

bool brickVoxelInterpolated(const VolumeBrick& brick, const std::size_t flatIndex) {
    return flatIndex < brick.interpolated.size() && brick.interpolated[flatIndex] != 0;
}

VolumeBrick buildVolumeBrick(const DecodedChunk& chunk, const ProductKind product,
                             const VolumeBrickDims& dims, const bool incomplete) {
    VolumeBrick brick;
    brick.product = product;
    brick.incomplete = incomplete;
    // A degenerate box has no voxel to address: voxelAxis() would clamp to
    // count-1 == -1 (undefined) and the resulting index would wrap to SIZE_MAX.
    if (dims.nx <= 0 || dims.ny <= 0 || dims.nz <= 0 ||
        !std::isfinite(dims.halfExtentMeters) || !std::isfinite(dims.topMeters) ||
        !std::isfinite(dims.centerXMeters) || !std::isfinite(dims.centerYMeters) ||
        dims.halfExtentMeters <= 0.0 || dims.topMeters <= 0.0) {
        return brick;
    }
    // nx*ny*nz wraps size_t for a hostile caller (three int-sized axes exceed
    // 2^64); a wrapped voxel count would size the vectors below the loop that
    // writes them. Reject before the product, keeping the same empty brick.
    constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
    const std::size_t nxDim = static_cast<std::size_t>(dims.nx);
    const std::size_t nyDim = static_cast<std::size_t>(dims.ny);
    const std::size_t nzDim = static_cast<std::size_t>(dims.nz);
    if (nxDim > kMaxSize / nyDim) return brick;
    const std::size_t plane = nxDim * nyDim;
    if (plane > kMaxSize / nzDim) return brick;
    brick.nx = dims.nx;
    brick.ny = dims.ny;
    brick.nz = dims.nz;
    brick.halfExtentMeters = dims.halfExtentMeters;
    brick.topMeters = dims.topMeters;
    brick.centerXMeters = dims.centerXMeters;
    brick.centerYMeters = dims.centerYMeters;
    const std::size_t voxels = plane * nzDim;
    brick.value.assign(voxels, 0);
    brick.present.assign(voxels, 0);
    brick.interpolated.assign(voxels, 0);

    const auto productIndex = static_cast<std::size_t>(product);
    const ProductDescriptor& descriptor = productDescriptor(product);
    const double span = descriptor.maximum - descriptor.minimum;
    // Collision policy. Reflectivity keeps the strongest return: a storm core
    // must survive overlapping gates. Every other product keeps the first gate
    // that lands in the voxel. Max is wrong for them (it hides a low-CC debris
    // gate under a meteorological one and keeps the most outbound velocity or
    // the largest positive ZDR/KDP), while "first" is deterministic for a given
    // chunk: gates within a ray are ordered near to far, so the nearest gate of
    // the first ray covering the voxel wins without a per-voxel range table.
    const bool strongestWins = product == ProductKind::Reflectivity;

    // Sweep identity. Each ray's decoder elevation number is the tilt id
    // (Message 31 rejects rays without one; ODIM numbers its sweeps), so
    // encoder jitter inside a tilt cannot look like a second view. A chunk with
    // no numbers falls back to a 0.1-degree bucket, well below the closest
    // pair of real tilts. Key 0 = no gate, so a column never bridges to itself,
    // and beyond 254 distinct sweeps the extra tilts simply are not bridged
    // (conservative, not invented).
    // A corrupt ray (NaN/Inf azimuth or elevation, or an absurd elevation) can
    // never place a gate, and its unnumbered bucket key would reach
    // std::lround(NaN/Inf) - undefined before the per-gate finite check below.
    // Drop such rays from sweep identity and splatting entirely; a finite
    // ray in the same chunk is still processed normally.
    const auto raySweepable = [](const DecodedRay& ray) {
        return std::isfinite(ray.azimuthDegrees) && std::isfinite(ray.elevationDegrees) &&
               std::abs(ray.elevationDegrees) <= 360.0F;
    };
    bool numberedSweeps = true;
    for (const DecodedRay& ray : chunk.rays) {
        if (ray.has(product) && raySweepable(ray) && ray.elevationNumber == 0) {
            numberedSweeps = false;
            break;
        }
    }
    const auto sweepId = [numberedSweeps](const DecodedRay& ray) {
        if (numberedSweeps) return static_cast<int>(ray.elevationNumber);
        // raySweepable() bounds this to +/-3600, safely inside long.
        return static_cast<int>(std::lround(ray.elevationDegrees * 10.0F));
    };
    std::vector<int> sweeps;
    for (const DecodedRay& ray : chunk.rays) {
        if (ray.has(product) && raySweepable(ray)) sweeps.push_back(sweepId(ray));
    }
    std::sort(sweeps.begin(), sweeps.end());
    sweeps.erase(std::unique(sweeps.begin(), sweeps.end()), sweeps.end());
    if (sweeps.size() > 254) sweeps.resize(254);
    const auto sweepKey = [&sweeps](const int id) {
        const auto found = std::lower_bound(sweeps.begin(), sweeps.end(), id);
        if (found == sweeps.end()) return static_cast<std::uint8_t>(0);
        return static_cast<std::uint8_t>((found - sweeps.begin()) + 1);
    };
    // Winning gate's sweep per voxel. Local: it exists only to decide what may
    // be bridged, and the public brick keeps just the interpolated mask.
    std::vector<std::uint8_t> measuredSweep(voxels, 0);

    for (const DecodedRay& ray : chunk.rays) {
        if (!ray.has(product) || !raySweepable(ray)) continue;
        const auto& field = ray.fields.at(productIndex);
        const int firstGate = ray.firstGateByProduct.at(productIndex);
        const int spacing = ray.gateSpacingByProduct.at(productIndex);
        const float scale = ray.scaleByProduct.at(productIndex);
        const float offset = ray.offsetByProduct.at(productIndex);
        const std::uint8_t sweep = sweepKey(sweepId(ray));
        for (std::size_t gate = 0; gate < field.size(); ++gate) {
            const auto native = nativeValue(field[gate], scale, offset);
            if (!native.has_value()) continue; // missing / below threshold: honest hole
            double normalized = (*native - descriptor.minimum) / span;
            normalized = std::clamp(normalized, 0.0, 1.0);
            const auto quantized = static_cast<std::uint8_t>(std::lround(normalized * 255.0));
            const double slant = gateCenterSlantRange(firstGate, spacing, gate);
            const EnuPoint point = gateEnu(ray.azimuthDegrees, slant, ray.elevationDegrees);
            const double localX = point.x - brick.centerXMeters;
            const double localY = point.y - brick.centerYMeters;
            // A corrupt ray (NaN azimuth/elevation or a bad spill file) would
            // otherwise pass the fabs() bounds test and reach voxelAxis() as a
            // non-finite coordinate, where floor() to int is undefined.
            if (!std::isfinite(localX) || !std::isfinite(localY) || !std::isfinite(point.z)) {
                continue;
            }
            if (std::fabs(localX) > brick.halfExtentMeters ||
                std::fabs(localY) > brick.halfExtentMeters || point.z < 0.0 ||
                point.z > brick.topMeters) {
                continue;
            }
            const int ix = voxelAxis(localX, brick.halfExtentMeters, brick.nx);
            const int iy = voxelAxis(localY, brick.halfExtentMeters, brick.ny);
            const int iz = std::clamp(
                static_cast<int>(std::floor(point.z / brick.topMeters * static_cast<double>(brick.nz))),
                0, brick.nz - 1);
            const std::size_t flat = brickFlatIndex(brick, ix, iy, iz);
            if (brick.present[flat] == 0) {
                brick.present[flat] = 1;
                ++brick.measuredVoxels;
                brick.value[flat] = quantized;
                measuredSweep[flat] = sweep;
            } else if (strongestWins && quantized >= brick.value[flat]) {
                // The sweep recorded is the one that won, so a low value from
                // another tilt cannot claim the voxel and stop the fill.
                brick.value[flat] = quantized;
                measuredSweep[flat] = sweep;
            }
        }
    }

    // Vertical fill: walk each (ix, iy) column and bridge the empty levels
    // between two measured voxels, lerping the value so the column transitions
    // rather than stepping. Only measured samples bound a run, so no column
    // grows a top or a bottom that no gate supports; only consecutive sweeps
    // are bridged, so a single tilt is never filled with itself and a sampled
    // but empty tilt is a hole rather than a gap; and the fill is bounded by
    // its two ends, so it never invents a stronger return.
    std::vector<std::uint8_t> bridged;
    if (!sweeps.empty()) bridged.assign(sweeps.size() + 1, 0);
    for (int iy = 0; iy < brick.ny; ++iy) {
        for (int ix = 0; ix < brick.nx; ++ix) {
            int lowerZ = -1;
            int lowerValue = 0;
            std::uint8_t lowerSweep = 0;
            for (int iz = 0; iz < brick.nz; ++iz) {
                const std::size_t flat = brickFlatIndex(brick, ix, iy, iz);
                if (brick.present[flat] == 0) continue;
                const std::uint8_t sweep = measuredSweep[flat];
                // Bridge only adjacent sweeps: a tilt that was sampled and came
                // back empty in this column is a hole, not an interpolation
                // gap. The key is the sorted sweep slot + 1, so two tilts that
                // are adjacent in the volume still bridge even when their raw
                // elevation numbers are not consecutive.
                if (lowerZ >= 0 && iz - lowerZ > 1 && sweep != 0 && lowerSweep != 0 &&
                    static_cast<int>(sweep) == static_cast<int>(lowerSweep) + 1) {
                    const int upperValue = brick.value[flat];
                    const int gapLevels = iz - lowerZ;
                    for (int fill = lowerZ + 1; fill < iz; ++fill) {
                        const double t = static_cast<double>(fill - lowerZ) /
                                         static_cast<double>(gapLevels);
                        const auto blended = static_cast<std::uint8_t>(std::lround(
                            static_cast<double>(lowerValue) +
                            (static_cast<double>(upperValue) - static_cast<double>(lowerValue)) * t));
                        const std::size_t fillFlat = brickFlatIndex(brick, ix, iy, fill);
                        brick.present[fillFlat] = 1;
                        brick.interpolated[fillFlat] = 1;
                        brick.value[fillFlat] = blended;
                        ++brick.interpolatedVoxels;
                    }
                    if (!bridged.empty()) {
                        bridged[lowerSweep] = 1;
                        bridged[sweep] = 1;
                    }
                }
                lowerZ = iz;
                lowerValue = brick.value[flat];
                lowerSweep = sweep;
            }
        }
    }
    for (const auto flag : bridged) brick.interpolatedTilts += flag;
    return brick;
}

std::optional<float> sampleBrickNearest(const VolumeBrick& brick, const double xMeters,
                                        const double yMeters, const double zMeters) {
    const auto index = brickIndexOf(brick, xMeters, yMeters, zMeters);
    if (!index.has_value()) return std::nullopt;
    // Hand-built bricks may be smaller than nx*ny*nz prefers; never index past
    // the vectors they actually carry.
    if (index->flat >= brick.present.size() || index->flat >= brick.value.size())
        return std::nullopt;
    if (brick.present[index->flat] == 0) return std::nullopt;
    return static_cast<float>(brick.value[index->flat]) / 255.0F;
}

std::optional<BrickSample> sampleBrickTrilinear(const VolumeBrick& brick, const double xMeters,
                                                const double yMeters, const double zMeters) {
    if (brick.nx <= 0 || brick.ny <= 0 || brick.nz <= 0 ||
        !std::isfinite(brick.halfExtentMeters) || !std::isfinite(brick.topMeters) ||
        !(brick.halfExtentMeters > 0.0) || !(brick.topMeters > 0.0) ||
        !std::isfinite(brick.centerXMeters) || !std::isfinite(brick.centerYMeters)) {
        return std::nullopt;
    }
    if (!std::isfinite(xMeters) || !std::isfinite(yMeters) || !std::isfinite(zMeters)) {
        return std::nullopt;
    }
    const double localX = xMeters - brick.centerXMeters;
    const double localY = yMeters - brick.centerYMeters;
    if (!std::isfinite(localX) || !std::isfinite(localY)) return std::nullopt;
    if (std::fabs(localX) > brick.halfExtentMeters || std::fabs(localY) > brick.halfExtentMeters ||
        zMeters < 0.0 || zMeters > brick.topMeters) {
        return std::nullopt;
    }
    // normalized is [0, 1] by construction; derive it without the
    // `coord + halfExtent` sum, which can overflow a hostile extent to inf/inf.
    const auto axis = [](const double normalized, const int count) {
        const double cell = normalized * static_cast<double>(count) - 0.5;
        const int lo = static_cast<int>(std::floor(cell));
        return std::pair<int, double>{lo, cell - static_cast<double>(lo)};
    };
    const double normalizedX = (localX / brick.halfExtentMeters + 1.0) * 0.5;
    const double normalizedY = (localY / brick.halfExtentMeters + 1.0) * 0.5;
    const double normalizedZ = zMeters / brick.topMeters;
    if (!std::isfinite(normalizedX) || !std::isfinite(normalizedY) ||
        !std::isfinite(normalizedZ)) {
        return std::nullopt;
    }
    const auto [ix, tx] = axis(normalizedX, brick.nx);
    const auto [iy, ty] = axis(normalizedY, brick.ny);
    const auto [iz, tz] = axis(normalizedZ, brick.nz);

    double accumulated = 0.0;
    double weightSum = 0.0;
    int presentCorners = 0;
    for (int dz = 0; dz < 2; ++dz) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                const int sx = std::clamp(ix + dx, 0, brick.nx - 1);
                const int sy = std::clamp(iy + dy, 0, brick.ny - 1);
                const int sz = std::clamp(iz + dz, 0, brick.nz - 1);
                const std::size_t flat = (static_cast<std::size_t>(sz) * static_cast<std::size_t>(brick.ny) +
                                          static_cast<std::size_t>(sy)) * static_cast<std::size_t>(brick.nx) +
                                         static_cast<std::size_t>(sx);
                if (flat >= brick.present.size() || flat >= brick.value.size()) continue;
                if (brick.present[flat] == 0) continue;
                const double wx = dx == 0 ? 1.0 - tx : tx;
                const double wy = dy == 0 ? 1.0 - ty : ty;
                const double wz = dz == 0 ? 1.0 - tz : tz;
                const double weight = wx * wy * wz;
                accumulated += weight * (static_cast<double>(brick.value[flat]) / 255.0);
                weightSum += weight;
                ++presentCorners;
            }
        }
    }
    if (presentCorners == 0 || weightSum <= 0.0) return std::nullopt;
    return BrickSample{static_cast<float>(accumulated / weightSum),
                       static_cast<float>(presentCorners) / 8.0F};
}

std::optional<EnuVector> brickSurfaceNormal(const VolumeBrick& brick, const double xMeters,
                                            const double yMeters, const double zMeters) {
    if (brick.nx <= 0 || brick.ny <= 0 || brick.nz <= 0 ||
        !std::isfinite(brick.halfExtentMeters) || !std::isfinite(brick.topMeters) ||
        !(brick.halfExtentMeters > 0.0) || !(brick.topMeters > 0.0) ||
        !std::isfinite(brick.centerXMeters) || !std::isfinite(brick.centerYMeters)) {
        return std::nullopt;
    }
    const double hx = brick.halfExtentMeters / static_cast<double>(brick.nx);
    const double hy = brick.halfExtentMeters / static_cast<double>(brick.ny);
    const double hz = brick.topMeters / (2.0 * static_cast<double>(brick.nz));
    const auto at = [&](const double ox, const double oy, const double oz) {
        const auto sample = sampleBrickTrilinear(brick, xMeters + ox, yMeters + oy, zMeters + oz);
        // Value times coverage: renormalised trilinear keeps a value constant right
        // up to a hole boundary, so the raw field has no gradient there. Folding
        // coverage in gives the boundary its own falloff, which is what the
        // shading needs to see at the edge of known data.
        return sample.has_value() ? sample->value01 * sample->coverage : 0.0F;
    };
    if (!sampleBrickTrilinear(brick, xMeters, yMeters, zMeters).has_value()) return std::nullopt;
    EnuVector normal{
        -static_cast<double>(at(hx, 0.0, 0.0) - at(-hx, 0.0, 0.0)),
        -static_cast<double>(at(0.0, hy, 0.0) - at(0.0, -hy, 0.0)),
        -static_cast<double>(at(0.0, 0.0, hz) - at(0.0, 0.0, -hz)),
    };
    const double length =
        std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
    if (!(length > 1e-9)) return std::nullopt;
    normal.x /= length;
    normal.y /= length;
    normal.z /= length;
    return normal;
}

std::optional<RayBoxHit> intersectVolumeBox(const VolumeBrick& brick, const double eye[3],
                                            const double dir[3]) {
    if (!std::isfinite(brick.centerXMeters) || !std::isfinite(brick.centerYMeters) ||
        !std::isfinite(brick.halfExtentMeters) || brick.halfExtentMeters <= 0.0 ||
        !std::isfinite(brick.topMeters) || brick.topMeters <= 0.0) {
        return std::nullopt;
    }
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(eye[axis]) || !std::isfinite(dir[axis])) return std::nullopt;
    }
    const double bounds[3][2] = {
        {brick.centerXMeters - brick.halfExtentMeters, brick.centerXMeters + brick.halfExtentMeters},
        {brick.centerYMeters - brick.halfExtentMeters, brick.centerYMeters + brick.halfExtentMeters},
        {0.0, brick.topMeters},
    };
    double tEnter = 0.0;
    double tExit = std::numeric_limits<double>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(dir[axis]) < 1e-12) {
            if (eye[axis] < bounds[axis][0] || eye[axis] > bounds[axis][1]) return std::nullopt;
            continue;
        }
        double t0 = (bounds[axis][0] - eye[axis]) / dir[axis];
        double t1 = (bounds[axis][1] - eye[axis]) / dir[axis];
        if (t0 > t1) std::swap(t0, t1);
        tEnter = std::max(tEnter, t0);
        tExit = std::min(tExit, t1);
        if (tEnter > tExit) return std::nullopt;
    }
    return RayBoxHit{tEnter, tExit};
}

Rgba evaluateTransfer(const std::vector<RgbaStop>& stops, const float value01) {
    if (stops.empty()) return {};
    if (value01 <= stops.front().value) {
        const auto& s = stops.front();
        return {s.r, s.g, s.b, s.a};
    }
    if (value01 >= stops.back().value) {
        const auto& s = stops.back();
        return {s.r, s.g, s.b, s.a};
    }
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (value01 <= stops[i].value) {
            const RgbaStop& lo = stops[i - 1];
            const RgbaStop& hi = stops[i];
            const float span = hi.value - lo.value;
            const float t = span > 0.0F ? (value01 - lo.value) / span : 0.0F;
            return {
                lo.r + (hi.r - lo.r) * t,
                lo.g + (hi.g - lo.g) * t,
                lo.b + (hi.b - lo.b) * t,
                lo.a + (hi.a - lo.a) * t,
            };
        }
    }
    const auto& s = stops.back();
    return {s.r, s.g, s.b, s.a};
}

} // namespace cappedweather
