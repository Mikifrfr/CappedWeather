#include "core/bright_band.hpp"

#include "core/radar_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

namespace cappedweather {

namespace {

constexpr std::size_t kGoodGateCount = 2000;
constexpr double kGoodCoverageDegrees = 270.0;
constexpr double kGoodIqrMeters = 750.0;
constexpr std::size_t kMarginalGateCount = 500;
constexpr double kMarginalCoverageDegrees = 180.0;
constexpr double kMarginalIqrMeters = 1500.0;
constexpr std::size_t kMinGates = 60;
constexpr double kMinCoverageDegrees = 90.0;
// A melting layer is a mid-level feature; a low biological/AP layer is not.
constexpr double kMinBrightBandHeightMeters = 1500.0;
constexpr double kMaxBrightBandHeightMeters = 6000.0;
// The CC dip must be a local minimum: CC has to recover above the layer.
constexpr double kMinCcRecovery = 0.02;

double ringCoverage(std::vector<double> azimuths) {
    azimuths.erase(std::remove_if(azimuths.begin(), azimuths.end(),
                                  [](const double azimuth) { return !std::isfinite(azimuth); }),
                   azimuths.end());
    if (azimuths.empty()) return 0.0;
    for (auto& azimuth : azimuths) {
        azimuth = std::fmod(azimuth, 360.0);
        if (azimuth < 0.0) azimuth += 360.0;
    }
    std::sort(azimuths.begin(), azimuths.end());
    double largestGap = 0.0;
    for (std::size_t i = 1; i < azimuths.size(); ++i)
        largestGap = std::max(largestGap, azimuths[i] - azimuths[i - 1]);
    largestGap = std::max(largestGap, azimuths.front() + 360.0 - azimuths.back());
    return 360.0 - largestGap;
}

}  // namespace

BrightBandEstimate estimateBrightBand(const DecodedChunk& chunk, const double radarElevationMeters,
                                      const BrightBandConfig config) {
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    BrightBandEstimate estimate;
    std::vector<double> heights;
    std::vector<double> usedAzimuths;
    for (const auto& ray : chunk.rays) {
        if (!ray.has(ProductKind::CorrelationCoefficient) || !ray.has(ProductKind::Reflectivity))
            continue;
        const auto& ccField = ray.fields.at(ccIndex);
        const auto& refField = ray.fields.at(refIndex);
        const auto ccSpacing = ray.gateSpacingByProduct.at(ccIndex);
        const auto refSpacing = ray.gateSpacingByProduct.at(refIndex);
        if (ccSpacing == 0 || refSpacing == 0) continue;
        const auto ccFirst = ray.firstGateByProduct.at(ccIndex);
        const auto refFirst = ray.firstGateByProduct.at(refIndex);
        const auto ccValueAt = [&](const std::size_t gate) -> std::optional<double> {
            const auto cc = nativeValue(ccField[gate], ray.scaleByProduct.at(ccIndex),
                                        ray.offsetByProduct.at(ccIndex));
            if (!cc || !std::isfinite(*cc)) return std::nullopt;
            return *cc;
        };
        bool rayUsed = false;
        // Contiguous run of qualifying gates. The run is held until it ends
        // so the first valid CC above it can prove a local vertical gradient
        // (melting layers recover to ice CC above; bio/AP layers do not).
        std::size_t runStart = 0;
        std::size_t runEnd = 0;
        bool inRun = false;
        double runMinCc = std::numeric_limits<double>::infinity();
        const auto flushRun = [&]() {
            if (!inRun) return;
            inRun = false;
            std::optional<double> aboveCc;
            for (std::size_t gate = runEnd + 1; gate < ccField.size(); ++gate) {
                const auto above = ccValueAt(gate);
                if (!above) continue;
                aboveCc = above;
                break;
            }
            if (!aboveCc || *aboveCc - runMinCc < kMinCcRecovery) return;
            for (std::size_t gate = runStart; gate <= runEnd; ++gate) {
                const double slant = gateCenterSlantRange(ccFirst, ccSpacing, gate);
                if (slant <= 0.0) continue;
                const double height =
                    standardBeamGeometry(slant, ray.elevationDegrees).heightAboveRadarMeters +
                    radarElevationMeters;
                if (!std::isfinite(height) || height < kMinBrightBandHeightMeters ||
                    height > kMaxBrightBandHeightMeters)
                    continue;
                heights.push_back(height);
                rayUsed = true;
            }
        };
        for (std::size_t gate = 0; gate < ccField.size(); ++gate) {
            const double slant = gateCenterSlantRange(ccFirst, ccSpacing, gate);
            if (slant <= 0.0) {
                flushRun();
                continue;
            }
            const double height =
                standardBeamGeometry(slant, ray.elevationDegrees).heightAboveRadarMeters +
                radarElevationMeters;
            if (!std::isfinite(height) || height < kMinBrightBandHeightMeters ||
                height > kMaxBrightBandHeightMeters) {
                flushRun();
                continue;
            }
            const auto cc = ccValueAt(gate);
            if (!cc) {
                flushRun();
                continue;
            }
            if (*cc < config.minCorrelationCoefficient ||
                *cc >= config.maxCorrelationCoefficient) {
                flushRun();
                continue;
            }
            const auto refGate = gateIndexForSlantRange(slant, refFirst, refSpacing, refField.size());
            if (!refGate) {
                flushRun();
                continue;
            }
            const auto ref = nativeValue(refField.at(*refGate), ray.scaleByProduct.at(refIndex),
                                         ray.offsetByProduct.at(refIndex));
            if (!ref || !std::isfinite(*ref) || *ref < config.minReflectivityDbz ||
                *ref > config.maxReflectivityDbz) {
                flushRun();
                continue;
            }
            if (!inRun) {
                inRun = true;
                runStart = gate;
                runMinCc = *cc;
            }
            runEnd = gate;
            runMinCc = std::min(runMinCc, *cc);
        }
        flushRun();
        if (rayUsed) usedAzimuths.push_back(ray.azimuthDegrees);
    }
    estimate.gateCount = heights.size();
    estimate.azimuthCoverageDegrees = ringCoverage(usedAzimuths);
    if (estimate.gateCount < kMinGates ||
        estimate.azimuthCoverageDegrees < kMinCoverageDegrees) {
        return estimate;
    }
    // Only three order statistics are read: select each in O(n) instead of a
    // full sort of the (often 10^5-10^6 gate) height list.
    const auto quantile = [&heights](const double fraction) {
        const auto index = static_cast<std::size_t>(
            fraction * static_cast<double>(heights.size() - 1));
        std::nth_element(heights.begin(),
                         heights.begin() + static_cast<std::ptrdiff_t>(index), heights.end());
        return heights[index];
    };
    const double q25 = quantile(0.25);
    const double median = quantile(0.50);
    const double q75 = quantile(0.75);
    estimate.heightMslMeters = median;
    estimate.iqrMeters = q75 - q25;
    if (!std::isfinite(median) || !std::isfinite(estimate.iqrMeters)) return estimate;
    estimate.valid = true;
    if (estimate.gateCount >= kGoodGateCount &&
        estimate.azimuthCoverageDegrees >= kGoodCoverageDegrees &&
        estimate.iqrMeters <= kGoodIqrMeters) {
        estimate.quality = BrightBandQuality::Good;
    } else if (estimate.gateCount >= kMarginalGateCount &&
               estimate.azimuthCoverageDegrees >= kMarginalCoverageDegrees &&
               estimate.iqrMeters <= kMarginalIqrMeters) {
        estimate.quality = BrightBandQuality::Marginal;
    } else {
        estimate.quality = BrightBandQuality::Poor;
    }
    return estimate;
}

}  // namespace cappedweather
