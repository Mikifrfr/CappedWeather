// P0-5, P0-6, P0-9 / P1-28, P1-32 volume-brick regressions.
// Worker lane: memory & concurrency.
//
// These tests use the public VolumeBrick API only: a hand-built brick (the
// header explicitly allows an empty mask), synthetic DecodedChunks, and the
// public samplers. No GPU and no decoder dependency, so they run everywhere.

#include "core/level2_decoder.hpp"
#include "core/product.hpp"
#include "core/radar_geometry.hpp"
#include "core/volume_brick.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

using namespace cappedweather;

namespace {

int failures = 0;

void checkImpl(const bool condition, const char* expression, const int line) {
    if (condition) return;
    std::cerr << "audit_volume_tests.cpp:" << line << ": check failed: " << expression << '\n';
    ++failures;
}

#define CHECK(expression) checkImpl(static_cast<bool>(expression), #expression, __LINE__)

constexpr std::size_t kReflectivity = static_cast<std::size_t>(ProductKind::Reflectivity);
constexpr std::size_t kVelocity = static_cast<std::size_t>(ProductKind::Velocity);
constexpr std::size_t kCorrelation =
    static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
constexpr std::size_t kDifferentialReflectivity =
    static_cast<std::size_t>(ProductKind::DifferentialReflectivity);

VolumeBrickDims boxDims(const int nx, const int ny, const int nz) {
    VolumeBrickDims dims;
    dims.nx = nx;
    dims.ny = ny;
    dims.nz = nz;
    dims.halfExtentMeters = 150000.0;
    dims.topMeters = 20000.0;
    return dims;
}

// One ray with a single non-missing gate in `product`. Codes are the raw
// 16-bit values buildVolumeBrick consumes, not physical units.
DecodedRay singleGateRay(const ProductKind product, const std::uint16_t code,
                         const float azimuth, const float elevation,
                         const std::uint8_t elevationNumber, const std::size_t gate = 2) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.elevationDegrees = elevation;
    ray.elevationNumber = elevationNumber;
    ray.gateCount = 8;
    const auto index = static_cast<std::size_t>(product);
    ray.fields.at(index).assign(8, 0);
    ray.fields.at(index).at(gate) = code;
    ray.firstGateByProduct.at(index) = 0;
    ray.gateSpacingByProduct.at(index) = 1000;
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 66.0F;
    return ray;
}

void testDegenerateDimsReturnEmptyBrick() {
    const DecodedChunk chunk; // no rays: only the entry validation matters
    VolumeBrickDims dims = boxDims(16, 16, 16);

    const auto expectEmpty = [&](VolumeBrickDims candidate) {
        const VolumeBrick brick = buildVolumeBrick(chunk, ProductKind::Reflectivity, candidate);
        CHECK(brick.value.empty());
        CHECK(brick.present.empty());
        CHECK(brick.interpolated.empty());
        CHECK(brick.nx == 0);
        CHECK(brick.ny == 0);
        CHECK(brick.nz == 0);
    };

    dims.nx = 0;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.ny = -1;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.nz = 0;
    expectEmpty(dims);

    dims = boxDims(16, 16, 16);
    dims.halfExtentMeters = 0.0;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.halfExtentMeters = -150000.0;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.halfExtentMeters = std::numeric_limits<double>::quiet_NaN();
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.halfExtentMeters = std::numeric_limits<double>::infinity();
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.topMeters = 0.0;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.topMeters = -1.0;
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.topMeters = std::numeric_limits<double>::quiet_NaN();
    expectEmpty(dims);

    // A finite box whose ENU centre is not finite cannot address any voxel.
    dims = boxDims(16, 16, 16);
    dims.centerXMeters = std::numeric_limits<double>::quiet_NaN();
    expectEmpty(dims);
    dims = boxDims(16, 16, 16);
    dims.centerYMeters = std::numeric_limits<double>::infinity();
    expectEmpty(dims);

    // Three int-sized axes overflow size_t: the voxel count must be rejected,
    // not wrapped to a small vector that the splat loop then writes past.
    dims = boxDims(16, 16, 16);
    dims.nx = std::numeric_limits<int>::max();
    dims.ny = std::numeric_limits<int>::max();
    dims.nz = std::numeric_limits<int>::max();
    expectEmpty(dims);
}

