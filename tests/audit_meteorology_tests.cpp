// P1-9..P1-26, P1-29/P1-30/P1-33 and P2-10 meteorology & 3D shader
// regressions. Each test is a focused synthetic reproduction of the audit
// report's trigger, so a regression fails with a named check instead of a
// whole-volume replay.
//
// The lane is self-contained: it builds DecodedChunk/DecodedRay values with the
// same packed-gate conventions the decoders produce (NEXRAD Message 31 scale /
// offset where relevant) and reads no fixtures, so it also runs on machines
// without HDF5/netCDF. Source-level assertions cover the GLSL shader and its
// embedded HLSL copy, which cannot be exercised without a GPU here.

#include "core/bright_band.hpp"
#include "core/circulation_detector.hpp"
#include "core/debris_detector.hpp"
#include "core/derived_products.hpp"
#include "core/glm_l2_reader.hpp"
#include "core/hail_detector.hpp"
#include "core/level2_decoder.hpp"
#include "core/odim_reader.hpp"
#include "core/product.hpp"
#include "core/radar_geometry.hpp"
#include "core/shear_grid.hpp"
#include "core/srh.hpp"
#include "core/tbss_detector.hpp"
#include "core/velocity_processing.hpp"
#include "core/volume_spill.hpp"
#include "core/zdr_column.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef CAPPEDWEATHER_EXPECT_HDF5
#include <hdf5.h>
#endif
#ifdef CAPPEDWEATHER_EXPECT_NETCDF
#include <netcdf.h>
#endif

namespace {

using namespace cappedweather;

struct AuditFailure : std::runtime_error {
    AuditFailure() : std::runtime_error("audit check failed") {}
};

void require(const bool condition, const char* expression, const char* file, const int line) {
    if (condition) return;
    std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
    throw AuditFailure{};
}

#define CHECK(expression) require(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

constexpr double kPi = 3.14159265358979323846;

std::uint16_t encodeVelocity(const double metersPerSecond) {
    const auto encoded = std::llround(metersPerSecond * 2.0 + 129.0);
    return static_cast<std::uint16_t>(std::clamp<long long>(encoded, 0, 65535));
}

std::uint16_t encodeReflectivity(const double dbz) {
    const auto encoded = std::llround(dbz * 2.0 + 66.0);
    return static_cast<std::uint16_t>(std::clamp<long long>(encoded, 0, 65535));
}

std::uint16_t encodeCorrelation(const double cc) {
    const auto encoded = std::llround(cc * 100.0);
    return static_cast<std::uint16_t>(std::clamp<long long>(encoded, 0, 65535));
}

// Generic ray with per-product geometry so a test can give one moment a range
// table that differs from the other (the P1-13/P1-24 trigger).
DecodedRay makeRay(const float azimuth, const float azimuthResolution, const std::uint8_t elevNum,
                   const float elevDegrees, const int reflFirstGate, const int reflSpacing,
                   const std::size_t reflGates, const double reflDbz, const int velFirstGate = 0,
                   const int velSpacing = 0, const std::size_t velGates = 0) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = azimuthResolution;
    ray.elevationNumber = elevNum;
    ray.elevationDegrees = elevDegrees;
    const auto reflIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields[reflIndex].assign(reflGates, encodeReflectivity(reflDbz));
    ray.firstGateByProduct[reflIndex] = static_cast<std::int16_t>(reflFirstGate);
    ray.gateSpacingByProduct[reflIndex] = static_cast<std::uint16_t>(reflSpacing);
    ray.scaleByProduct[reflIndex] = 2.0F;
    ray.offsetByProduct[reflIndex] = 66.0F;
    if (velGates > 0) {
        const auto velIndex = static_cast<std::size_t>(ProductKind::Velocity);
        ray.fields[velIndex].assign(velGates, 129);
        ray.firstGateByProduct[velIndex] = static_cast<std::int16_t>(velFirstGate);
        ray.gateSpacingByProduct[velIndex] = static_cast<std::uint16_t>(velSpacing);
        ray.scaleByProduct[velIndex] = 2.0F;
        ray.offsetByProduct[velIndex] = 129.0F;
    }
    return ray;
}

// ---------------------------------------------------------------------------
// P1-9/P1-10/P1-11 velocity processing
// ---------------------------------------------------------------------------

