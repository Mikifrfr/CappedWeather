#include "core_tests_harness.hpp"


DecodedRay syntheticDerivedRay(const float azimuth, const std::uint8_t elevationNumber,
                               const float elevationDegrees, const double reflectivityDbz) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto encoded = static_cast<std::uint16_t>(std::lround(reflectivityDbz * 2.0 + 66.0));
    ray.fields.at(index).assign(32, encoded);
    ray.firstGateByProduct.at(index) = 0;
    ray.gateSpacingByProduct.at(index) = 1000;
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 66.0F;
    return ray;
}

DecodedRay syntheticRainRay(const float azimuth, const std::uint8_t elevationNumber,
                            const float elevationDegrees, const int firstGateMeters,
                            const int gateSpacingMeters, const std::size_t gateCount,
                            const double reflectivityDbz, const bool echo) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto encoded =
        echo ? static_cast<std::uint16_t>(std::lround(reflectivityDbz * 2.0 + 66.0))
             : static_cast<std::uint16_t>(0);
    ray.fields.at(index).assign(gateCount, encoded);
    ray.firstGateByProduct.at(index) = static_cast<std::int16_t>(firstGateMeters);
    ray.gateSpacingByProduct.at(index) = static_cast<std::uint16_t>(gateSpacingMeters);
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 66.0F;
    return ray;
}

void attachRainCorrelation(DecodedRay& ray, const double correlationCoefficient) {
    const auto index = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto count = ray.fields.at(reflectivityIndex).size();
    ray.fields.at(index).assign(
        count, static_cast<std::uint16_t>(std::lround(correlationCoefficient * 100.0)));
    ray.firstGateByProduct.at(index) = ray.firstGateByProduct.at(reflectivityIndex);
    ray.gateSpacingByProduct.at(index) = ray.gateSpacingByProduct.at(reflectivityIndex);
    ray.scaleByProduct.at(index) = 100.0F;
    ray.offsetByProduct.at(index) = 0.0F;
}

// Lowest tilt at 0.5 deg over ground 10-25 km (gateCount 16) plus a 30 deg tilt
// that samples the same ground range up to ~60 km, so the column guard can
// actually look above 3 km. Radar altitude is the caller's problem.
DecodedChunk rainVolume(const std::string& radarId, const double reflectivityDbz,
                        const std::size_t gateCount, const double topReflectivityDbz,
                        const bool echo) {
    DecodedChunk chunk;
    chunk.radarId = radarId;
    chunk.rays.push_back(
        syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, gateCount, reflectivityDbz, echo));
    chunk.rays.push_back(
        syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60, topReflectivityDbz, true));
    return chunk;
}

// ZDR on the WSR-88D Message 31 packing (scale 16, offset 129), attached to the
// same gate count/geometry as reflectivity so the relation can read it.
void attachRainDifferentialReflectivity(DecodedRay& ray,
                                        const double differentialReflectivityDb) {
    const auto index = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto count = ray.fields.at(reflectivityIndex).size();
    const auto encoded = static_cast<std::uint16_t>(std::clamp<long>(
        std::lround(differentialReflectivityDb * 16.0 + 129.0), 2, 65535));
    ray.fields.at(index).assign(count, encoded);
    ray.firstGateByProduct.at(index) = ray.firstGateByProduct.at(reflectivityIndex);
    ray.gateSpacingByProduct.at(index) = ray.gateSpacingByProduct.at(reflectivityIndex);
    ray.scaleByProduct.at(index) = 16.0F;
    ray.offsetByProduct.at(index) = 129.0F;
}