void testNonFiniteGateGeometryIsRejected() {
    const VolumeBrickDims dims = boxDims(16, 16, 16);
    const auto buildOne = [&](const float azimuth, const float elevation,
                              const std::uint8_t elevationNumber) {
        DecodedChunk chunk;
        chunk.rays.push_back(singleGateRay(ProductKind::Reflectivity, 146, azimuth, elevation,
                                           elevationNumber));
        return buildVolumeBrick(chunk, ProductKind::Reflectivity, dims);
    };

    const auto expectNoVoxel = [](const VolumeBrick& brick) {
        CHECK(brick.measuredVoxels == 0);
        for (const auto flag : brick.present) CHECK(flag == 0);
    };

    expectNoVoxel(buildOne(std::numeric_limits<float>::quiet_NaN(), 0.5F, 1));
    expectNoVoxel(buildOne(std::numeric_limits<float>::infinity(), 0.5F, 1));
    expectNoVoxel(buildOne(90.0F, std::numeric_limits<float>::quiet_NaN(), 1));
    expectNoVoxel(buildOne(90.0F, std::numeric_limits<float>::infinity(), 1));
    // P0-5 supplemental: unnumbered sweep identity used std::lround() on the
    // elevation before any finite gate check. A non-finite elevation with
    // elevationNumber 0 must not reach that cast.
    expectNoVoxel(buildOne(90.0F, std::numeric_limits<float>::quiet_NaN(), 0));

    // A corrupt unnumbered ray must not poison a finite unnumbered ray in the
    // same chunk: the valid gate is still splatted, the NaN one is skipped.
    DecodedChunk mixed;
    mixed.rays.push_back(singleGateRay(ProductKind::Reflectivity, 146, 90.0F,
                                       std::numeric_limits<float>::quiet_NaN(), 0, 1));
    mixed.rays.push_back(singleGateRay(ProductKind::Reflectivity, 146, 90.0F, 0.5F, 0, 2));
    const VolumeBrick brick = buildVolumeBrick(mixed, ProductKind::Reflectivity, dims);
    CHECK(brick.measuredVoxels == 1);
}

// Sparse half-box brick: dense west half, empty east half. A finite brick has a
// non-zero x gradient here, so a nullopt below is caused by a non-finite
// geometry field rather than by a flat field.
VolumeBrick sparseBrick() {
    VolumeBrick brick;
    brick.nx = 4;
    brick.ny = 4;
    brick.nz = 4;
    brick.halfExtentMeters = 2000.0;
    brick.topMeters = 2000.0;
    brick.value.assign(64, 0);
    brick.present.assign(64, 0);
    for (int iz = 0; iz < 4; ++iz) {
        for (int iy = 0; iy < 4; ++iy) {
            for (int ix = 0; ix < 2; ++ix) {
                const auto flat = static_cast<std::size_t>((iz * 4 + iy) * 4 + ix);
                brick.value.at(flat) = 255;
                brick.present.at(flat) = 1;
            }
        }
    }
    return brick;
}

void testSamplersRejectShortVectors() {
    VolumeBrick brick;
    brick.nx = 4;
    brick.ny = 4;
    brick.nz = 4;
    brick.halfExtentMeters = 1000.0;
    brick.topMeters = 1000.0;

    // The header allows a hand-built brick with no mask at all.
    CHECK(!sampleBrickNearest(brick, 0.0, 0.0, 500.0).has_value());
    CHECK(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());
    CHECK(!brickSurfaceNormal(brick, 0.0, 0.0, 500.0).has_value());

    brick.value.assign(64, 255); // present empty
    CHECK(!sampleBrickNearest(brick, 0.0, 0.0, 500.0).has_value());
    CHECK(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());

    brick.present.assign(64, 1); // value too short for flat 42 and its neighbours
    brick.value.assign(3, 200);
    CHECK(!sampleBrickNearest(brick, 0.0, 0.0, 500.0).has_value());
    CHECK(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());

    brick.value.assign(64, 255); // present too short instead
    brick.present.assign(1, 1);
    CHECK(!sampleBrickNearest(brick, 0.0, 0.0, 500.0).has_value());
    CHECK(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());

    // A one-element brick read at its own voxel is in range and still works.
    VolumeBrick one;
    one.nx = 1;
    one.ny = 1;
    one.nz = 1;
    one.halfExtentMeters = 1000.0;
    one.topMeters = 1000.0;
    one.value.assign(1, 255);
    one.present.assign(1, 1);
    const auto sample = sampleBrickNearest(one, 0.0, 0.0, 500.0);
    CHECK(sample.has_value());
    CHECK(std::fabs(static_cast<double>(*sample) - 1.0) < 1e-6);
}