void testVelocityGapResetsPrevious() {
    DecodedRay ray = makeRay(0.0F, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 3);
    const auto velIndex = static_cast<std::size_t>(ProductKind::Velocity);
    // +20, missing, -20 at Nyquist 25. A stale +20 would fold -20 to +30;
    // the gap reset must leave the third gate at -20.
    ray.fields[velIndex] = {encodeVelocity(20.0), 1, encodeVelocity(-20.0)};
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(ray);
    const auto out = processVelocity(
        chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
    CHECK(out.size() == 1);
    CHECK(out[0].size() == 3);
    CHECK(std::isfinite(out[0][0]) && std::abs(out[0][0] - 20.0) < 0.01);
    CHECK(!std::isfinite(out[0][1]));
    CHECK(std::isfinite(out[0][2]) && std::abs(out[0][2] + 20.0) < 0.01);
}

void testVelocityOutOfNyquistIsNotFolded() {
    // Single ray: preserved 80 m/s followed by a 10 m/s gate. The second gate
    // must not be snapped toward the preserved value (which would make 60).
    {
        DecodedRay ray = makeRay(0.0F, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 2);
        const auto velIndex = static_cast<std::size_t>(ProductKind::Velocity);
        ray.fields[velIndex] = {encodeVelocity(80.0), encodeVelocity(10.0)};
        DecodedChunk chunk;
        chunk.radarId = "KTLX";
        chunk.rays.push_back(ray);
        const auto out = processVelocity(
            chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
        CHECK(std::isfinite(out[0][0]) && std::abs(out[0][0] - 80.0) < 0.01);
        CHECK(std::isfinite(out[0][1]) && std::abs(out[0][1] - 10.0) < 0.01);
    }
    // Physically implausible raw values fail closed.
    {
        DecodedRay ray = makeRay(0.0F, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 1);
        ray.fields[static_cast<std::size_t>(ProductKind::Velocity)] = {encodeVelocity(100.0)};
        DecodedChunk chunk;
        chunk.radarId = "KTLX";
        chunk.rays.push_back(ray);
        const auto out = processVelocity(
            chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
        CHECK(!std::isfinite(out[0][0]));
    }
    // Azimuth pass: a preserved 80 m/s gate beside 0 m/s must keep 80, not
    // fold to -20. Both rays are adjacent (1 degree, 1 degree beamwidth).
    {
        DecodedChunk chunk;
        chunk.radarId = "KTLX";
        for (float azimuth : {0.0F, 1.0F}) {
            DecodedRay ray =
                makeRay(azimuth, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 1);
            ray.fields[static_cast<std::size_t>(ProductKind::Velocity)] = {129};
            chunk.rays.push_back(ray);
        }
        chunk.rays[1].fields[static_cast<std::size_t>(ProductKind::Velocity)][0] =
            encodeVelocity(80.0);
        const auto out = processVelocity(
            chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
        CHECK(std::isfinite(out[1][0]) && std::abs(out[1][0] - 80.0) < 0.01);
    }
    // A genuinely folded current gate still unfolds toward an adjacent ray.
    {
        DecodedChunk chunk;
        chunk.radarId = "KTLX";
        for (float azimuth : {0.0F, 1.0F}) {
            DecodedRay ray =
                makeRay(azimuth, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 1);
            ray.fields[static_cast<std::size_t>(ProductKind::Velocity)] = {129};
            ray.nyquistMetersPerSecond = 10.0F;
            chunk.rays.push_back(ray);
        }
        chunk.rays[0].fields[static_cast<std::size_t>(ProductKind::Velocity)][0] =
            encodeVelocity(20.0);
        chunk.rays[1].fields[static_cast<std::size_t>(ProductKind::Velocity)][0] =
            encodeVelocity(-8.0);
        const auto out = processVelocity(
            chunk, {VelocityProcessingMode::Dealiased, 10.0, 0.0, 0.0, 90.0});
        CHECK(std::isfinite(out[1][0]) && std::abs(out[1][0] - 12.0) < 0.01);
    }
}

void testVelocityAzimuthGapNotJoined() {
    // 100 -> 200 degrees is a missing sector: the second ray must not be
    // unfolded against the distant first ray. The current gate (-8) is inside
    // Nyquist, so only the gap rule can suppress the join; if it were joined
    // it would fold toward +20 to +12.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (float azimuth : {100.0F, 200.0F}) {
        DecodedRay ray =
            makeRay(azimuth, 1.0F, 1, 0.5F, 0, 250, 0, 0.0, 10000, 250, 1);
        ray.fields[static_cast<std::size_t>(ProductKind::Velocity)] = {129};
        ray.nyquistMetersPerSecond = 10.0F;
        chunk.rays.push_back(ray);
    }
    chunk.rays[0].fields[static_cast<std::size_t>(ProductKind::Velocity)][0] =
        encodeVelocity(20.0);
    chunk.rays[1].fields[static_cast<std::size_t>(ProductKind::Velocity)][0] =
        encodeVelocity(-8.0);
    const auto out = processVelocity(
        chunk, {VelocityProcessingMode::Dealiased, 10.0, 0.0, 0.0, 90.0});
    CHECK(std::isfinite(out[1][0]) && std::abs(out[1][0] + 8.0) < 0.01);

    // Control: the same pair 1 degree apart is unfolded (-8 -> 12), proving
    // the gap rejection, not the fold rule, suppressed the distant join.
    DecodedChunk adjacent = chunk;
    adjacent.rays[1].azimuthDegrees = 101.0F;
    const auto joined = processVelocity(
        adjacent, {VelocityProcessingMode::Dealiased, 10.0, 0.0, 0.0, 90.0});
    CHECK(std::isfinite(joined[1][0]) && std::abs(joined[1][0] - 12.0) < 0.01);
}

// ---------------------------------------------------------------------------
// P1-12/P1-13/P1-14 circulation detection
// ---------------------------------------------------------------------------

struct VelocityGeometry {
    int firstGate = 10000;
    int spacing = 250;
    std::size_t gates = 200;
};

struct CoupletTilt {
    std::uint8_t number = 1;
    float elevationDegrees = 0.5F;
    double reflectivityA = 45.0;
    double reflectivityB = 45.0;
};

// A/B couplet pair at 90/91 degrees plus a far filler ray that breaks the
// 91 -> 90 wraparound pair, matching the synthetic pattern in core_tests.
DecodedChunk makeCoupletChunk(const std::vector<CoupletTilt>& tilts,
                              const VelocityGeometry& a = {},
                              const VelocityGeometry& b = {}) {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (const auto& tilt : tilts) {
        chunk.rays.push_back(makeRay(90.0F, 1.0F, tilt.number, tilt.elevationDegrees, 10000, 250,
                                     a.gates, tilt.reflectivityA, a.firstGate, a.spacing,
                                     a.gates));
        chunk.rays.push_back(makeRay(91.0F, 1.0F, tilt.number, tilt.elevationDegrees, 10000, 250,
                                     a.gates, tilt.reflectivityB, b.firstGate, b.spacing,
                                     b.gates));
        chunk.rays.push_back(makeRay(200.0F, 1.0F, tilt.number, tilt.elevationDegrees, 10000, 250,
                                     a.gates, 10.0, a.firstGate, a.spacing, a.gates));
    }
    return chunk;
}

std::vector<std::vector<float>> makeCoupletGrid(const DecodedChunk& chunk, const double neg,
                                                const double pos, const std::size_t firstGate,
                                                const std::size_t lastGate) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<std::vector<float>> grid(chunk.rays.size());
    for (std::size_t r = 0; r < chunk.rays.size(); ++r) {
        grid[r].assign(chunk.rays[r].fields.at(
                           static_cast<std::size_t>(ProductKind::Velocity)).size(),
                       nan);
        const double value = (r % 3 == 0) ? neg : (r % 3 == 1 ? pos : 0.0);
        if (r % 3 == 2) continue;
        for (std::size_t g = firstGate; g <= lastGate && g < grid[r].size(); ++g)
            grid[r][g] = static_cast<float>(value);
    }
    return grid;
}

void testCirculationRequiresBothRayReflectivity() {
    auto chunk = makeCoupletChunk({{1, 0.5F}, {2, 4.0F}});
    auto grid = makeCoupletGrid(chunk, -30.0, 30.0, 150, 160);
    CHECK(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).size() == 1);

    // One side of the pair has no REF moment: the max-wins hole is closed.
    auto missingOne = chunk;
    for (std::size_t r = 1; r < missingOne.rays.size(); r += 3)
        missingOne.rays[r].fields[static_cast<std::size_t>(ProductKind::Reflectivity)].clear();
    CHECK(detectCirculations(missingOne, grid, 35.333, -97.278, 370.0, {}).empty());

    // One side in weak echo: the lower of the two values must gate, not the max.
    auto weakOne = chunk;
    for (std::size_t r = 1; r < weakOne.rays.size(); r += 3)
        std::fill(weakOne.rays[r].fields[static_cast<std::size_t>(ProductKind::Reflectivity)].begin(),
                  weakOne.rays[r].fields[static_cast<std::size_t>(ProductKind::Reflectivity)].end(),
                  encodeReflectivity(10.0));
    CHECK(detectCirculations(weakOne, grid, 35.333, -97.278, 370.0, {}).empty());
}

void testCirculationRayBUsesItsOwnRangeTable() {
    const VelocityGeometry a{10000, 250, 200};
    const VelocityGeometry b{8000, 500, 200};
    auto chunk = makeCoupletChunk({{1, 0.5F}, {2, 4.0F}}, a, b);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<std::vector<float>> grid(chunk.rays.size());
    for (std::size_t r = 0; r < chunk.rays.size(); ++r)
        grid[r].assign(chunk.rays[r].fields.at(
                           static_cast<std::size_t>(ProductKind::Velocity)).size(),
                       nan);
    // Couplet at 47.5-50.0 km: negative on ray A's gate table, positive on
    // ray B's. Using the same index for both reads way out at 88-90 km, where
    // the B grid is empty, so the old bug produced no detection.
    for (std::size_t r = 0; r < chunk.rays.size(); ++r) {
        if (r % 3 == 0) {
            for (std::size_t g = 150; g <= 160; ++g) grid[r][g] = -30.0F;
        } else if (r % 3 == 1) {
            for (std::size_t g = 150; g <= 160; ++g) {
                const double slant = 10000.0 + static_cast<double>(g) * 250.0;
                const auto mapped = gateIndexForSlantRange(slant, b.firstGate, b.spacing,
                                                           b.gates);
                CHECK(mapped.has_value());
                grid[r][*mapped] = 30.0F;
            }
        }
    }
    const auto dets = detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {});
    CHECK(dets.size() == 1);
    CHECK(std::abs(dets.front().maxDeltaVelocityMetersPerSecond - 60.0) < 0.01);
}

void testCirculationSkipsAtMostOneMissingTilt() {
    // Elevation numbers 1 and 4 (two missing tilts between) must not merge.
    auto far = makeCoupletChunk({{1, 0.5F}, {4, 4.5F}});
    auto farGrid = makeCoupletGrid(far, -30.0, 30.0, 150, 160);
    CHECK(detectCirculations(far, farGrid, 35.333, -97.278, 370.0, {}).empty());

    // One skipped tilt (1 -> 3) is allowed to form a continuous column.
    auto near = makeCoupletChunk({{1, 0.5F}, {3, 4.0F}});
    auto nearGrid = makeCoupletGrid(near, -30.0, 30.0, 150, 160);
    const auto dets = detectCirculations(near, nearGrid, 35.333, -97.278, 370.0, {});
    CHECK(dets.size() == 1);
    CHECK(dets.front().tiltCount == 2);
}

// ---------------------------------------------------------------------------
// P1-15/P1-16/P1-17 shear grid
// ---------------------------------------------------------------------------

DecodedChunk makeShearChunk(const std::vector<float>& azimuths, const float azimuthResolution,
                            const int firstGate, const int spacing, const std::size_t gates,
                            const double reflectivityDbz) {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (const float azimuth : azimuths) {
        DecodedRay ray = makeRay(azimuth, azimuthResolution, 1, 0.5F, firstGate, spacing, gates,
                                 reflectivityDbz, firstGate, spacing, gates);
        chunk.rays.push_back(ray);
    }
    return chunk;
}