// KDP on the ODIM 16-bit packing the reader emits (scale 1023.9375,
// offset 32768), attached to the reflectivity geometry.
void attachRainSpecificDifferentialPhase(DecodedRay& ray, const double kdpDegreesPerKm) {
    const auto index = static_cast<std::size_t>(ProductKind::SpecificDifferentialPhase);
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto count = ray.fields.at(reflectivityIndex).size();
    const auto encoded = static_cast<std::uint16_t>(std::clamp<long>(
        std::lround(kdpDegreesPerKm * 1023.9375 + 32768.0), 2, 65534));
    ray.fields.at(index).assign(count, encoded);
    ray.firstGateByProduct.at(index) = ray.firstGateByProduct.at(reflectivityIndex);
    ray.gateSpacingByProduct.at(index) = ray.gateSpacingByProduct.at(reflectivityIndex);
    ray.scaleByProduct.at(index) = 1023.9375F;
    ray.offsetByProduct.at(index) = 32768.0F;
}

RadarStormFeature syntheticFeature(const double lat, const double lon, const double dbz,
                                                 const bool rotating) {
    RadarStormFeature feature;
    feature.latitudeDeg = lat;
    feature.longitudeDeg = lon;
    feature.maximumReflectivityDbz = dbz;
    feature.rotating = rotating;
    feature.azimuthalShearPerSecond = rotating ? 0.004 : 0.001;
    return feature;
}

DecodedRay syntheticVadRay(const float azimuth, const std::uint8_t elevationNumber,
                           const float elevationDegrees, const double radialVelocity) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 10.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto index = static_cast<std::size_t>(ProductKind::Velocity);
    // (encoded - offset) / scale encoding; offset keeps negatives encodable.
    const auto encoded =
        static_cast<std::uint16_t>(std::lround(radialVelocity * 2.0 + 2000.0));
    ray.fields.at(index).assign(20, encoded);
    ray.firstGateByProduct.at(index) = 0;
    ray.gateSpacingByProduct.at(index) = 1000;
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 2000.0F;
    return ray;
}

DecodedRay syntheticZdrRay(const float azimuth, const std::uint8_t elevationNumber,
                           const float elevationDegrees, const double zdrDb,
                           const double reflectivityDbz, const int firstGateMeters,
                           const std::size_t gateCount) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto zdrIndex = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields.at(zdrIndex).assign(
        gateCount, static_cast<std::uint16_t>(std::lround(zdrDb * 100.0)));
    ray.firstGateByProduct.at(zdrIndex) = static_cast<std::int16_t>(firstGateMeters);
    ray.gateSpacingByProduct.at(zdrIndex) = 1000;
    ray.scaleByProduct.at(zdrIndex) = 100.0F;
    ray.offsetByProduct.at(zdrIndex) = 0.0F;
    ray.fields.at(refIndex).assign(
        gateCount, static_cast<std::uint16_t>(std::lround(reflectivityDbz * 2.0 + 66.0)));
    ray.firstGateByProduct.at(refIndex) = static_cast<std::int16_t>(firstGateMeters);
    ray.gateSpacingByProduct.at(refIndex) = 1000;
    ray.scaleByProduct.at(refIndex) = 2.0F;
    ray.offsetByProduct.at(refIndex) = 66.0F;
    return ray;
}

DecodedRay syntheticBrightBandRay(const float azimuth, const std::uint8_t elevationNumber,
                                  const float elevationDegrees) {
    // Stratiform ray: CC dips to 0.93 exactly where the beam crosses
    // 2700-3300 m, 0.995 elsewhere, REF steady at 30 dBZ.
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 3.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields.at(ccIndex).assign(120, static_cast<std::uint16_t>(995));
    ray.firstGateByProduct.at(ccIndex) = 0;
    ray.gateSpacingByProduct.at(ccIndex) = 1000;
    ray.scaleByProduct.at(ccIndex) = 1000.0F;
    ray.offsetByProduct.at(ccIndex) = 0.0F;
    ray.fields.at(refIndex).assign(120, static_cast<std::uint16_t>(30 * 2 + 66));
    ray.firstGateByProduct.at(refIndex) = 0;
    ray.gateSpacingByProduct.at(refIndex) = 1000;
    ray.scaleByProduct.at(refIndex) = 2.0F;
    ray.offsetByProduct.at(refIndex) = 66.0F;
    // Dip gates are chosen by the same curved beam height the detector
    // measures (flat slant*sin would sit ~600 m low at 100 km).
    for (std::size_t gate = 0; gate < 120; ++gate) {
        const double slant = 500.0 + gate * 1000.0;
        const double height =
            standardBeamGeometry(slant, elevationDegrees).heightAboveRadarMeters + 300.0;
        if (height >= 2700.0 && height <= 3300.0)
            ray.fields.at(ccIndex).at(gate) = static_cast<std::uint16_t>(930);
    }
    return ray;
}

