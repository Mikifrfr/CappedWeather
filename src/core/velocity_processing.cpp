#include "core/velocity_processing.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace cappedweather {

namespace {
constexpr double kPi = 3.14159265358979323846;

double closestFold(double value, const double reference, const double interval) {
    if (!std::isfinite(value) || !std::isfinite(reference) || interval <= 0.0) return value;
    return value + std::round((reference - value) / interval) * interval;
}
}

ProcessedVelocity processVelocity(const DecodedChunk& chunk,
                                  const VelocityProcessingOptions options) {
    const auto velocityIndex = static_cast<std::size_t>(ProductKind::Velocity);
    const auto missing = std::numeric_limits<float>::quiet_NaN();
    const auto rayNyquist = [&](const DecodedRay& ray) {
        // True per-ray folding interval when the source carries it (ODIM
        // how/NI); the panel default otherwise (NEXRAD has no per-ray NI).
        return ray.nyquistMetersPerSecond > 0.0F
                   ? static_cast<double>(ray.nyquistMetersPerSecond)
                   : options.nyquistVelocityMetersPerSecond;
    };
    ProcessedVelocity result(chunk.rays.size());
    for (std::size_t rayIndex = 0; rayIndex < chunk.rays.size(); ++rayIndex) {
        const auto& ray = chunk.rays[rayIndex];
        if (!ray.has(ProductKind::Velocity)) continue;
        const auto& encodedValues = ray.fields[velocityIndex];
        auto& values = result[rayIndex];
        values.assign(encodedValues.size(), missing);
        // Hoist calibration out of the gate loop: nativeValue()'s validation
        // and std::array::at() bounds checks otherwise run per gate across
        // millions of gates and block vectorization.
        const float scale = ray.scaleByProduct[velocityIndex];
        const float offset = ray.offsetByProduct[velocityIndex];
        const bool calibrationValid =
            std::isfinite(scale) && scale > 0.0F && std::isfinite(offset);
        double previous = missing;
        // Only a gate that is itself inside the folding interval is a valid
        // continuous reference. A preserved out-of-Nyquist value is already
        // dealiased, so the next folded gate must not be snapped against it.
        bool previousFolded = false;
        const double nyquist = rayNyquist(ray);
        const double interval = nyquist * 2.0;
        for (std::size_t gate = 0; gate < encodedValues.size(); ++gate) {
            const std::uint16_t encoded = encodedValues[gate];
            if (encoded <= 1 || !calibrationValid) {
                // Missing/range-folded gate: the next valid gate must not be
                // unfolded against a stale pre-gap value.
                previous = missing;
                previousFolded = false;
                continue;
            }
            const double raw = (static_cast<double>(encoded) - static_cast<double>(offset)) /
                               static_cast<double>(scale);
            double value = raw;
            if (options.mode != VelocityProcessingMode::Native) {
                if (std::abs(raw) > nyquist) {
                    // Raw already outside Nyquist: a genuinely dealiased or
                    // storm-relative value is plausible as-is, and folding it
                    // would snap it to the wrong interval. Keep raw unless it
                    // exceeds the physical cap.
                    if (options.maxPhysicalVelocityMetersPerSecond > 0.0 &&
                        std::abs(raw) > options.maxPhysicalVelocityMetersPerSecond) {
                        values[gate] = missing;
                        previous = missing;
                        previousFolded = false;
                        continue;
                    }
                } else if (previousFolded && std::isfinite(previous) && interval > 0.0 &&
                           std::abs(raw - previous) > nyquist) {
                    value = closestFold(raw, previous, interval);
                    if (options.maxPhysicalVelocityMetersPerSecond > 0.0 &&
                        std::abs(value) > options.maxPhysicalVelocityMetersPerSecond) {
                        // Over-unfolded: fail closed (NaN) so it can never
                        // become a couplet, and reset previous instead of
                        // propagating the error to the next gate.
                        values[gate] = missing;
                        previous = missing;
                        previousFolded = false;
                        continue;
                    }
                }
            }
            values[gate] = static_cast<float>(value);
            previous = value;
            previousFolded = std::abs(raw) <= nyquist;
        }
    }

    if (options.mode != VelocityProcessingMode::Native) {
        std::vector<std::size_t> order(chunk.rays.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&chunk](const auto left, const auto right) {
            const auto& a = chunk.rays[left];
            const auto& b = chunk.rays[right];
            if (a.elevationNumber != b.elevationNumber) {
                return a.elevationNumber < b.elevationNumber;
            }
            // Non-finite azimuths would violate strict weak ordering (UB).
            const bool aFinite = std::isfinite(a.azimuthDegrees);
            const bool bFinite = std::isfinite(b.azimuthDegrees);
            if (aFinite != bFinite) return aFinite;
            if (!aFinite) return false;
            return a.azimuthDegrees < b.azimuthDegrees;
        });
        for (std::size_t orderedIndex = 1; orderedIndex < order.size(); ++orderedIndex) {
            const auto previousIndex = order[orderedIndex - 1];
            const auto currentIndex = order[orderedIndex];
            // Intentional: 0/360 wrap neighbours are not joined; this is display
            // unfolding only, not for nowcast, so the north seam stays unfolded.
            if (chunk.rays[previousIndex].elevationNumber != chunk.rays[currentIndex].elevationNumber) continue;
            // Do not join across a missing sector: the first ray after a large
            // circular gap is not a dealiasing neighbour.
            const auto& previousRay = chunk.rays[previousIndex];
            const auto& currentRay = chunk.rays[currentIndex];
            if (!std::isfinite(previousRay.azimuthDegrees) ||
                !std::isfinite(currentRay.azimuthDegrees)) {
                continue;
            }
            double azimuthGap = std::fabs(static_cast<double>(currentRay.azimuthDegrees) -
                                          static_cast<double>(previousRay.azimuthDegrees));
            if (azimuthGap > 180.0) azimuthGap = 360.0 - azimuthGap;
            double beamwidth = static_cast<double>(currentRay.azimuthResolutionDegrees);
            if (!std::isfinite(beamwidth) || beamwidth <= 0.0) beamwidth = 1.0;
            if (azimuthGap > beamwidth * 1.5) continue;
            auto& current = result[currentIndex];
            const auto& previous = result[previousIndex];
            const auto commonGates = std::min(current.size(), previous.size());
            // Same-tilt neighbors share a scan (and NI); prefer the pair's
            // own interval, panel default only when both rays lack one.
            const double pairNyquist = chunk.rays[currentIndex].nyquistMetersPerSecond > 0.0F
                                           ? chunk.rays[currentIndex].nyquistMetersPerSecond
                                           : (chunk.rays[previousIndex].nyquistMetersPerSecond > 0.0F
                                                  ? chunk.rays[previousIndex].nyquistMetersPerSecond
                                                  : options.nyquistVelocityMetersPerSecond);
            const double interval = pairNyquist * 2.0;
            const double nyquist = pairNyquist;
            for (std::size_t gate = 0; gate < commonGates; ++gate) {
                if (!std::isfinite(current[gate]) || !std::isfinite(previous[gate])) continue;
                // A value kept outside Nyquist by the radial pass is already
                // dealiased: never fold it into a different interval here.
                if (nyquist > 0.0 &&
                    std::abs(static_cast<double>(current[gate])) > nyquist) {
                    continue;
                }
                // Conditional azimuthal unfold: same Nyquist-gated rule as
                // radial. Prevents a folded ray from dragging its neighbour
                // into a stacked fold.
                if (std::abs(static_cast<double>(current[gate]) -
                             static_cast<double>(previous[gate])) <= nyquist)
                    continue;
                double unfolded = closestFold(current[gate], previous[gate], interval);
                if (options.maxPhysicalVelocityMetersPerSecond > 0.0 &&
                    std::abs(unfolded) > options.maxPhysicalVelocityMetersPerSecond &&
                    std::abs(static_cast<double>(current[gate])) <= nyquist) {
                    current[gate] = std::numeric_limits<float>::quiet_NaN();
                    continue;
                }
                current[gate] = static_cast<float>(unfolded);
            }
        }
    }

    if (options.mode == VelocityProcessingMode::StormRelative) {
        for (std::size_t rayIndex = 0; rayIndex < chunk.rays.size(); ++rayIndex) {
            const auto angle = (static_cast<double>(chunk.rays[rayIndex].azimuthDegrees) -
                                options.stormMotionDirectionDegrees) * kPi / 180.0;
            const auto radialStormMotion = options.stormMotionSpeedMetersPerSecond * std::cos(angle);
            for (auto& value : result[rayIndex]) {
                if (std::isfinite(value)) value = static_cast<float>(value - radialStormMotion);
            }
        }
    }
    return result;
}

} // namespace cappedweather