std::vector<std::vector<float>> shearGridFor(const DecodedChunk& chunk,
                                             const double shearPerMeter,
                                             const float centerAzimuth) {
    std::vector<std::vector<float>> grid(chunk.rays.size());
    for (std::size_t r = 0; r < chunk.rays.size(); ++r) {
        const auto& ray = chunk.rays[r];
        const auto& vel = ray.fields.at(static_cast<std::size_t>(ProductKind::Velocity));
        grid[r].assign(vel.size(), std::numeric_limits<float>::quiet_NaN());
        const int firstGate = ray.firstGateByProduct.at(
            static_cast<std::size_t>(ProductKind::Velocity));
        const int spacing = ray.gateSpacingByProduct.at(
            static_cast<std::size_t>(ProductKind::Velocity));
        const double dAz = std::fmod(static_cast<double>(ray.azimuthDegrees - centerAzimuth) + 540.0,
                                     360.0) -
                            180.0;
        for (std::size_t g = 0; g < grid[r].size(); ++g) {
            const double slant = static_cast<double>(firstGate) + static_cast<double>(g) * spacing;
            grid[r][g] = static_cast<float>(shearPerMeter * slant * dAz * kPi / 180.0);
        }
    }
    return grid;
}

void testShearCloseRangeFloor() {
    const std::vector<float> azimuths{0.0F, 0.5F, 1.0F};
    auto chunk = makeShearChunk(azimuths, 0.5F, 5000, 250, 3, 45.0);
    // 0.008 s^-1 is above the configured 0.006 but below the 0.5 m/s per
    // half-degree beam arc floor (~0.011 s^-1 at 5 km), so it must stay quiet.
    auto weak = shearGridFor(chunk, 0.008, 0.5F);
    CHECK(computeShearGrid(chunk, weak, 35.333, -97.278, {}).empty());
    // 0.02 s^-1 clears the floor with zero residual.
    auto strong = shearGridFor(chunk, 0.02, 0.5F);
    CHECK(!computeShearGrid(chunk, strong, 35.333, -97.278, {}).empty());
}

void testShearWrapsAcrossNorth() {
    // Full circle, 5-degree spacing. With only three rays per window and
    // minSamples 5, the north cell is reachable only when the first/last rays
    // wrap. A sector scan must not wrap; this one does.
    std::vector<float> azimuths;
    for (int step = 0; step < 72; ++step) azimuths.push_back(static_cast<float>(step * 5));
    auto chunk = makeShearChunk(azimuths, 5.0F, 5000, 250, 1, 45.0);
    auto grid = shearGridFor(chunk, 0.02, 0.0F);
    ShearGridConfig config{};
    config.azimuthHalfWindow = 2;
    config.rangeHalfWindow = 0;
    config.minSamples = 5;
    const auto cells = computeShearGrid(chunk, grid, 35.333, -97.278, config);
    CHECK(!cells.empty());
    bool northCell = false;
    for (const auto& cell : cells) {
        const auto rb = rangeAndBearing({35.333, -97.278},
                                        {cell.latitudeDeg, cell.longitudeDeg});
        const double bearing = std::min(std::abs(rb.bearingDegrees),
                                        360.0 - std::abs(rb.bearingDegrees));
        if (std::abs(rb.distanceMeters - 5000.0) < 10.0 && bearing < 0.1) {
            northCell = true;
            CHECK(std::abs(cell.shearPerSecond - 0.02) < 1e-6);
            break;
        }
    }
    CHECK(northCell);
}

void testShearRequiresReflectivity() {
    const std::vector<float> azimuths{0.0F, 0.5F, 1.0F};
    auto chunk = makeShearChunk(azimuths, 0.5F, 5000, 250, 3, 45.0);
    for (auto& ray : chunk.rays) {
        ray.fields[static_cast<std::size_t>(ProductKind::Reflectivity)].clear();
        ray.firstGateByProduct[static_cast<std::size_t>(ProductKind::Reflectivity)] = 0;
        ray.gateSpacingByProduct[static_cast<std::size_t>(ProductKind::Reflectivity)] = 0;
    }
    auto grid = shearGridFor(chunk, 0.02, 0.5F);
    // Velocity is present and strong; without the mandatory REF guard this
    // would emit clear-air shear.
    CHECK(computeShearGrid(chunk, grid, 35.333, -97.278, {}).empty());
}

// ---------------------------------------------------------------------------
// P1-18/P1-19/P1-20 debris detection
// ---------------------------------------------------------------------------

DecodedRay makeTdsRay(const float azimuth, const std::uint8_t elevNum, const float elevDeg,
                      const double cc) {
    DecodedRay ray = makeRay(azimuth, 1.0F, elevNum, elevDeg, 10000, 250, 200, 55.0);
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto zdrIndex = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    ray.fields[ccIndex].assign(200, encodeCorrelation(cc));
    ray.firstGateByProduct[ccIndex] = 10000;
    ray.gateSpacingByProduct[ccIndex] = 250;
    ray.scaleByProduct[ccIndex] = 100.0F;
    ray.offsetByProduct[ccIndex] = 0.0F;
    ray.fields[zdrIndex].assign(200, static_cast<std::uint16_t>(137)); // 0.5 dB
    ray.firstGateByProduct[zdrIndex] = 10000;
    ray.gateSpacingByProduct[zdrIndex] = 250;
    ray.scaleByProduct[zdrIndex] = 16.0F;
    ray.offsetByProduct[zdrIndex] = 129.0F;
    return ray;
}

CirculationDetection tdsParentAt(const float azimuth, const double slantMeters,
                                 const float elevationDegrees) {
    const auto beam = standardBeamGeometry(slantMeters, elevationDegrees);
    const auto pos = destinationPoint({35.333, -97.278}, azimuth, beam.surfaceDistanceMeters);
    CirculationDetection parent;
    parent.kind = CirculationKind::TornadoVortex;
    parent.latitudeDeg = pos.latitude;
    parent.longitudeDeg = pos.longitude;
    parent.maxDeltaVelocityMetersPerSecond = 45.0;
    return parent;
}

void testDebrisRequiresMultipleLowCcGates() {
    auto chunk = DecodedChunk{};
    chunk.radarId = "KTLX";
    chunk.rays.push_back(makeTdsRay(90.0F, 1, 0.5F, 0.65));
    chunk.rays.push_back(makeTdsRay(94.0F, 1, 0.5F, 0.96));
    chunk.rays.push_back(makeTdsRay(86.0F, 1, 0.5F, 0.96));
    // Exactly one low-CC gate in the inner disc, surrounded by high CC.
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    std::fill(chunk.rays[0].fields[ccIndex].begin(), chunk.rays[0].fields[ccIndex].end(),
              encodeCorrelation(0.96));
    chunk.rays[0].fields[ccIndex][20] = encodeCorrelation(0.65);
    const auto parent = tdsParentAt(90.0F, 10000.0 + 20.0 * 250.0, 0.5F);
    CHECK(detectDebrisSignatures(chunk, {parent}, 35.333, -97.278, 370.0, {}).empty());
    // Three adjacent low gates become a real debris hole.
    for (std::size_t gate = 20; gate <= 22; ++gate)
        chunk.rays[0].fields[ccIndex][gate] = encodeCorrelation(0.65);
    CHECK(detectDebrisSignatures(chunk, {parent}, 35.333, -97.278, 370.0, {}).size() == 1);
}

void testDebrisCloseRangeAzimuthWindow() {
    // Vortex at 10 km. Low CC at +/-14 degrees is 2.44 km from the fix: inside
    // the 2.5 km disc but beyond the old fixed 13-degree window. Only those
    // side gates are low, so the parent radial's CC stays high.
    auto chunk = DecodedChunk{};
    chunk.radarId = "KTLX";
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    for (const float azimuth : {76.0F, 90.0F, 104.0F}) {
        auto ray = makeTdsRay(azimuth, 1, 0.5F, 0.96);
        const auto parent = tdsParentAt(90.0F, 10000.0, 0.5F);
        for (std::size_t gate = 0; gate < ray.fields[ccIndex].size(); ++gate) {
            const double slant = 10000.0 + static_cast<double>(gate) * 250.0;
            const auto beam = standardBeamGeometry(slant, 0.5);
            const auto pos = destinationPoint({35.333, -97.278}, azimuth,
                                              beam.surfaceDistanceMeters);
            const double distKm =
                haversineMeters(pos.latitude, pos.longitude, parent.latitudeDeg,
                                parent.longitudeDeg) /
                1000.0;
            if (azimuth != 90.0F && distKm <= 2.5)
                ray.fields[ccIndex][gate] = encodeCorrelation(0.65);
        }
        chunk.rays.push_back(ray);
    }
    const auto parent = tdsParentAt(90.0F, 10000.0, 0.5F);
    CHECK(detectDebrisSignatures(chunk, {parent}, 35.333, -97.278, 370.0, {}).size() == 1);
}