DecodedRay syntheticTbssRay(const float azimuth, const std::uint8_t elevationNumber,
                            const float elevationDegrees, const double coreDbz,
                            const std::size_t spikeGates) {
    // Core at gates 20-24, weak-echo spike immediately behind (gates 25+),
    // echo-free (encoded 1) everywhere else.
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields.at(refIndex).assign(60, static_cast<std::uint16_t>(1));
    ray.firstGateByProduct.at(refIndex) = 0;
    ray.gateSpacingByProduct.at(refIndex) = 1000;
    ray.scaleByProduct.at(refIndex) = 2.0F;
    ray.offsetByProduct.at(refIndex) = 66.0F;
    const auto setDbz = [&](const std::size_t gate, const double dbz) {
        ray.fields.at(refIndex).at(gate) =
            static_cast<std::uint16_t>(std::lround(dbz * 2.0 + 66.0));
    };
    for (std::size_t gate = 20; gate <= 24; ++gate) setDbz(gate, coreDbz);
    for (std::size_t gate = 25; gate < 25 + spikeGates && gate < 60; ++gate) setDbz(gate, 15.0);
    return ray;
}

VadLevel syntheticVadLevel(const double heightMslMeters, const double uEast, const double vNorth,
                           const std::size_t gates,
                           const VadQuality quality) {
    VadLevel level;
    level.heightMslMeters = heightMslMeters;
    level.speedMetersPerSecond = std::hypot(uEast, vNorth);
    level.directionFromDegrees =
        std::fmod(std::atan2(-uEast, -vNorth) * 180.0 / 3.14159265358979323846 + 360.0, 360.0);
    level.gateCount = gates;
    level.azimuthCoverageDegrees = 360.0;
    level.quality = quality;
    return level;
}

std::string fixturePath(const char* name) {
    const std::string roots[] = {
        "tests/fixtures/",
        "../tests/fixtures/",
        "../../tests/fixtures/",
    };
    for (const auto& root : roots) {
        std::ifstream file(root + name, std::ios::binary);
        if (file) return root + name;
    }
    return {};
}

void writeBigEndian16(std::vector<std::byte>& bytes, const std::size_t offset, const std::uint16_t value) {
    bytes[offset] = static_cast<std::byte>(value >> 8U);
    bytes[offset + 1] = static_cast<std::byte>(value & 0xffU);
}

void writeBigEndian32(std::vector<std::byte>& bytes, const std::size_t offset, const std::uint32_t value) {
    bytes[offset] = static_cast<std::byte>(value >> 24U);
    bytes[offset + 1] = static_cast<std::byte>((value >> 16U) & 0xffU);
    bytes[offset + 2] = static_cast<std::byte>((value >> 8U) & 0xffU);
    bytes[offset + 3] = static_cast<std::byte>(value & 0xffU);
}

DecodedRay syntheticFusionRay(const float azimuth, const ProductKind product,
                              const std::uint16_t encoded) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = 1;
    ray.elevationDegrees = 0.5F;
    const auto index = static_cast<std::size_t>(product);
    ray.fields[index] = std::vector<std::uint16_t>(32, encoded);
    ray.firstGateByProduct[index] = 5000;
    ray.gateSpacingByProduct[index] = 1000;
    ray.scaleByProduct[index] = 2.0F;
    ray.offsetByProduct[index] = product == ProductKind::Reflectivity ? 66.0F : 129.0F;
    return ray;
}