void testSamplersRejectNonFiniteBrickGeometry() {
    const VolumeBrick finite = sparseBrick();
    CHECK(brickSurfaceNormal(finite, -100.0, 0.0, 1000.0).has_value());

    double eye[3] = {0.0, -10000.0, 500.0};
    double dir[3] = {0.0, 1.0, 0.0};
    CHECK(intersectVolumeBox(finite, eye, dir).has_value());

    const auto probe = [&](VolumeBrick brick) {
        CHECK(!sampleBrickNearest(brick, 0.0, 0.0, 500.0).has_value());
        CHECK(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());
        CHECK(!brickSurfaceNormal(brick, -100.0, 0.0, 1000.0).has_value());
        CHECK(!intersectVolumeBox(brick, eye, dir).has_value());
    };

    VolumeBrick brick = finite;
    brick.centerXMeters = std::numeric_limits<double>::quiet_NaN();
    probe(brick);
    brick = finite;
    brick.centerYMeters = std::numeric_limits<double>::infinity();
    probe(brick);
    brick = finite;
    brick.halfExtentMeters = std::numeric_limits<double>::quiet_NaN();
    probe(brick);
    brick = finite;
    brick.topMeters = std::numeric_limits<double>::quiet_NaN();
    probe(brick);
    brick = finite;
    brick.halfExtentMeters = std::numeric_limits<double>::infinity();
    probe(brick);
}

// P1-28: Reflectivity keeps the strongest return in a voxel; every other
// product keeps the first gate (deterministic, nearest-first within a ray), not
// the maximum. Two gates of one ray land in the same 1x1x1 voxel.
void testCollisionPolicyPerProduct() {
    DecodedChunk chunk;
    DecodedRay ray;
    ray.azimuthDegrees = 90.0F;
    ray.elevationDegrees = 0.5F;
    ray.elevationNumber = 1;
    ray.gateCount = 2;
    const auto set = [&](const std::size_t index, const std::uint16_t low,
                         const std::uint16_t high, const float scale, const float offset) {
        ray.fields.at(index) = {low, high};
        ray.firstGateByProduct.at(index) = 0;
        ray.gateSpacingByProduct.at(index) = 1000;
        ray.scaleByProduct.at(index) = scale;
        ray.offsetByProduct.at(index) = offset;
    };
    // 40 then 60 dBZ: max wins for reflectivity.
    set(kReflectivity, 146, 186, 2.0F, 66.0F);
    // 0.2 then 0.9: first wins for CC (max would hide the low-CC gate).
    set(kCorrelation, 200, 900, 1000.0F, 0.0F);
    // -30 then +30 m/s: first wins for velocity.
    set(kVelocity, 69, 189, 2.0F, 129.0F);
    // -2 then +2 dB: first wins for ZDR.
    set(kDifferentialReflectivity, 97, 161, 16.0F, 129.0F);
    chunk.rays.push_back(ray);

    VolumeBrickDims dims = boxDims(1, 1, 1);
    dims.halfExtentMeters = 300000.0;
    dims.topMeters = 30000.0;

    const auto build = [&](const ProductKind product) {
        const VolumeBrick brick = buildVolumeBrick(chunk, product, dims);
        CHECK(brick.measuredVoxels == 1);
        CHECK(brick.present.size() == 1 && brick.present.front() == 1);
        CHECK(brick.value.size() == 1);
        return brick.value.front();
    };

    const int reflectivity = build(ProductKind::Reflectivity);
    CHECK(reflectivity >= 180); // 60 dBZ quantized, not the first 40 dBZ
    const int correlation = build(ProductKind::CorrelationCoefficient);
    CHECK(correlation <= 60); // 0.2 quantized, not the later 0.9
    const int velocity = build(ProductKind::Velocity);
    CHECK(velocity <= 100); // -30 m/s, not the later +30
    const int zdr = build(ProductKind::DifferentialReflectivity);
    CHECK(zdr <= 120); // -2 dB, not the later +2
}