void testDebrisSearchesLowestTiltWithValidCc() {
    auto chunk = DecodedChunk{};
    chunk.radarId = "KTLX";
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    // Lowest tilt has a non-empty CC moment but every gate is NODATA (1).
    auto emptyLow = makeTdsRay(90.0F, 1, 0.5F, 0.65);
    std::fill(emptyLow.fields[ccIndex].begin(), emptyLow.fields[ccIndex].end(), 1);
    chunk.rays.push_back(emptyLow);
    // Next tilt carries usable CC: a compact hole on the parent radial only,
    // with meteorological CC on both side radials so the contrast gate passes.
    auto parentRay = makeTdsRay(90.0F, 2, 1.5F, 0.96);
    auto highSide = makeTdsRay(94.0F, 2, 1.5F, 0.96);
    auto lowSide = makeTdsRay(86.0F, 2, 1.5F, 0.96);
    const auto parent = tdsParentAt(90.0F, 10000.0, 1.5F);
    for (std::size_t gate = 0; gate < parentRay.fields[ccIndex].size(); ++gate) {
        const double slant = 10000.0 + static_cast<double>(gate) * 250.0;
        const auto beam = standardBeamGeometry(slant, 1.5);
        const auto pos = destinationPoint({35.333, -97.278}, 90.0,
                                          beam.surfaceDistanceMeters);
        const double distKm =
            haversineMeters(pos.latitude, pos.longitude, parent.latitudeDeg,
                            parent.longitudeDeg) /
            1000.0;
        if (distKm <= 2.5) parentRay.fields[ccIndex][gate] = encodeCorrelation(0.65);
    }
    chunk.rays.push_back(parentRay);
    chunk.rays.push_back(highSide);
    chunk.rays.push_back(lowSide);
    CHECK(detectDebrisSignatures(chunk, {parent}, 35.333, -97.278, 370.0, {}).size() == 1);
}

// ---------------------------------------------------------------------------
// P1-21 bright band
// ---------------------------------------------------------------------------

DecodedRay makeBrightBandRay(const float azimuth, const std::uint8_t elevNum,
                             const float elevDegrees, const double radarElevationMeters,
                             const double lowerMslMeters, const double upperMslMeters) {
    DecodedRay ray = makeRay(azimuth, 5.0F, elevNum, elevDegrees, 1000, 250, 240, 30.0);
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    ray.fields[ccIndex].assign(240, encodeCorrelation(0.995));
    ray.firstGateByProduct[ccIndex] = 1000;
    ray.gateSpacingByProduct[ccIndex] = 250;
    ray.scaleByProduct[ccIndex] = 100.0F;
    ray.offsetByProduct[ccIndex] = 0.0F;
    for (std::size_t gate = 0; gate < 240; ++gate) {
        const double slant = 1000.0 + static_cast<double>(gate) * 250.0;
        const double height =
            standardBeamGeometry(slant, elevDegrees).heightAboveRadarMeters +
            radarElevationMeters;
        if (height >= lowerMslMeters && height <= upperMslMeters)
            ray.fields[ccIndex][gate] = encodeCorrelation(0.93);
    }
    return ray;
}

DecodedChunk makeBrightBandChunk(const float elevDegrees, const double radarElevationMeters,
                                 const double lowerMslMeters, const double upperMslMeters) {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (int step = 0; step < 72; ++step) {
        chunk.rays.push_back(makeBrightBandRay(static_cast<float>(step * 5), 1, elevDegrees,
                                               radarElevationMeters, lowerMslMeters,
                                               upperMslMeters));
    }
    return chunk;
}

void testBrightBandRejectsBiologicalLayer() {
    // Positive control: a CC dip at 2.7-3.3 km MSL with recovery above is a
    // real melting layer.
    const auto real = makeBrightBandChunk(3.0F, 300.0, 2700.0, 3300.0);
    const auto realEstimate = estimateBrightBand(real, 300.0, {});
    CHECK(realEstimate.valid);
    CHECK(realEstimate.heightMslMeters > 2600.0 && realEstimate.heightMslMeters < 3400.0);

    // Nocturnal bio/AP layer at ~1 km MSL: same CC/REF signature, but outside
    // the plausible melting-layer height window, so it must not become a
    // "Good" 1 km bright band.
    const auto bio = makeBrightBandChunk(2.0F, 300.0, 800.0, 1200.0);
    const auto bioEstimate = estimateBrightBand(bio, 300.0, {});
    CHECK(!bioEstimate.valid);
    CHECK(bioEstimate.quality == BrightBandQuality::Invalid);
}

// ---------------------------------------------------------------------------
// P1-22 hail VIL density
// ---------------------------------------------------------------------------

DecodedRay makeHailRay(const double vilKgPerSquareMeter, const double echoTopKft,
                       const double reflectivityDbz) {
    constexpr std::size_t gates = 200;
    DecodedRay ray = makeRay(90.0F, 1.0F, 1, 0.5F, 10000, 250, gates, reflectivityDbz);
    const auto vilIndex = static_cast<std::size_t>(ProductKind::VerticallyIntegratedLiquid);
    const auto etIndex = static_cast<std::size_t>(ProductKind::EchoTop);
    ray.fields[vilIndex].assign(gates, 2); // 0.0 kg/m2 background
    ray.firstGateByProduct[vilIndex] = 10000;
    ray.gateSpacingByProduct[vilIndex] = 250;
    ray.scaleByProduct[vilIndex] = 10.0F;
    ray.offsetByProduct[vilIndex] = 2.0F;
    ray.fields[etIndex].assign(gates, 2); // 0.0 kft background
    ray.firstGateByProduct[etIndex] = 10000;
    ray.gateSpacingByProduct[etIndex] = 250;
    ray.scaleByProduct[etIndex] = 10.0F;
    ray.offsetByProduct[etIndex] = 2.0F;
    // One compact core near 15 km, not a 50 km ring of separate cores.
    for (std::size_t gate = 20; gate <= 29; ++gate) {
        ray.fields[vilIndex][gate] =
            static_cast<std::uint16_t>(std::lround(vilKgPerSquareMeter * 10.0 + 2.0));
        ray.fields[etIndex][gate] =
            static_cast<std::uint16_t>(std::lround(echoTopKft * 10.0 + 2.0));
    }
    return ray;
}

void testHailVilDensityUsesAgl() {
    // Radar at 2000 m, ET 30 kft = 9144 m MSL -> 7144 m AGL. 40 kg/m2 gives
    // 5.60 g/m3 (tier 3). The MSL denominator would read 4.37 (tier 2).
    DecodedChunk deep;
    deep.radarId = "KTLX";
    deep.rays.push_back(makeHailRay(40.0, 30.0, 60.0));
    const auto deepCores = detectHailCores(deep, 35.333, -97.278, 2000.0, {});
    CHECK(deepCores.size() == 1);
    CHECK(deepCores.front().tier == 3);
    CHECK(std::abs(deepCores.front().maxVildGPerCubicMeter - 5.60) < 0.03);
    CHECK(std::abs(deepCores.front().echoTopMslMeters - 9144.0) < 10.0);

    // Same site, ET 10 kft = 3048 m MSL -> only 1048 m AGL, below the 3000 m
    // AGL floor. The old MSL floor accepted it and produced a huge quotient.
    DecodedChunk shallow;
    shallow.radarId = "KTLX";
    shallow.rays.push_back(makeHailRay(40.0, 10.0, 60.0));
    CHECK(detectHailCores(shallow, 35.333, -97.278, 2000.0, {}).empty());
}

// ---------------------------------------------------------------------------
// P1-23 ZDR column continuity
// ---------------------------------------------------------------------------

std::optional<double> slantForHeight(const double elevationDegrees, const double heightMslMeters,
                                     const double radarElevationMeters) {
    for (double slant = 1000.0; slant <= 40000.0; slant += 10.0) {
        const double height =
            standardBeamGeometry(slant, elevationDegrees).heightAboveRadarMeters +
            radarElevationMeters;
        if (height >= heightMslMeters) return slant;
    }
    return std::nullopt;
}