std::vector<std::byte> readFixtureBytes(const char* name) {
    // Committed fixtures live in tests/fixtures; ctest runs from the build
    // directory, developers sometimes from the source root.
    const std::string roots[] = {
        "tests/fixtures/",
        "../tests/fixtures/",
        "../../tests/fixtures/",
    };
    for (const auto& root : roots) {
        std::ifstream file(root + name, std::ios::binary);
        if (!file) continue;
        const std::string raw((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
        std::vector<std::byte> data;
        data.reserve(raw.size());
        for (const char c : raw) data.push_back(static_cast<std::byte>(c));
        return data;
    }
    return {};
}

DecodedRay syntheticCoupletRay(const float azimuth, const std::uint8_t elevationNumber,
                               const float elevationDegrees, const double reflectivityDbz) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = elevationNumber;
    ray.elevationDegrees = elevationDegrees;
    constexpr std::size_t gates = 200;
    const auto reflIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto velIndex = static_cast<std::size_t>(ProductKind::Velocity);
    const auto reflEncoded =
        static_cast<std::uint16_t>(std::lround(reflectivityDbz * 2.0 + 66.0));
    ray.fields.at(reflIndex).assign(gates, reflEncoded);
    ray.firstGateByProduct.at(reflIndex) = 10000;
    ray.gateSpacingByProduct.at(reflIndex) = 250;
    ray.scaleByProduct.at(reflIndex) = 2.0F;
    ray.offsetByProduct.at(reflIndex) = 66.0F;
    ray.fields.at(velIndex).assign(gates, 129); // placeholder; grid carries truth
    ray.firstGateByProduct.at(velIndex) = 10000;
    ray.gateSpacingByProduct.at(velIndex) = 250;
    ray.scaleByProduct.at(velIndex) = 2.0F;
    ray.offsetByProduct.at(velIndex) = 129.0F;
    return ray;
}

std::vector<std::vector<float>> coupletGrid(const DecodedChunk& chunk, const float neg,
                                            const float pos, const std::size_t firstGate,
                                            const std::size_t lastGate) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<std::vector<float>> grid(chunk.rays.size());
    for (std::size_t r = 0; r < chunk.rays.size(); ++r) {
        grid[r].assign(chunk.rays[r].fields.at(static_cast<std::size_t>(ProductKind::Velocity)).size(),
                       nan);
    }
    // Even ray index = negative side, odd = positive side (pairs at 90/91).
    for (std::size_t r = 0; r < chunk.rays.size(); ++r) {
        const float value = (r % 2 == 0) ? neg : pos;
        for (std::size_t g = firstGate; g <= lastGate && g < grid[r].size(); ++g) {
            grid[r][g] = value;
        }
    }
    return grid;
}

DecodedChunk twoTiltCoupletChunk(const double reflDbz, const float lowElev,
                                 const float highElev, const float azA,
                                 const float azB) {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    // Filler ray at 200 deg breaks the wraparound pair: with only two rays
    // the 91->90 wrap gap is 1 deg so the detector treats it as adjacent
    // and double-counts. A distant third ray forces both non-couplet pairs
    // past the 5-deg adjacency cap, leaving exactly one couplet per tilt.
    chunk.rays.push_back(syntheticCoupletRay(azA, 1, lowElev, reflDbz));
    chunk.rays.push_back(syntheticCoupletRay(azB, 1, lowElev, reflDbz));
    chunk.rays.push_back(syntheticCoupletRay(200.0F, 1, lowElev, 10.0));
    chunk.rays.push_back(syntheticCoupletRay(azA, 2, highElev, reflDbz));
    chunk.rays.push_back(syntheticCoupletRay(azB, 2, highElev, reflDbz));
    chunk.rays.push_back(syntheticCoupletRay(200.0F, 2, highElev, 10.0));
    return chunk;
}