DecodedRay fillTestRay(const std::uint8_t elevationNumber, const float elevation,
                       const std::size_t gate, const double dbz, const bool sampledEmpty) {
    DecodedRay ray;
    ray.azimuthDegrees = 90.0F;
    ray.elevationDegrees = elevation;
    ray.elevationNumber = elevationNumber;
    ray.fields.at(kReflectivity).assign(200, 0);
    if (!sampledEmpty) {
        ray.fields.at(kReflectivity).at(gate) =
            static_cast<std::uint16_t>(dbz * 2.0 + 66.0);
    }
    ray.firstGateByProduct.at(kReflectivity) = 0;
    ray.gateSpacingByProduct.at(kReflectivity) = 1000;
    ray.scaleByProduct.at(kReflectivity) = 2.0F;
    ray.offsetByProduct.at(kReflectivity) = 66.0F;
    ray.gateCount = 200;
    return ray;
}

// P1-32: a tilt that was sampled and came back empty in this column is a hole,
// not an interpolation gap. Only genuinely adjacent sweeps may be bridged.
void testFillDoesNotBridgeSampledEmptyTilt() {
    const VolumeBrickDims dims = boxDims(8, 8, 64);
    const EnuPoint low = gateEnu(90.0, gateCenterSlantRange(0, 1000, 100), 0.5);
    const EnuPoint high = gateEnu(90.0, gateCenterSlantRange(0, 1000, 100), 5.0);

    DecodedChunk withEmptyTilt;
    withEmptyTilt.rays.push_back(fillTestRay(1, 0.5F, 100, 50.0, false));
    withEmptyTilt.rays.push_back(fillTestRay(2, 2.5F, 100, 0.0, true)); // sampled, empty
    withEmptyTilt.rays.push_back(fillTestRay(3, 5.0F, 100, 20.0, false));

    const VolumeBrick holed =
        buildVolumeBrick(withEmptyTilt, ProductKind::Reflectivity, dims);
    const auto lowIndex = brickIndexOf(holed, low.x, low.y, low.z);
    const auto highIndex = brickIndexOf(holed, high.x, high.y, high.z);
    CHECK(lowIndex.has_value());
    CHECK(highIndex.has_value());
    CHECK(lowIndex->ix == highIndex->ix && lowIndex->iy == highIndex->iy);
    CHECK(highIndex->iz > lowIndex->iz + 1);
    CHECK(holed.measuredVoxels == 2);
    CHECK(holed.interpolatedVoxels == 0);
    CHECK(holed.interpolatedTilts == 0);
    for (int iz = lowIndex->iz + 1; iz < highIndex->iz; ++iz) {
        CHECK(holed.present.at(brickFlatIndex(holed, lowIndex->ix, lowIndex->iy, iz)) == 0);
    }

    // Control: remove the sampled-empty sweep and the same two measured sweeps
    // are adjacent, so the column is bridged exactly as before.
    DecodedChunk adjacent;
    adjacent.rays.push_back(fillTestRay(1, 0.5F, 100, 50.0, false));
    adjacent.rays.push_back(fillTestRay(3, 5.0F, 100, 20.0, false));
    const VolumeBrick bridged =
        buildVolumeBrick(adjacent, ProductKind::Reflectivity, dims);
    const auto bridgedLow = brickIndexOf(bridged, low.x, low.y, low.z);
    const auto bridgedHigh = brickIndexOf(bridged, high.x, high.y, high.z);
    CHECK(bridgedLow.has_value());
    CHECK(bridgedHigh.has_value());
    CHECK(bridgedLow->ix == bridgedHigh->ix && bridgedLow->iy == bridgedHigh->iy);
    CHECK(bridgedHigh->iz > bridgedLow->iz + 1);
    CHECK(bridged.measuredVoxels == 2);
    CHECK(bridged.interpolatedVoxels ==
          static_cast<std::size_t>(bridgedHigh->iz - bridgedLow->iz - 1));
    for (int iz = bridgedLow->iz; iz <= bridgedHigh->iz; ++iz) {
        CHECK(bridged.present.at(brickFlatIndex(bridged, bridgedLow->ix, bridgedLow->iy, iz)) ==
              1);
    }
}

} // namespace

int runAuditVolumeTests() {
    testDegenerateDimsReturnEmptyBrick();
    testNonFiniteGateGeometryIsRejected();
    testSamplersRejectShortVectors();
    testSamplersRejectNonFiniteBrickGeometry();
    testCollisionPolicyPerProduct();
    testFillDoesNotBridgeSampledEmptyTilt();
    if (failures != 0) {
        std::cerr << "audit volume lane: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "audit volume lane passed\n";
    return 0;
}