DecodedRay makeZdrHeightRay(const std::uint8_t elevNum, const double elevationDegrees,
                            const double heightMslMeters) {
    const auto slant = slantForHeight(elevationDegrees, heightMslMeters, 0.0);
    if (!slant) throw std::runtime_error("no slant for requested ZDR height");
    DecodedRay ray;
    ray.azimuthDegrees = 90.0F;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevNum;
    ray.elevationDegrees = static_cast<float>(elevationDegrees);
    const auto zdrIndex = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields[zdrIndex] = {static_cast<std::uint16_t>(std::lround(2.5 * 100.0))};
    ray.firstGateByProduct[zdrIndex] = static_cast<std::int16_t>(std::llround(*slant));
    ray.gateSpacingByProduct[zdrIndex] = 250;
    ray.scaleByProduct[zdrIndex] = 100.0F;
    ray.offsetByProduct[zdrIndex] = 0.0F;
    ray.fields[refIndex] = {encodeReflectivity(55.0)};
    ray.firstGateByProduct[refIndex] = static_cast<std::int16_t>(std::llround(*slant));
    ray.gateSpacingByProduct[refIndex] = 250;
    ray.scaleByProduct[refIndex] = 2.0F;
    ray.offsetByProduct[refIndex] = 66.0F;
    return ray;
}

void testZdrColumnVerticalContinuity() {
    // Two high-ZDR gates at ~1 and ~4 km with nothing between: horizontally
    // collocated but not a column.
    DecodedChunk disconnected;
    disconnected.radarId = "KTLX";
    disconnected.rays.push_back(makeZdrHeightRay(1, 5.0, 1000.0));
    disconnected.rays.push_back(makeZdrHeightRay(2, 20.0, 4000.0));
    CHECK(detectZdrColumns(disconnected, 35.333, -97.278, 0.0, {}).empty());

    // Four gates with sub-1 km height spacing form a real 2.7 km column.
    DecodedChunk continuous;
    continuous.radarId = "KTLX";
    continuous.rays.push_back(makeZdrHeightRay(1, 5.0, 800.0));
    continuous.rays.push_back(makeZdrHeightRay(2, 10.0, 1700.0));
    continuous.rays.push_back(makeZdrHeightRay(3, 15.0, 2600.0));
    continuous.rays.push_back(makeZdrHeightRay(4, 20.0, 3500.0));
    const auto columns = detectZdrColumns(continuous, 35.333, -97.278, 0.0, {});
    CHECK(columns.size() == 1);
    CHECK(columns.front().tiltCount == 4);
    CHECK(columns.front().depthMeters > 2500.0);
}

// ---------------------------------------------------------------------------
// P1-24 rainfall CC veto by slant range
// ---------------------------------------------------------------------------