DecodedRay syntheticHailRay(const float azimuth, const double vilKgPerM2,
                            const double echoTopKft, const double reflectivityDbz,
                            const std::size_t firstGate, const std::size_t lastGate) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = 1;
    ray.elevationDegrees = 0.5F;
    constexpr std::size_t gates = 200;
    const auto reflIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto vilIndex = static_cast<std::size_t>(ProductKind::VerticallyIntegratedLiquid);
    const auto etIndex = static_cast<std::size_t>(ProductKind::EchoTop);
    ray.fields.at(reflIndex).assign(
        gates, static_cast<std::uint16_t>(std::lround(10.0 * 2.0 + 66.0)));
    for (std::size_t g = firstGate; g <= lastGate && g < gates; ++g) {
        ray.fields.at(reflIndex)[g] =
            static_cast<std::uint16_t>(std::lround(reflectivityDbz * 2.0 + 66.0));
    }
    ray.firstGateByProduct.at(reflIndex) = 10000;
    ray.gateSpacingByProduct.at(reflIndex) = 250;
    ray.scaleByProduct.at(reflIndex) = 2.0F;
    ray.offsetByProduct.at(reflIndex) = 66.0F;
    ray.fields.at(vilIndex).assign(gates, 2);  // 0.0 kg/m2 background
    ray.firstGateByProduct.at(vilIndex) = 10000;
    ray.gateSpacingByProduct.at(vilIndex) = 250;
    ray.scaleByProduct.at(vilIndex) = 10.0F;
    ray.offsetByProduct.at(vilIndex) = 2.0F;
    ray.fields.at(etIndex).assign(gates, 2);  // 0.0 kft background
    ray.firstGateByProduct.at(etIndex) = 10000;
    ray.gateSpacingByProduct.at(etIndex) = 250;
    ray.scaleByProduct.at(etIndex) = 10.0F;
    ray.offsetByProduct.at(etIndex) = 2.0F;
    for (std::size_t g = firstGate; g <= lastGate && g < gates; ++g) {
        ray.fields.at(vilIndex)[g] =
            static_cast<std::uint16_t>(std::lround(vilKgPerM2 * 10.0 + 2.0));
        ray.fields.at(etIndex)[g] =
            static_cast<std::uint16_t>(std::lround(echoTopKft * 10.0 + 2.0));
    }
    return ray;
}

DecodedRay syntheticTdsRay(const float azimuth, const double cc, const double refDbz,
                           const double zdrDb) {
    DecodedRay ray;
    ray.azimuthDegrees = azimuth;
    ray.azimuthResolutionDegrees = 1.0F;
    ray.elevationNumber = 1;
    ray.elevationDegrees = 0.5F;
    constexpr std::size_t gates = 200;
    const auto reflIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto zdrIndex = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    ray.fields.at(reflIndex).assign(
        gates, static_cast<std::uint16_t>(std::lround(refDbz * 2.0 + 66.0)));
    ray.firstGateByProduct.at(reflIndex) = 10000;
    ray.gateSpacingByProduct.at(reflIndex) = 250;
    ray.scaleByProduct.at(reflIndex) = 2.0F;
    ray.offsetByProduct.at(reflIndex) = 66.0F;
    ray.fields.at(ccIndex).assign(
        gates, static_cast<std::uint16_t>(std::lround(cc * 254.0 + 1.0)));
    ray.firstGateByProduct.at(ccIndex) = 10000;
    ray.gateSpacingByProduct.at(ccIndex) = 250;
    ray.scaleByProduct.at(ccIndex) = 254.0F;
    ray.offsetByProduct.at(ccIndex) = 1.0F;
    ray.fields.at(zdrIndex).assign(
        gates, static_cast<std::uint16_t>(std::lround(zdrDb * 16.0 + 129.0)));
    ray.firstGateByProduct.at(zdrIndex) = 10000;
    ray.gateSpacingByProduct.at(zdrIndex) = 250;
    ray.scaleByProduct.at(zdrIndex) = 16.0F;
    ray.offsetByProduct.at(zdrIndex) = 129.0F;
    return ray;
}

CirculationDetection syntheticTdsParent(double lat, double lon) {
    CirculationDetection parent;
    parent.kind = CirculationKind::TornadoVortex;
    parent.latitudeDeg = lat;
    parent.longitudeDeg = lon;
    parent.maxDeltaVelocityMetersPerSecond = 45.0;
    return parent;
}