void testRainfallCcVetoMapsBySlant() {
    // REF: 10 gates from 10 km, 1 km spacing. CC: 21 gates from 5 km, 500 m
    // spacing, low only at 13 km (REF gate 3's slant). Reusing REF index 3
    // would read CC at 6.5 km (high) and keep the rain.
    DecodedRay ray = makeRay(90.0F, 1.0F, 1, 0.5F, 10000, 1000, 10, 30.0);
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    ray.fields[ccIndex].assign(21, encodeCorrelation(0.98));
    ray.firstGateByProduct[ccIndex] = 5000;
    ray.gateSpacingByProduct[ccIndex] = 500;
    ray.scaleByProduct[ccIndex] = 100.0F;
    ray.offsetByProduct[ccIndex] = 0.0F;
    ray.fields[ccIndex][16] = encodeCorrelation(0.55); // 5 km + 16*500 m = 13 km

    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(ray);
    const std::vector<RainfallSample> samples{{&chunk, 0.0}, {&chunk, 300.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    CHECK(grid.summary.valid);
    CHECK(grid.rays.size() == 1);
    CHECK(grid.rays.front().gates.size() == 10);
    CHECK((grid.rays.front().gates[3].flags & RainfallGateNonMeteorological) != 0);
    CHECK(grid.rays.front().gates[3].depthTenthsMillimeters == 0);
    CHECK(grid.rays.front().gates[2].depthTenthsMillimeters > 0);
    CHECK(grid.summary.nonMeteorologicalGateCount == 1);
}

// ---------------------------------------------------------------------------
// P1-25 SRH layer top
// ---------------------------------------------------------------------------

void testSrhTruncatedLayerIsInvalid() {
    auto motion = BunkersMotion{};
    motion.valid = true;
    motion.weakShear = true;
    motion.meanFromDegrees = 270.0;
    motion.meanSpeedMps = 10.0;
    // 0-1 km layer spans 400->900 m. The 0-3 km layer tops out at 2500 m,
    // more than 250 m below nominal, so it must not be labelled valid.
    const std::vector<SrhWindPoint> truncated{
        {400.0, 10.0, 0.0}, {900.0, 11.0, 0.0}, {1500.0, 13.0, 0.0},
        {2500.0, 17.0, 0.0}};
    const auto shortLayer = integrateSrhPoints(truncated, 10.0, 0.0, {});
    CHECK(shortLayer.srh01Valid);
    CHECK(!shortLayer.srh03Valid);
    CHECK(shortLayer.valid);
    // Adding a 2900 m row completes the nominal 0-3 km layer.
    auto completed = truncated;
    completed.push_back({2900.0, 20.0, 0.0});
    const auto fullLayer = integrateSrhPoints(completed, 10.0, 0.0, {});
    CHECK(fullLayer.srh03Valid);
    CHECK(fullLayer.quality == VadQuality::Good);
}

// ---------------------------------------------------------------------------
// P1-26 TBSS circular cluster width
// ---------------------------------------------------------------------------

DecodedRay makeTbssRay(const float azimuth) {
    DecodedRay ray = makeRay(azimuth, 1.0F, 1, 0.5F, 0, 1000, 60, 1.0);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    std::fill(ray.fields[refIndex].begin(), ray.fields[refIndex].end(),
              static_cast<std::uint16_t>(1));
    for (std::size_t gate = 20; gate <= 24; ++gate)
        ray.fields[refIndex][gate] = encodeReflectivity(65.0);
    for (std::size_t gate = 25; gate <= 34; ++gate)
        ray.fields[refIndex][gate] = encodeReflectivity(15.0);
    return ray;
}

void testTbssCircularWidthAroundNorth() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (const float azimuth : {359.0F, 0.0F, 1.0F}) chunk.rays.push_back(makeTbssRay(azimuth));
    const auto dets = detectTbss(chunk, 35.333, -97.278, 370.0, {});
    // max-min would be 359 degrees and reject; the occupied arc is 2 degrees.
    CHECK(dets.size() == 1);
    CHECK(dets.front().rayCount == 3);
}

// ---------------------------------------------------------------------------
// P1-33 Level II moment block size
// ---------------------------------------------------------------------------

void putBigEndian16(std::vector<std::byte>& bytes, const std::size_t offset,
                    const std::uint16_t value) {
    bytes[offset] = static_cast<std::byte>(value >> 8U);
    bytes[offset + 1] = static_cast<std::byte>(value & 0xffU);
}

void putBigEndian32(std::vector<std::byte>& bytes, const std::size_t offset,
                    const std::uint32_t value) {
    bytes[offset] = static_cast<std::byte>(value >> 24U);
    bytes[offset + 1] = static_cast<std::byte>((value >> 16U) & 0xffU);
    bytes[offset + 2] = static_cast<std::byte>((value >> 8U) & 0xffU);
    bytes[offset + 3] = static_cast<std::byte>(value & 0xffU);
}

void putBigEndianFloat(std::vector<std::byte>& bytes, const std::size_t offset,
                       const float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    putBigEndian32(bytes, offset, bits);
}

std::vector<std::byte> makeSyntheticRadial(const std::uint16_t blockSize) {
    constexpr std::size_t radialLength = 103;
    constexpr std::size_t momentOffset = 72;
    std::vector<std::byte> raw(radialLength);
    for (std::size_t index = 0; index < 4; ++index)
        raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    putBigEndian16(raw, 18, static_cast<std::uint16_t>(radialLength));
    putBigEndianFloat(raw, 12, 12.5F);
    raw[20] = static_cast<std::byte>(1);
    raw[22] = static_cast<std::byte>(3);
    putBigEndianFloat(raw, 24, 0.5F);
    putBigEndian16(raw, 30, 1);
    putBigEndian32(raw, 32, static_cast<std::uint32_t>(momentOffset));

    raw[momentOffset] = static_cast<std::byte>('D');
    raw[momentOffset + 1] = static_cast<std::byte>('R');
    raw[momentOffset + 2] = static_cast<std::byte>('E');
    raw[momentOffset + 3] = static_cast<std::byte>('F');
    putBigEndian16(raw, momentOffset + 4, blockSize);
    putBigEndian16(raw, momentOffset + 8, 3);
    putBigEndian16(raw, momentOffset + 10, 0);
    putBigEndian16(raw, momentOffset + 12, 250);
    raw[momentOffset + 19] = static_cast<std::byte>(8);
    putBigEndianFloat(raw, momentOffset + 20, 2.0F);
    putBigEndianFloat(raw, momentOffset + 24, 66.0F);
    raw[momentOffset + 28] = static_cast<std::byte>(66);
    raw[momentOffset + 29] = static_cast<std::byte>(67);
    raw[momentOffset + 30] = static_cast<std::byte>(68);
    return raw;
}

void testLevel2MomentBlockSize() {
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    // Exact size and zero ("undeclared", archive radials) both decode.
    for (const std::uint16_t blockSize : {static_cast<std::uint16_t>(31),
                                          static_cast<std::uint16_t>(0)}) {
        const auto bytes = makeSyntheticRadial(blockSize);
        const auto decoded = decodeMessage31Chunk(bytes, "KTLX");
        CHECK(decoded.rays.size() == 1);
        CHECK(decoded.rays.front().fields.at(refIndex) ==
              std::vector<std::uint16_t>({66, 67, 68}));
        CHECK(decoded.rejectedBlocks == 0);
    }
    // Short block: payload would run into the next block's header.
    {
        const auto decoded = decodeMessage31Chunk(makeSyntheticRadial(20), "KTLX");
        CHECK(decoded.rays.empty());
        CHECK(decoded.rejectedBlocks == 1);
    }
    // Block claims more bytes than the radial holds.
    {
        const auto decoded = decodeMessage31Chunk(makeSyntheticRadial(40), "KTLX");
        CHECK(decoded.rays.empty());
        CHECK(decoded.rejectedBlocks == 1);
    }
}

// ---------------------------------------------------------------------------
// P1-7/P1-8 GLM unsigned fields and flash_area units
// ---------------------------------------------------------------------------

void testGlmUnsignedAndAreaUnits() {
#ifndef CAPPEDWEATHER_EXPECT_NETCDF
    std::cout << "skip: GLM LCFA test (build has no netCDF)\n";
#else
    const auto path =
        (std::filesystem::temp_directory_path() / "cappedweather-audit-glm.nc").string();
    int ncid = -1;
    CHECK(nc_create(path.c_str(), NC_CLOBBER, &ncid) == NC_NOERR);
    if (ncid < 0) return;
    int flashDim = -1;
    CHECK(nc_def_dim(ncid, "number_of_flashes", 2, &flashDim) == NC_NOERR);
    int productTimeVar = -1;
    CHECK(nc_def_var(ncid, "product_time", NC_DOUBLE, 0, nullptr, &productTimeVar) == NC_NOERR);
    int flashIdVar = -1;
    CHECK(nc_def_var(ncid, "flash_id", NC_INT, 1, &flashDim, &flashIdVar) == NC_NOERR);
    int timeVar = -1;
    CHECK(nc_def_var(ncid, "flash_time_offset_of_first_event", NC_SHORT, 1, &flashDim,
                     &timeVar) == NC_NOERR);
    CHECK(nc_put_att_text(ncid, timeVar, "_Unsigned", 4, "true") == NC_NOERR);
    const double halfScale = 0.5;
    CHECK(nc_put_att_double(ncid, timeVar, "scale_factor", NC_DOUBLE, 1, &halfScale) ==
          NC_NOERR);
    int latVar = -1;
    int lonVar = -1;
    CHECK(nc_def_var(ncid, "flash_lat", NC_FLOAT, 1, &flashDim, &latVar) == NC_NOERR);
    CHECK(nc_def_var(ncid, "flash_lon", NC_FLOAT, 1, &flashDim, &lonVar) == NC_NOERR);
    int energyVar = -1;
    CHECK(nc_def_var(ncid, "flash_energy", NC_INT, 1, &flashDim, &energyVar) == NC_NOERR);
    CHECK(nc_put_att_text(ncid, energyVar, "_Unsigned", 4, "true") == NC_NOERR);
    CHECK(nc_put_att_double(ncid, energyVar, "scale_factor", NC_DOUBLE, 1, &halfScale) ==
          NC_NOERR);
    int areaVar = -1;
    CHECK(nc_def_var(ncid, "flash_area", NC_INT, 1, &flashDim, &areaVar) == NC_NOERR);
    CHECK(nc_put_att_text(ncid, areaVar, "_Unsigned", 4, "true") == NC_NOERR);
    CHECK(nc_put_att_text(ncid, areaVar, "units", 2, "m2") == NC_NOERR);
    const double doubleScale = 2.0;
    CHECK(nc_put_att_double(ncid, areaVar, "scale_factor", NC_DOUBLE, 1, &doubleScale) ==
          NC_NOERR);
    CHECK(nc_enddef(ncid) == NC_NOERR);

    const double productTime = 100.0;
    const int ids[2] = {1, 2};
    const short timeOffsets[2] = {10, -1}; // -1 unsigned short = 65535
    const float latitudes[2] = {30.0F, 31.0F};
    const float longitudes[2] = {-100.0F, -99.0F};
    const int energies[2] = {500, -1}; // -1 unsigned int = 4294967295
    const int areas[2] = {3000000, -1};
    CHECK(nc_put_var_double(ncid, productTimeVar, &productTime) == NC_NOERR);
    CHECK(nc_put_var_int(ncid, flashIdVar, ids) == NC_NOERR);
    CHECK(nc_put_var_short(ncid, timeVar, timeOffsets) == NC_NOERR);
    CHECK(nc_put_var_float(ncid, latVar, latitudes) == NC_NOERR);
    CHECK(nc_put_var_float(ncid, lonVar, longitudes) == NC_NOERR);
    CHECK(nc_put_var_int(ncid, energyVar, energies) == NC_NOERR);
    CHECK(nc_put_var_int(ncid, areaVar, areas) == NC_NOERR);
    CHECK(nc_close(ncid) == NC_NOERR);

    const auto flashes = readGlmL2Lcfa(path);
    std::remove(path.c_str());
    CHECK(flashes.has_value());
    if (!flashes.has_value()) return;
    CHECK(flashes->size() == 2);
    if (flashes->size() != 2) return;
    // The second raw codes were negative signed storage: _Unsigned adds the
    // signed-width bias before scale/offset, so time offset is 32767.5, not
    // -0.5, and the energy is 2.1e9 J, not -0.5 J.
    CHECK(std::abs(((*flashes)[1].timeEpochSec - (*flashes)[0].timeEpochSec) - 32762.5) <
          1e-6);
    CHECK(std::abs((*flashes)[0].energyJ - 250.0) < 1e-9);
    CHECK(std::abs((*flashes)[1].energyJ - 2147483647.5) < 1e-9);
    // flash_area arrives in m2 (scale 2); the reader stores km2.
    CHECK(std::abs((*flashes)[0].areaKm2 - 6.0) < 1e-9);
    CHECK(std::abs((*flashes)[1].areaKm2 - 8589.93459) < 1e-6);
#endif
}

// ---------------------------------------------------------------------------
// P1-1/P1-2/P1-3/P1-6 ODIM V2_4 geometry and clamping
// ---------------------------------------------------------------------------

#ifdef CAPPEDWEATHER_EXPECT_HDF5
namespace h5 {

void scalarString(const hid_t object, const char* name, const char* value) {
    const hid_t type = H5Tcopy(H5T_C_S1);
    H5Tset_size(type, std::strlen(value) + 1);
    H5Tset_strpad(type, H5T_STR_NULLTERM);
    const hid_t space = H5Screate(H5S_SCALAR);
    const hid_t attr = H5Acreate2(object, name, type, space, H5P_DEFAULT, H5P_DEFAULT);
    CHECK(attr >= 0);
    if (attr >= 0) {
        CHECK(H5Awrite(attr, type, value) >= 0);
        H5Aclose(attr);
    }
    H5Sclose(space);
    H5Tclose(type);
}

void scalarDouble(const hid_t object, const char* name, const double value) {
    const hid_t space = H5Screate(H5S_SCALAR);
    const hid_t attr = H5Acreate2(object, name, H5T_NATIVE_DOUBLE, space, H5P_DEFAULT,
                                  H5P_DEFAULT);
    CHECK(attr >= 0);
    if (attr >= 0) {
        CHECK(H5Awrite(attr, H5T_NATIVE_DOUBLE, &value) >= 0);
        H5Aclose(attr);
    }
    H5Sclose(space);
}

void doubleArray(const hid_t object, const char* name, const double* values,
                 const std::size_t count) {
    const hsize_t dimension = static_cast<hsize_t>(count);
    const hid_t space = H5Screate_simple(1, &dimension, nullptr);
    const hid_t attr = H5Acreate2(object, name, H5T_NATIVE_DOUBLE, space, H5P_DEFAULT,
                                  H5P_DEFAULT);
    CHECK(attr >= 0);
    if (attr >= 0) {
        CHECK(H5Awrite(attr, H5T_NATIVE_DOUBLE, values) >= 0);
        H5Aclose(attr);
    }
    H5Sclose(space);
}

void moment(const hid_t dataset, const int index, const char* quantity, const double gain,
            const double offset, const double nodata, const double undetect,
            const std::int16_t* values, const std::size_t rays, const std::size_t gates) {
    char groupName[16];
    std::snprintf(groupName, sizeof(groupName), "data%d", index);
    const hid_t dataGroup = H5Gcreate2(dataset, groupName, H5P_DEFAULT, H5P_DEFAULT,
                                       H5P_DEFAULT);
    CHECK(dataGroup >= 0);
    if (dataGroup < 0) return;
    const hid_t what = H5Gcreate2(dataGroup, "what", H5P_DEFAULT, H5P_DEFAULT,
                                  H5P_DEFAULT);
    CHECK(what >= 0);
    if (what >= 0) {
        scalarString(what, "quantity", quantity);
        scalarDouble(what, "gain", gain);
        scalarDouble(what, "offset", offset);
        scalarDouble(what, "nodata", nodata);
        scalarDouble(what, "undetect", undetect);
        H5Gclose(what);
    }
    const hsize_t dims[2] = {static_cast<hsize_t>(rays), static_cast<hsize_t>(gates)};
    const hid_t space = H5Screate_simple(2, dims, nullptr);
    const hid_t data = H5Dcreate2(dataGroup, "data", H5T_NATIVE_INT16, space,
                                  H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
    CHECK(data >= 0);
    if (data >= 0) {
        CHECK(H5Dwrite(data, H5T_NATIVE_INT16, H5S_ALL, H5S_ALL, H5P_DEFAULT, values) >= 0);
        H5Dclose(data);
    }
    H5Sclose(space);
    H5Gclose(dataGroup);
}

hid_t group(const hid_t parent, const char* name) {
    const hid_t result = H5Gcreate2(parent, name, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
    CHECK(result >= 0);
    return result;
}

} // namespace h5
#endif

void testOdimV24RstartAndRootHow() {
#ifndef CAPPEDWEATHER_EXPECT_HDF5
    std::cout << "skip: ODIM V2_4 test (build has no HDF5)\n";
#else
    if (!odimReaderAvailable()) {
        std::cout << "skip: ODIM reader unavailable\n";
        return;
    }
    const auto path =
        (std::filesystem::temp_directory_path() / "cappedweather-audit-odim-v24.h5")
            .string();
    const hid_t file = H5Fcreate(path.c_str(), H5F_ACC_TRUNC, H5P_DEFAULT, H5P_DEFAULT);
    CHECK(file >= 0);
    if (file < 0) return;
    h5::scalarString(file, "Conventions", "ODIM_H5/V2_4");
    // P1-6: azimuth arrays and NI only at the root /how, not dataset1/how.
    const hid_t rootHow = h5::group(file, "how");
    const double startAzimuths[2] = {0.0, 180.0};
    const double stopAzimuths[2] = {180.0, 360.0};
    h5::doubleArray(rootHow, "startazA", startAzimuths, 2);
    h5::doubleArray(rootHow, "stopazA", stopAzimuths, 2);
    h5::scalarDouble(rootHow, "NI", 6.1);
    H5Gclose(rootHow);

    const hid_t dataset = h5::group(file, "dataset1");
    const hid_t where = h5::group(dataset, "where");
    h5::scalarDouble(where, "elangle", 0.5);
    h5::scalarDouble(where, "nbins", 2);
    h5::scalarDouble(where, "nrays", 2);
    // V2_4 rstart is metres: 125 m first edge, 250 m spacing. The first gate
    // centre must decode to 250 m, not 125 m and not 125 km.
    h5::scalarDouble(where, "rstart", 125.0);
    h5::scalarDouble(where, "rscale", 250.0);
    H5Gclose(where);
    const std::int16_t reflectivity[4] = {100, 110, 120, 130};
    h5::moment(dataset, 1, "DBZH", 0.5, 0.0, 255.0, 0.0, reflectivity, 2, 2);
    // P1-5: VRADH lives in data9, not data2. The reader must scan past the
    // eighth group (and tolerate the missing data2..data8) instead of
    // silently dropping the moment.
    const std::int16_t velocity[4] = {-80, 10, -80, 10};
    h5::moment(dataset, 9, "VRADH", 1.0, 0.0, 255.0, 0.0, velocity, 2, 2);
    H5Gclose(dataset);
    H5Fclose(file);

    std::vector<std::byte> bytes;
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        CHECK(static_cast<bool>(input));
        const auto size = input.tellg();
        CHECK(size > 0);
        bytes.resize(static_cast<std::size_t>(size));
        input.seekg(0);
        CHECK(static_cast<bool>(
            input.read(reinterpret_cast<char*>(bytes.data()), size)));
    }
    std::remove(path.c_str());

    std::string error;
    const auto chunk = readOdimPvol(bytes, "test", &error);
    CHECK(chunk.has_value());
    if (!chunk.has_value()) return;
    CHECK(chunk->rays.size() == 2);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto velIndex = static_cast<std::size_t>(ProductKind::Velocity);
    for (const auto& ray : chunk->rays) {
        CHECK(ray.firstGateByProduct.at(refIndex) == 250);  // 125 m + 250/2
        CHECK(ray.firstGateByProduct.at(velIndex) == 250);
        CHECK(std::abs(ray.nyquistMetersPerSecond - 6.1F) < 1e-5F);
    }
    CHECK(std::abs(chunk->rays[0].azimuthDegrees - 90.0F) < 0.01F);
    CHECK(std::abs(chunk->rays[1].azimuthDegrees - 270.0F) < 0.01F);
    const auto refl = nativeValue(chunk->rays[0].fields.at(refIndex).at(0),
                                  chunk->rays[0].scaleByProduct.at(refIndex),
                                  chunk->rays[0].offsetByProduct.at(refIndex));
    CHECK(refl && std::abs(*refl - 50.0) < 0.01);
    const auto vel = nativeValue(chunk->rays[0].fields.at(velIndex).at(0),
                                 chunk->rays[0].scaleByProduct.at(velIndex),
                                 chunk->rays[0].offsetByProduct.at(velIndex));
    CHECK(vel && std::abs(*vel + 63.5) < 0.01);
    const auto velSecond = nativeValue(chunk->rays[0].fields.at(velIndex).at(1),
                                       chunk->rays[0].scaleByProduct.at(velIndex),
                                       chunk->rays[0].offsetByProduct.at(velIndex));
    CHECK(velSecond && std::abs(*velSecond - 10.0) < 0.01);
#endif
}

// ---------------------------------------------------------------------------
// P1-30 spill v3 Nyquist + v2 compatibility
// ---------------------------------------------------------------------------

void putLe16(std::vector<std::byte>& out, const std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xffU));
    out.push_back(static_cast<std::byte>(value >> 8U));
}

void putLe32(std::vector<std::byte>& out, const std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
}

void putLe64(std::vector<std::byte>& out, const std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8)
        out.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
}

void putLeFloat(std::vector<std::byte>& out, const float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    putLe32(out, bits);
}

std::vector<std::byte> makeVersion2Spill(const DecodedChunk& chunk) {
    std::vector<std::byte> out;
    putLe32(out, 0x43574456U); // "CWDV"
    putLe16(out, 2);
    putLe16(out, static_cast<std::uint16_t>(kProductCount));
    putLe64(out, static_cast<std::uint64_t>(chunk.radarId.size()));
    for (const char c : chunk.radarId) out.push_back(static_cast<std::byte>(c));
    putLe64(out, 0); // messageCount
    putLe64(out, 0); // rejectedMessages
    putLe64(out, 0); // rejectedBlocks
    putLe64(out, static_cast<std::uint64_t>(chunk.rays.size()));
    for (const auto& ray : chunk.rays) {
        putLeFloat(out, ray.azimuthDegrees);
        putLeFloat(out, ray.azimuthResolutionDegrees);
        out.push_back(static_cast<std::byte>(ray.elevationNumber));
        putLeFloat(out, ray.elevationDegrees);
        putLe16(out, ray.gateCount);
        putLe16(out, static_cast<std::uint16_t>(ray.firstGateMeters));
        putLe16(out, ray.gateSpacingMeters);
        for (std::size_t product = 0; product < kProductCount; ++product) {
            const auto& gates = ray.fields[product];
            putLe64(out, static_cast<std::uint64_t>(gates.size()));
            for (const auto gate : gates) putLe16(out, gate);
            putLe16(out, static_cast<std::uint16_t>(ray.firstGateByProduct[product]));
            putLe16(out, ray.gateSpacingByProduct[product]);
            putLeFloat(out, ray.scaleByProduct[product]);
            putLeFloat(out, ray.offsetByProduct[product]);
        }
    }
    putLe16(out, 212);
    return out;
}

void testSpillCarriesNyquistAndLoadsV2() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.messageCount = 7;
    chunk.volumeCoveragePattern = 212;
    chunk.momentEncoding = MomentEncoding::Odim;
    auto ray = makeRay(90.0F, 1.0F, 1, 0.5F, 10000, 250, 4, 30.0, 10000, 250, 4);
    ray.nyquistMetersPerSecond = 6.1F;
    ray.gateCount = 4;
    chunk.rays.push_back(ray);
    const auto path =
        (std::filesystem::temp_directory_path() / "cappedweather-audit-meteorology.cwdv")
            .string();
    CHECK(spillVolume(chunk, path));
    {
        const auto loaded = loadSpilledVolume(path);
        CHECK(loaded != nullptr);
        CHECK(loaded->rays.size() == 1);
        CHECK(std::abs(loaded->rays.front().nyquistMetersPerSecond - 6.1F) < 1e-6F);
        CHECK(loaded->momentEncoding == MomentEncoding::Odim);
        CHECK(loaded->rays.front().fields.at(
                  static_cast<std::size_t>(ProductKind::Reflectivity)) ==
              chunk.rays.front().fields.at(
                  static_cast<std::size_t>(ProductKind::Reflectivity)));
    }
    // A v2 file has no per-ray Nyquist: it must load with 0 (panel fallback),
    // not fail or shift the reader by four bytes per ray.
    {
        chunk.rays.front().nyquistMetersPerSecond = 0.0F;
        const auto v2Bytes = makeVersion2Spill(chunk);
        const auto v2Path =
            (std::filesystem::temp_directory_path() / "cappedweather-audit-v2.cwdv")
                .string();
        {
            std::ofstream file(v2Path, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(v2Bytes.data()),
                       static_cast<std::streamsize>(v2Bytes.size()));
            CHECK(static_cast<bool>(file));
        }
        const auto loaded = loadSpilledVolume(v2Path);
        CHECK(loaded != nullptr);
        CHECK(loaded->rays.size() == 1);
        CHECK(loaded->rays.front().nyquistMetersPerSecond == 0.0F);
        CHECK(loaded->volumeCoveragePattern == 212);
        CHECK(loaded->rays.front().fields.at(
                  static_cast<std::size_t>(ProductKind::Reflectivity)) ==
              chunk.rays.front().fields.at(
                  static_cast<std::size_t>(ProductKind::Reflectivity)));
        std::remove(v2Path.c_str());
    }
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// P1-29/P2-10 shader source assertions
// ---------------------------------------------------------------------------

std::filesystem::path sourceRoot() {
    std::vector<std::filesystem::path> starts;
    const std::filesystem::path fromFile = __FILE__;
    starts.push_back(fromFile.is_absolute() ? fromFile : std::filesystem::absolute(fromFile));
    starts.push_back(std::filesystem::current_path());
    for (const auto& start : starts) {
        auto directory = start;
        if (!std::filesystem::is_directory(directory)) directory = directory.parent_path();
        for (int depth = 0; depth < 8; ++depth) {
            if (std::filesystem::exists(directory / "src/app/shaders/volume.frag"))
                return directory;
            if (!directory.has_parent_path()) break;
            directory = directory.parent_path();
        }
    }
    return {};
}

std::string readTextFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    return std::string(std::istreambuf_iterator<char>(file),
                       std::istreambuf_iterator<char>());
}

void testVolumeShaderNormalizedGradient() {
    const auto root = sourceRoot();
    if (root.empty()) {
        std::cout << "note: source tree not found; shader source assertions skipped\n";
        return;
    }
    const auto glsl = readTextFile(root / "src/app/shaders/volume.frag");
    CHECK(!glsl.empty());
    CHECK(glsl.find("vec3 d = 0.5 * h / span;") != std::string::npos);
    CHECK(glsl.find("uvw += dir * stepMeters / span;") != std::string::npos);
    CHECK(glsl.find("if (weight > 0.01)") != std::string::npos);
    CHECK(glsl.find("filteredValue(uvw + vec3(d.x, 0.0, 0.0))") != std::string::npos);
    CHECK(glsl.find(") / h.x;") != std::string::npos);
    CHECK(glsl.find("vec3 uvw = (gEye.xyz + dir * t - lo) / span;") != std::string::npos);

    const auto hlsl = readTextFile(root / "src/app/volume_canvas.cpp");
    if (hlsl.empty()) {
        std::cout << "note: volume_canvas.cpp missing; embedded HLSL check skipped\n";
        return;
    }
    CHECK(hlsl.find("const float3 d = 0.5 * h / span;") != std::string::npos);
    CHECK(hlsl.find("uvw += dir * stepMeters / span;") != std::string::npos);
    CHECK(hlsl.find("if (weight > 0.01)") != std::string::npos);
    CHECK(hlsl.find("filteredValue(uvw + float3(d.x, 0.0, 0.0))") != std::string::npos);
    CHECK(hlsl.find(") / h.x;") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Lane runner
// ---------------------------------------------------------------------------

int failures = 0;

template <typename Function>
void run(const char* name, Function&& function) {
    try {
        function();
        std::cout << "ok " << name << '\n';
    } catch (const AuditFailure&) {
        std::cerr << "FAIL " << name << '\n';
        ++failures;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        ++failures;
    }
}

} // namespace

int runAuditMeteorologyTests() {
    failures = 0;
    run("P1-9 velocity gap reset", testVelocityGapResetsPrevious);
    run("P1-10 out-of-Nyquist", testVelocityOutOfNyquistIsNotFolded);
    run("P1-11 azimuth gap", testVelocityAzimuthGapNotJoined);
    run("P1-12 both-ray REF", testCirculationRequiresBothRayReflectivity);
    run("P1-13 rayB range table", testCirculationRayBUsesItsOwnRangeTable);
    run("P1-14 skipped tilts", testCirculationSkipsAtMostOneMissingTilt);
    run("P1-15 shear close-range floor", testShearCloseRangeFloor);
    run("P1-16 shear north wrap", testShearWrapsAcrossNorth);
    run("P1-17 shear REF guard", testShearRequiresReflectivity);
    run("P1-18 debris multi-gate", testDebrisRequiresMultipleLowCcGates);
    run("P1-19 debris close-range window", testDebrisCloseRangeAzimuthWindow);
    run("P1-20 debris valid-CC tilt", testDebrisSearchesLowestTiltWithValidCc);
    run("P1-21 bright band height", testBrightBandRejectsBiologicalLayer);
    run("P1-22 AGL VIL density", testHailVilDensityUsesAgl);
    run("P1-23 ZDR continuity", testZdrColumnVerticalContinuity);
    run("P1-24 CC slant mapping", testRainfallCcVetoMapsBySlant);
    run("P1-25 SRH layer top", testSrhTruncatedLayerIsInvalid);
    run("P1-26 TBSS circular width", testTbssCircularWidthAroundNorth);
    run("P1-29/P2-10 shader gradient", testVolumeShaderNormalizedGradient);
    run("P1-30 spill Nyquist/v2", testSpillCarriesNyquistAndLoadsV2);
    run("P1-33 Level II block size", testLevel2MomentBlockSize);
    run("P1-1/P1-2/P1-3/P1-6 ODIM V2_4", testOdimV24RstartAndRootHow);
    run("P1-7/P1-8 GLM unsigned/area", testGlmUnsignedAndAreaUnits);
    if (failures != 0) {
        std::cerr << failures << " meteorology audit test(s) failed\n";
        return 1;
    }
    return 0;
}
