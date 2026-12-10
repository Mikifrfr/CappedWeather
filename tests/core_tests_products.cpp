#include "core_tests_harness.hpp"


void testProducts() {
    assert(productDescriptors().size() == 11);
    assert(productDescriptor(ProductKind::Reflectivity).unit == "dBZ");
    assert(productDescriptor(ProductKind::CorrelationCoefficient).maximum == 1.05);
    assert(productDescriptor(ProductKind::EchoTop).unit == "kft MSL");
    assert(productDescriptor(ProductKind::VerticallyIntegratedLiquid).unit == "kg/m2");
    assert(productDescriptor(ProductKind::CompositeReflectivity).unit == "dBZ");
    assert(productDescriptor(ProductKind::Cappi).unit == "dBZ");
    // KDP is the 11th product, appended after Cappi so no persisted row index
    // moves, and unbound to a digit key (ODIM-only moment, no NEXRAD block).
    const auto& kdp = productDescriptor(ProductKind::SpecificDifferentialPhase);
    assert(kdp.shortName == "KDP");
    assert(kdp.label == "Specific differential phase");
    assert(kdp.unit == "deg/km");
    assert(kdp.minimum == -10.0);
    assert(kdp.maximum == 20.0);
    assert(isDerivedProduct(ProductKind::EchoTop));
    assert(isDerivedProduct(ProductKind::VerticallyIntegratedLiquid));
    assert(isDerivedProduct(ProductKind::CompositeReflectivity));
    assert(isDerivedProduct(ProductKind::Cappi));
    assert(!isDerivedProduct(ProductKind::Reflectivity));
    assert(!isDerivedProduct(ProductKind::SpecificDifferentialPhase));
}

void testDerivedProducts() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 2, 5.0F, 10.0));

    const auto summary = appendDerivedProducts(chunk, 370.0);
    assert(summary.sourceTiltCount == 2);
    assert(summary.outputRayCount == 1);
    assert(summary.echoTopGateCount > 0);
    assert(summary.vilGateCount > 0);

    const auto echoIndex = static_cast<std::size_t>(ProductKind::EchoTop);
    const auto vilIndex = static_cast<std::size_t>(ProductKind::VerticallyIntegratedLiquid);
    const auto& output = chunk.rays.front();
    assert(output.has(ProductKind::EchoTop));
    assert(output.has(ProductKind::VerticallyIntegratedLiquid));
    assert(!chunk.rays.back().has(ProductKind::EchoTop));

    constexpr std::size_t gate = 10;
    const auto echoTopKft = nativeValue(output.fields.at(echoIndex).at(gate),
                                        output.scaleByProduct.at(echoIndex),
                                        output.offsetByProduct.at(echoIndex));
    const auto vil = nativeValue(output.fields.at(vilIndex).at(gate),
                                 output.scaleByProduct.at(vilIndex),
                                 output.offsetByProduct.at(vilIndex));
    assert(echoTopKft.has_value());
    assert(vil.has_value());

    const auto groundRange = standardBeamGeometry(10000.0, 0.5).surfaceDistanceMeters;
    const auto lowSlant = slantRangeForSurfaceDistance(groundRange, 0.5);
    const auto highSlant = slantRangeForSurfaceDistance(groundRange, 5.0);
    const auto lowHeight = standardBeamGeometry(lowSlant, 0.5).heightAboveRadarMeters + 370.0;
    const auto highHeight = standardBeamGeometry(highSlant, 5.0).heightAboveRadarMeters + 370.0;
    const auto expectedEchoTopKft = (lowHeight + 0.6 * (highHeight - lowHeight)) / 304.8;
    assert(std::abs(*echoTopKft - expectedEchoTopKft) < 0.11);
    const auto averageLinearReflectivity = 0.5 * (std::pow(10.0, 3.0) + std::pow(10.0, 1.0));
    const auto expectedVil = 3.44e-6 * std::pow(averageLinearReflectivity, 4.0 / 7.0) *
                             (highHeight - lowHeight);
    assert(std::abs(*vil - expectedVil) < 0.11);
}

void testDerivedEchoTopLowerBoundWithMissingUpperData() {
    DecodedChunk chunk;
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    auto upper = syntheticDerivedRay(90.0F, 2, 5.0F, 10.0);
    upper.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity)).assign(32, 0);
    chunk.rays.push_back(std::move(upper));

    const auto summary = appendDerivedProducts(chunk, 370.0);
    const auto echoIndex = static_cast<std::size_t>(ProductKind::EchoTop);
    const auto vilIndex = static_cast<std::size_t>(ProductKind::VerticallyIntegratedLiquid);
    assert(summary.echoTopLowerBoundGateCount > 0);
    assert(chunk.rays.front().fields.at(echoIndex).at(10) > 1);
    assert(chunk.rays.front().fields.at(vilIndex).at(10) == 0);
}

void testDerivedProductsRequireVolumeDepth() {
    DecodedChunk chunk;
    chunk.rays.push_back(syntheticDerivedRay(45.0F, 1, 0.5F, 40.0));
    const auto summary = appendDerivedProducts(chunk, 100.0);
    assert(summary.sourceTiltCount == 1);
    assert(summary.outputRayCount == 0);
    assert(!chunk.rays.front().has(ProductKind::EchoTop));
    assert(!chunk.rays.front().has(ProductKind::VerticallyIntegratedLiquid));
    assert(!chunk.rays.front().has(ProductKind::CompositeReflectivity));
    assert(!chunk.rays.front().has(ProductKind::Cappi));
}

void testCrefIsColumnMax() {
    // Low tilt hot (30), high tilt weak (10): CREF reads the low tilt.
    DecodedChunk chunk;
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 2, 5.0F, 10.0));
    const auto summary = appendDerivedProducts(chunk, 370.0);
    assert(summary.crefGateCount > 0);
    const auto crefIndex = static_cast<std::size_t>(ProductKind::CompositeReflectivity);
    const auto& field = chunk.rays.front().fields.at(crefIndex);
    assert(!field.empty());
    const auto value = nativeValue(field.at(10), 2.0F, 66.0F);
    assert(value && std::abs(*value - 30.0) < 0.6);
    // Flip the profile: CREF follows the hot tilt aloft.
    DecodedChunk flipped;
    flipped.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 10.0));
    flipped.rays.push_back(syntheticDerivedRay(90.0F, 2, 5.0F, 45.0));
    appendDerivedProducts(flipped, 370.0);
    const auto flippedValue =
        nativeValue(flipped.rays.front().fields.at(crefIndex).at(10), 2.0F, 66.0F);
    assert(flippedValue && std::abs(*flippedValue - 45.0) < 0.6);
}

void testCappiInterpolatesAndClamps() {
    // Gate 10 sits near 10 km slant: ~0.46 km MSL on the 0.5-deg tilt,
    // ~1.25 km MSL on the 5-deg tilt (radar at 370 m).
    DecodedChunk chunk;
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 2, 5.0F, 10.0));
    const auto cappiIndex = static_cast<std::size_t>(ProductKind::Cappi);
    const auto read = [&chunk, cappiIndex](double heightM) {
        appendDerivedProducts(chunk, 370.0, heightM);
        return nativeValue(chunk.rays.front().fields.at(cappiIndex).at(10), 2.0F, 66.0F);
    };
    // Between the beams: interpolation, strictly inside (10, 30).
    const auto mid = read(800.0);
    assert(mid && *mid > 10.0 && *mid < 30.0);
    // Below the lowest sample: clamped to the lowest tilt.
    const auto low = read(100.0);
    assert(low && std::abs(*low - 30.0) < 0.6);
    // Above the scan top: missing, never invented.
    appendDerivedProducts(chunk, 370.0, 20000.0);
    assert(chunk.rays.front().fields.at(cappiIndex).at(10) <= 1);
}

void testDerivedSupportGate() {
    // Empty and single-tilt volumes must skip the background derive copy.
    {
        DecodedChunk empty;
        assert(!chunkSupportsDerivedProducts(empty));
        DecodedChunk single;
        single.rays.push_back(syntheticDerivedRay(45.0F, 1, 0.5F, 40.0));
        assert(!chunkSupportsDerivedProducts(single));
    }
    // Two tilts qualify, even when other rays carry no reflectivity.
    {
        DecodedChunk chunk;
        chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
        DecodedRay bare;
        bare.elevationNumber = 2;
        chunk.rays.push_back(bare);
        assert(!chunkSupportsDerivedProducts(chunk));
        chunk.rays.back() = syntheticDerivedRay(90.0F, 2, 5.0F, 10.0);
        assert(chunkSupportsDerivedProducts(chunk));
    }
}

void testZrRateRelation() {
    // Marshall-Palmer Z = 300 R^1.4: R(30) = 2.363 mm/h, R(40) = 12.240 mm/h.
    const auto at30 = zrRateMillimetersPerHour(30.0);
    const auto at40 = zrRateMillimetersPerHour(40.0);
    assert(at30 && std::abs(*at30 - 2.363115) < 1e-4);
    assert(at40 && std::abs(*at40 - 12.239693) < 1e-4);
    // 10 dB is a factor 5.18 in rate for b = 1.4, not the 10 of a linear Z-R.
    assert(std::abs(*at40 / *at30 - 5.179) < 1e-3);
    // Convective variant is wetter for the same Z.
    const auto convective = zrRateMillimetersPerHour(40.0, 300.0, 1.5);
    assert(convective && *convective < *at40);
    assert(!zrRateMillimetersPerHour(std::numeric_limits<double>::quiet_NaN()));
    assert(!zrRateMillimetersPerHour(30.0, 0.0, 1.4));
    assert(!zrRateMillimetersPerHour(30.0, 300.0, 0.0));
}

void testRainfallAccumulationClosedForm() {
    // Four volumes 5 min apart, uniform 40 dBZ, echo to 30 deg. Three credited
    // intervals of 300 s: 3 * 12.2397 mm/h * (300/3600) h = 3.06 mm.
    const auto chunk = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.summary.sampleCount == 4);
    assert(grid.summary.rejectedSampleCount == 0);
    assert(grid.summary.intervalCount == 3);
    assert(std::abs(grid.summary.coveredSeconds - 900.0) < 1e-6);
    assert(std::abs(grid.summary.windowSeconds - 900.0) < 1e-6);
    assert(grid.rays.size() == 1);
    assert(grid.rays.front().gates.size() == 16);
    assert(grid.summary.depthGateCount == 16);
    // 3 * 12.239693 * 300/360 = 30.599 tenths -> 31.
    for (const auto& gate : grid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 31);
    }
    assert(std::abs(grid.summary.maximumMillimeters - 3.1) < 1e-9);
    assert(std::abs(grid.summary.meanMillimeters - 3.1) < 1e-9);
    assert(grid.summary.haveMaximum);
    assert(grid.summary.maximumGateIndex >= 0);
    assert(grid.summary.quality == RainfallQuality::Good);
    // Ordering is internal: the same samples reversed must give the same total.
    const std::vector<RainfallSample> reversed{samples.rbegin(), samples.rend()};
    const auto same = accumulateRainfall(reversed, 370.0);
    assert(same.rays.front().gates.front().depthTenthsMillimeters == 31);
}

void testRainfallClutterGuard() {
    // 45 dBZ on the lowest tilt with nothing above it: ground clutter or AP.
    // The volume did look above 3 km, so "no echo up there" is a measurement.
    DecodedChunk clutter;
    clutter.radarId = "KTLX";
    clutter.rays.push_back(syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 16, 45.0));
    clutter.rays.push_back(syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60, 0.0, false));
    const std::vector<RainfallSample> clutterSamples{
        {&clutter, 0.0}, {&clutter, 300.0}, {&clutter, 600.0}, {&clutter, 900.0}};
    const auto guarded = accumulateRainfall(clutterSamples, 370.0);
    assert(guarded.summary.valid);
    for (const auto& gate : guarded.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 0);
        assert((gate.flags & RainfallGateClutterSuspect) != 0);
        assert((gate.flags & RainfallGateNonMeteorological) == 0);
    }
    assert(guarded.summary.clutterSuspectGateCount == 16);
    assert(guarded.summary.depthGateCount == 0);
    // Excluding every candidate gate is not a usable total.
    assert(guarded.summary.quality == RainfallQuality::Poor);

    // Same reflectivity with a real column above it: keep the rain.
    const auto storm = rainVolume("KTLX", 45.0);
    const std::vector<RainfallSample> stormSamples{
        {&storm, 0.0}, {&storm, 300.0}, {&storm, 600.0}, {&storm, 900.0}};
    const auto kept = accumulateRainfall(stormSamples, 370.0);
    assert(kept.summary.clutterSuspectGateCount == 0);
    // R(45) * 3 * 300 s = 69.6 tenths.
    assert(kept.rays.front().gates.front().depthTenthsMillimeters == 70);
    assert(kept.summary.quality == RainfallQuality::Good);

    // Single-tilt volume: the vertical guard cannot run. The depth survives but
    // the gate says so and the product cannot claim Good.
    DecodedChunk blind;
    blind.radarId = "KTLX";
    blind.rays.push_back(syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 16, 45.0));
    const std::vector<RainfallSample> blindSamples{
        {&blind, 0.0}, {&blind, 300.0}, {&blind, 600.0}, {&blind, 900.0}};
    const auto unchecked = accumulateRainfall(blindSamples, 370.0);
    assert(unchecked.summary.noVerticalCheckGateCount == 16);
    assert(unchecked.summary.clutterSuspectGateCount == 0);
    assert(unchecked.rays.front().gates.front().depthTenthsMillimeters == 70);
    assert(unchecked.summary.quality == RainfallQuality::Marginal);
}

void testRainfallDualPolVeto() {
    // 24 gates over ground 10-33 km, CC 0.98 everywhere except gate 3 (0.55).
    DecodedChunk mixed = rainVolume("KTLX", 45.0, 24);
    attachRainCorrelation(mixed.rays.front(), 0.98);
    mixed.rays.front()
        .fields.at(static_cast<std::size_t>(ProductKind::CorrelationCoefficient))
        .at(3) = static_cast<std::uint16_t>(55);
    const std::vector<RainfallSample> samples{
        {&mixed, 0.0}, {&mixed, 300.0}, {&mixed, 600.0}, {&mixed, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.summary.nonMeteorologicalGateCount == 1);
    assert(grid.rays.front().gates.at(3).depthTenthsMillimeters == 0);
    assert((grid.rays.front().gates.at(3).flags & RainfallGateNonMeteorological) != 0);
    assert(grid.rays.front().gates.at(2).depthTenthsMillimeters == 70);
    assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 70);
    // One exclusion in 24 candidates is 4.2%: below the Poor threshold.
    assert(grid.summary.quality == RainfallQuality::Good);
}

void testRainfallBeamHeightGuard() {
    // 1-230 km on the lowest tilt, 30 dBZ everywhere. Gates whose beam climbs
    // above 4 km cannot be rain; between 2 and 4 km the depth counts but the
    // gate is flagged, because a 4 km beam is not a surface rain gauge.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticRainRay(45.0F, 1, 0.5F, 1000, 1000, 230, 30.0));
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.rays.size() == 1);
    const auto& gates = grid.rays.front().gates;
    assert(gates.size() == 230);
    std::size_t contributing = 0;
    std::size_t flagged = 0;
    for (std::size_t gate = 0; gate < gates.size(); ++gate) {
        const auto slant = gateCenterSlantRange(1000, 1000, gate);
        const auto heightMsl =
            standardBeamGeometry(slant, 0.5).heightAboveRadarMeters + 370.0;
        const bool contributes = heightMsl <= 4000.0;
        const bool flagExpected = heightMsl > 2000.0;
        if (contributes) ++contributing;
        if (flagExpected) ++flagged;
        assert((gates[gate].depthTenthsMillimeters > 0) == contributes);
        assert(((gates[gate].flags & RainfallGateBeamHigh) != 0) == flagExpected);
        assert((gates[gate].flags & RainfallGateRangeLimited) == 0);
        if (contributes) {
            // R(30) * 3 * 300 s = 5.9 tenths.
            assert(gates[gate].depthTenthsMillimeters == 6);
        }
    }
    assert(contributing > 100);
    assert(flagged > 0);
    assert(grid.summary.depthGateCount == contributing);
    assert(grid.summary.beamHighGateCount == flagged);
    // The far edge of a 230 km ray is above 4 km: no depth, flagged.
    assert(gates.back().depthTenthsMillimeters == 0);
    assert((gates.back().flags & RainfallGateBeamHigh) != 0);
}

void testRainfallGapClamping() {
    // Two volumes 20 min apart: volumes are missing in between. Crediting the
    // whole gap at the older rate would double the depth.
    const auto chunk = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> samples{{&chunk, 0.0}, {&chunk, 1200.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(std::abs(grid.summary.windowSeconds - 1200.0) < 1e-6);
    assert(std::abs(grid.summary.coveredSeconds - 600.0) < 1e-6);
    assert(grid.summary.gapClampedIntervalCount == 1);
    assert(grid.summary.quality == RainfallQuality::Marginal);
    // R(40) * 600 s = 20.4 tenths, not the 40.8 an unclamped gap would invent.
    assert(grid.rays.front().gates.front().depthTenthsMillimeters == 20);
    assert((grid.rays.front().gates.front().flags & RainfallGateGapClamped) != 0);
    assert(grid.summary.gapClampedGateCount == 16);

    // A closing clock only helps inside the same cap: 600 s clamped plus a
    // real 300 s trailing interval = 900 s credited, 30.6 tenths.
    const auto trailing = accumulateRainfall(samples, 370.0, 1500.0);
    assert(trailing.summary.gapClampedIntervalCount == 1);
    assert(std::abs(trailing.summary.coveredSeconds - 900.0) < 1e-6);
    assert(trailing.rays.front().gates.front().depthTenthsMillimeters == 31);
}

void testRainfallGeometryRemap() {
    // Source volumes use 500 m gates, the newest uses 1000 m: the accumulation
    // must follow ground range, not gate index, and the newest volume owns the
    // output grid.
    DecodedChunk fine;
    fine.radarId = "KTLX";
    fine.rays.push_back(syntheticRainRay(90.0F, 1, 0.5F, 10000, 500, 31, 40.0));
    fine.rays.push_back(syntheticRainRay(90.0F, 2, 30.0F, 10000, 500, 120, 40.0));
    const auto coarse = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> samples{
        {&fine, 0.0}, {&fine, 300.0}, {&fine, 600.0}, {&coarse, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.firstGateMeters == 10000);
    assert(grid.gateSpacingMeters == 1000);
    assert(grid.rays.front().gates.size() == 16);
    assert(grid.summary.depthGateCount == 16);
    assert(grid.summary.incompleteGateCount == 0);
    for (const auto& gate : grid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 31);
        assert((gate.flags & RainfallGateIncomplete) == 0);
    }
}

void testRainfallIncompleteCoverage() {
    // The middle volume's lowest tilt stops at 17 km: the far gates lose one
    // interval and must say so instead of quietly reading as a full total.
    DecodedChunk truncated;
    truncated.radarId = "KTLX";
    truncated.rays.push_back(syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 8, 40.0));
    truncated.rays.push_back(syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60, 40.0));
    const auto full = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> samples{
        {&full, 0.0}, {&truncated, 300.0}, {&full, 600.0}, {&full, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.summary.incompleteGateCount == 8);
    assert(grid.rays.front().gates.at(0).depthTenthsMillimeters == 31);
    assert(grid.rays.front().gates.at(15).depthTenthsMillimeters == 20);
    assert((grid.rays.front().gates.at(15).flags & RainfallGateIncomplete) != 0);
    assert(grid.summary.quality == RainfallQuality::Marginal);
}

void testRainfallSentinelConvention() {
    // qa file, touched deliberately (card t_965bd7e5, science): the
    // accumulator now consumes DecodedChunk::momentEncoding. Same 16-gate
    // 40 dBZ volume as the closed-form case above; only gate 5 carries a
    // sentinel code. NEXRAD Message 31 packs 0 = below threshold and
    // 1 = range folded / missing; ODIM packs 0 = missing and 1 = below
    // threshold. A missing gate is a coverage gap and must be flagged; a
    // below-threshold gate was measured and stayed dry; a chunk that records no
    // convention (legacy spill file) cannot claim either.
    const auto volumeWithSentinel = [](const std::uint16_t sentinelCode,
                                       const MomentEncoding encoding) {
        auto chunk = rainVolume("KTLX", 40.0);
        chunk.momentEncoding = encoding;
        chunk.rays.front()
            .fields.at(static_cast<std::size_t>(ProductKind::Reflectivity))
            .at(5) = sentinelCode;
        return chunk;
    };
    constexpr auto nexrad = MomentEncoding::NexradMessage31;
    constexpr auto odim = MomentEncoding::Odim;
    constexpr auto unknown = MomentEncoding::Unknown;

    {
        // Gate 5 is range folded / missing in the older volume (NEXRAD code 1)
        // and below threshold in the newest (code 0). Both credit zero depth;
        // only the missing one is a coverage gap. Gate 4 was measured in both:
        // one 300 s interval at R(40) = 12.2397 mm/h = 1.02 mm -> 10 tenths.
        const auto missing = volumeWithSentinel(1, nexrad);
        const auto dry = volumeWithSentinel(0, nexrad);
        const std::vector<RainfallSample> samples{{&missing, 0.0}, {&dry, 300.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.summary.valid);
        assert(grid.summary.incompleteGateCount == 1);
        assert(grid.rays.front().gates.at(5).depthTenthsMillimeters == 0);
        assert((grid.rays.front().gates.at(5).flags & RainfallGateIncomplete) != 0);
        assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 10);
        assert((grid.rays.front().gates.at(4).flags & RainfallGateIncomplete) == 0);
    }
    {
        // The same gate below threshold in every volume: measured, no echo. Zero
        // depth and no coverage claim. Four volumes keep the volume-count rule
        // out of the way, so quality is Good and only a dry gate can be the
        // reason. Three intervals at R(40) -> 30.599 tenths -> 31 elsewhere.
        const auto dry = volumeWithSentinel(0, nexrad);
        const std::vector<RainfallSample> samples{
            {&dry, 0.0}, {&dry, 300.0}, {&dry, 600.0}, {&dry, 900.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.summary.valid);
        assert(grid.summary.incompleteGateCount == 0);
        assert(grid.rays.front().gates.at(5).depthTenthsMillimeters == 0);
        assert((grid.rays.front().gates.at(5).flags & RainfallGateIncomplete) == 0);
        assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 31);
        assert(grid.summary.quality == RainfallQuality::Good);
    }
    {
        // ODIM swaps the codes: 0 is the missing gate, 1 is below threshold. If
        // the accumulator ignored the recorded convention the two cases would
        // come out the other way round. Encoding only decides the sentinel here;
        // scale/offset stay per ray.
        const auto odimMissing = volumeWithSentinel(0, odim);
        const auto odimDry = volumeWithSentinel(1, odim);
        const std::vector<RainfallSample> samples{
            {&odimMissing, 0.0}, {&odimDry, 300.0}, {&odimDry, 600.0}, {&odimDry, 900.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.summary.valid);
        assert(grid.summary.incompleteGateCount == 1);
        assert(grid.rays.front().gates.at(5).depthTenthsMillimeters == 0);
        assert((grid.rays.front().gates.at(5).flags & RainfallGateIncomplete) != 0);
        assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 31);
        assert(grid.summary.quality == RainfallQuality::Marginal);
    }
    {
        // A chunk with no recorded convention (legacy spill file) cannot tell
        // the codes apart: keep the old reading, zero depth and no claim.
        const auto legacy = volumeWithSentinel(1, unknown);
        const std::vector<RainfallSample> samples{
            {&legacy, 0.0}, {&legacy, 300.0}, {&legacy, 600.0}, {&legacy, 900.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.summary.valid);
        assert(grid.summary.incompleteGateCount == 0);
        assert(grid.rays.front().gates.at(5).depthTenthsMillimeters == 0);
        assert((grid.rays.front().gates.at(5).flags & RainfallGateIncomplete) == 0);
        assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 31);
        assert(grid.summary.quality == RainfallQuality::Good);
    }
}

void testRainfallInvalidWindows() {
    {
        const auto grid = accumulateRainfall({}, 370.0);
        assert(!grid.summary.valid);
        assert(grid.summary.quality == RainfallQuality::Invalid);
        assert(grid.rays.empty());
    }
    {
        const auto chunk = rainVolume("KTLX", 40.0);
        const std::vector<RainfallSample> samples{{&chunk, 0.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(!grid.summary.valid);
        assert(grid.summary.sampleCount == 1);
        assert(grid.rays.empty());
    }
    {
        // Duplicate and null samples leave no interval at all.
        const auto chunk = rainVolume("KTLX", 40.0);
        const std::vector<RainfallSample> samples{
            {&chunk, 500.0}, {&chunk, 500.0}, {nullptr, 600.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(!grid.summary.valid);
        assert(grid.summary.sampleCount == 1);
        assert(grid.summary.rejectedSampleCount == 2);
    }
    {
        // Rain below the 5 dBZ floor is measured, not missing: zero depth and
        // no Incomplete flag.
        const auto chunk = rainVolume("KTLX", 3.0);
        const std::vector<RainfallSample> samples{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.summary.valid);
        assert(grid.summary.depthGateCount == 0);
        assert(grid.summary.incompleteGateCount == 0);
        assert(std::abs(grid.summary.maximumMillimeters) < 1e-9);
        assert(grid.summary.quality == RainfallQuality::Good);
    }
    {
        // Code 1 is "missing" in one format and "below threshold" in the other,
        // and the chunk does not say which. It must never become invented rain,
        // and it must not be claimed as a coverage gap at that gate either.
        auto chunk = rainVolume("KTLX", 40.0);
        chunk.rays.front()
            .fields.at(static_cast<std::size_t>(ProductKind::Reflectivity))
            .at(5) = 1;
        const std::vector<RainfallSample> samples{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
        const auto grid = accumulateRainfall(samples, 370.0);
        assert(grid.rays.front().gates.at(5).depthTenthsMillimeters == 0);
        assert((grid.rays.front().gates.at(5).flags & RainfallGateIncomplete) == 0);
        assert(grid.rays.front().gates.at(4).depthTenthsMillimeters == 31);
        assert(grid.summary.incompleteGateCount == 0);
    }
    {
        // A relation or interval cap that cannot produce a number fails closed
        // instead of emitting zeros that look like "no rain".
        const auto chunk = rainVolume("KTLX", 40.0);
        const std::vector<RainfallSample> samples{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
        RainfallConfig broken;
        broken.zrA = 0.0;
        const auto grid = accumulateRainfall(samples, 370.0,
                                             std::numeric_limits<double>::quiet_NaN(), broken);
        assert(!grid.summary.valid);
        assert(grid.summary.quality == RainfallQuality::Invalid);
        assert(grid.rays.empty());
    }
}

void testRainfallPartialReferenceRays() {
    // Rays inside one reference tilt need not share a gate count. The map for
    // each ray must follow that ray's own length; a short first ray must not
    // truncate the long one.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 10, 40.0));
    chunk.rays.push_back(syntheticRainRay(91.0F, 1, 0.5F, 10000, 1000, 16, 40.0));
    chunk.rays.push_back(syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60, 40.0));
    chunk.rays.push_back(syntheticRainRay(91.0F, 2, 30.0F, 10000, 1000, 60, 40.0));
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    const auto grid = accumulateRainfall(samples, 370.0);
    assert(grid.summary.valid);
    assert(grid.rays.size() == 2);
    assert(grid.rays.at(0).gates.size() == 10);
    assert(grid.rays.at(1).gates.size() == 16);
    for (const auto& ray : grid.rays) {
        for (const auto& gate : ray.gates) {
            assert(gate.depthTenthsMillimeters == 31);
            assert((gate.flags & RainfallGateIncomplete) == 0);
        }
    }
    assert(grid.summary.depthGateCount == 26);
}

void testDualPolRateRelations() {
    // R(Z,ZDR) = 0.0142 * Z^0.770 * 10^(-0.167 ZDR), Z in mm^6/m^3.
    // 40 dBZ -> Z = 10000; 10000^0.770 = 1202.264; 10^-0.167 = 0.680769:
    // R = 0.0142 * 1202.264 * 0.680769 = 11.6222 mm/h.
    const auto at40 = zzdrRateMillimetersPerHour(40.0, 1.0);
    assert(at40 && std::abs(*at40 - 11.6222) < 1e-3);
    // At the same Z a larger drop (higher ZDR) gives a lower rate.
    const auto at43 = zzdrRateMillimetersPerHour(40.0, 3.0);
    assert(at43 && std::abs(*at43 - 5.38627) < 1e-3 && *at43 < *at40);
    // R(KDP) = 44 |KDP|^0.822 sign(KDP): KDP = 1 -> exactly 44 mm/h,
    // KDP = 2 -> 44 * 2^0.822 = 77.7856 mm/h.
    const auto kdp1 = kdpRateMillimetersPerHour(1.0);
    assert(kdp1 && std::abs(*kdp1 - 44.0) < 1e-12);
    const auto kdp2 = kdpRateMillimetersPerHour(2.0);
    assert(kdp2 && std::abs(*kdp2 - 77.7856) < 1e-3);
    const auto kdpNegative = kdpRateMillimetersPerHour(-2.0);
    assert(kdpNegative && std::abs(*kdpNegative + 77.7856) < 1e-3);
    // Unusable constants or inputs fail closed instead of inventing a rate.
    assert(!zzdrRateMillimetersPerHour(std::numeric_limits<double>::quiet_NaN(), 1.0));
    assert(!zzdrRateMillimetersPerHour(40.0, std::numeric_limits<double>::quiet_NaN()));
    assert(!zzdrRateMillimetersPerHour(40.0, 1.0, 0.0, 0.770, 1.67));
    assert(!zzdrRateMillimetersPerHour(40.0, 1.0, 0.0142, 0.0, 1.67));
    assert(!zzdrRateMillimetersPerHour(40.0, 1.0, 0.0142, 0.770, -1.0));
    assert(!kdpRateMillimetersPerHour(std::numeric_limits<double>::quiet_NaN()));
    assert(!kdpRateMillimetersPerHour(1.0, 0.0, 0.822));
    assert(!kdpRateMillimetersPerHour(1.0, 44.0, 0.0));
}

void testRainfallZdrAccumulationClosedForm() {
    // Uniform 40 dBZ and +1.0 dB ZDR: R = 11.6222 mm/h. Three 300 s intervals
    // credit 11.6222 * 0.25 h = 2.9056 mm -> 29 tenths per gate.
    auto chunk = rainVolume("KTLX", 40.0);
    chunk.momentEncoding = MomentEncoding::NexradMessage31;
    attachRainCorrelation(chunk.rays.front(), 0.98);
    attachRainDifferentialReflectivity(chunk.rays.front(), 1.0);
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    RainfallConfig config;
    config.relation = RainfallRelation::Zdr;
    const auto grid = accumulateRainfall(samples, 370.0,
                                         std::numeric_limits<double>::quiet_NaN(), config);
    assert(grid.summary.valid);
    assert(grid.summary.relationAvailable);
    assert(grid.summary.relationUnavailableReason.empty());
    assert(grid.summary.relation == RainfallRelation::Zdr);
    assert(grid.rays.size() == 1);
    assert(grid.rays.front().gates.size() == 16);
    for (const auto& gate : grid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 29);
        assert((gate.flags & RainfallGateIncomplete) == 0);
        assert((gate.flags & RainfallGateInputClamped) == 0);
        assert((gate.flags & RainfallGateRateCapped) == 0);
    }
    assert(std::abs(grid.summary.maximumMillimeters - 2.9) < 1e-9);
    assert(grid.summary.quality == RainfallQuality::Good);
    // The Z-R path on the same volume is untouched: 3.06 mm -> 31 tenths.
    const auto zr = accumulateRainfall(samples, 370.0);
    assert(zr.rays.front().gates.front().depthTenthsMillimeters == 31);
}

void testRainfallKdpAccumulationClosedForm() {
    // Reflectivity is guard-only for R(KDP); KDP = 1.0 deg/km -> 44 mm/h.
    // Three 300 s intervals: 44 * 0.25 h = 11.0 mm -> 110 tenths per gate.
    auto chunk = rainVolume("KTLX", 40.0);
    chunk.momentEncoding = MomentEncoding::Odim;
    attachRainSpecificDifferentialPhase(chunk.rays.front(), 1.0);
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    RainfallConfig config;
    config.relation = RainfallRelation::Kdp;
    const auto grid = accumulateRainfall(samples, 370.0,
                                         std::numeric_limits<double>::quiet_NaN(), config);
    assert(grid.summary.valid);
    assert(grid.summary.relationAvailable);
    assert(grid.summary.relation == RainfallRelation::Kdp);
    for (const auto& gate : grid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 110);
        assert((gate.flags & RainfallGateIncomplete) == 0);
        assert((gate.flags & RainfallGateInputClamped) == 0);
        assert((gate.flags & RainfallGateRateCapped) == 0);
    }
    assert(std::abs(grid.summary.maximumMillimeters - 11.0) < 1e-9);
    assert(grid.summary.quality == RainfallQuality::Good);

    // Below the noise floor and negative KDP are measured no-rain gates: zero
    // depth, no coverage gap, no clamp.
    const auto quietVolume = [](const double kdp) {
        auto quiet = rainVolume("KTLX", 40.0);
        quiet.momentEncoding = MomentEncoding::Odim;
        attachRainSpecificDifferentialPhase(quiet.rays.front(), kdp);
        return quiet;
    };
    for (const double kdp : {0.05, -1.0}) {
        const auto quiet = quietVolume(kdp);
        const std::vector<RainfallSample> quietSamples{
            {&quiet, 0.0}, {&quiet, 300.0}, {&quiet, 600.0}, {&quiet, 900.0}};
        const auto quietGrid = accumulateRainfall(
            quietSamples, 370.0, std::numeric_limits<double>::quiet_NaN(), config);
        assert(quietGrid.summary.valid);
        assert(quietGrid.summary.depthGateCount == 0);
        assert(quietGrid.summary.incompleteGateCount == 0);
        assert(quietGrid.summary.inputClampedGateCount == 0);
    }

    // Reflectivity's own sentinel under R(KDP). KDP is the rate input, so a
    // missing or unclassified Z keeps the KDP depth while the column guard is
    // blind; a measured dry Z still wins the veto. These are the rows the
    // validation record's guard table now states.
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto withReflectivityCode = [&](const MomentEncoding encoding,
                                          const std::uint16_t code) {
        auto chunk = quietVolume(1.0);  // KDP = 1.0 deg/km -> 110 tenths
        chunk.momentEncoding = encoding;
        chunk.rays.front().fields.at(reflectivityIndex).assign(16, code);
        return chunk;
    };
    const auto accumulateWith = [&](const DecodedChunk& chunk) {
        const std::vector<RainfallSample> window{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
        return accumulateRainfall(window, 370.0,
                                  std::numeric_limits<double>::quiet_NaN(), config);
    };
    {
        // Message 31: 1 = range folded (missing). The KDP rate survives, the
        // guard cannot run, and the gate is still a reflectivity gap.
        const auto missing = withReflectivityCode(MomentEncoding::NexradMessage31, 1);
        const auto grid = accumulateWith(missing);
        assert(grid.summary.valid);
        assert(grid.summary.depthGateCount == 16);
        assert(grid.summary.noVerticalCheckGateCount == 16);
        assert(grid.summary.incompleteGateCount == 16);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == 110);
            assert((gate.flags & RainfallGateNoVerticalCheck) != 0);
            assert((gate.flags & RainfallGateIncomplete) != 0);
        }
        assert(grid.summary.quality == RainfallQuality::Marginal);
    }
    {
        // A legacy chunk records no convention: same depth and guard flag, but
        // the missing/absent distinction cannot be claimed.
        const auto legacy = withReflectivityCode(MomentEncoding::Unknown, 1);
        const auto grid = accumulateWith(legacy);
        assert(grid.summary.valid);
        assert(grid.summary.depthGateCount == 16);
        assert(grid.summary.noVerticalCheckGateCount == 16);
        assert(grid.summary.incompleteGateCount == 0);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == 110);
            assert((gate.flags & RainfallGateNoVerticalCheck) != 0);
            assert((gate.flags & RainfallGateIncomplete) == 0);
        }
    }
    {
        // Message 31: 0 = below threshold. A measured dry gate, so KDP cannot
        // mint rain there: zero depth, no flag.
        const auto dry = withReflectivityCode(MomentEncoding::NexradMessage31, 0);
        const auto grid = accumulateWith(dry);
        assert(grid.summary.valid);
        assert(grid.summary.depthGateCount == 0);
        assert(grid.summary.noVerticalCheckGateCount == 0);
        assert(grid.summary.incompleteGateCount == 0);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == 0);
            assert((gate.flags & RainfallGateNoVerticalCheck) == 0);
            assert((gate.flags & RainfallGateIncomplete) == 0);
        }
    }
}

void testRainfallDualPolClampFlags() {
    // The 150 mm/h rate ceiling is not KDP-only. At the 53 dBZ Z cap,
    // Z^0.770 = 12050, so R(Z,ZDR) = 0.0142 * 12050 * 10^(-0.167 ZDR):
    // 171.1 mm/h at ZDR 0 dB and 251.4 mm/h at the -1 dB ZDR clamp. A hail
    // core with near-neutral ZDR therefore hits RateCapped, and that ceiling —
    // not the 53 dBZ cap — is what bounds it.
    const auto configFor = [](const RainfallRelation relation) {
        RainfallConfig config;
        config.relation = relation;
        return config;
    };
    const auto fourSamples = [](const DecodedChunk& chunk) {
        return std::vector<RainfallSample>{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    };
    const auto accumulate = [&](const DecodedChunk& chunk, const RainfallRelation relation) {
        return accumulateRainfall(fourSamples(chunk), 370.0,
                                  std::numeric_limits<double>::quiet_NaN(),
                                  configFor(relation));
    };

    // 55 dBZ + ZDR 0 dB: Z capped to 53 -> 171.1 mm/h -> ceiling 150 mm/h ->
    // 150 * 0.25 h = 37.5 mm = 375 tenths per gate.
    auto hail = rainVolume("KTLX", 55.0);
    hail.momentEncoding = MomentEncoding::NexradMessage31;
    attachRainCorrelation(hail.rays.front(), 0.98);
    attachRainDifferentialReflectivity(hail.rays.front(), 0.0);
    const auto hailGrid = accumulate(hail, RainfallRelation::Zdr);
    assert(hailGrid.summary.valid);
    assert(hailGrid.summary.relationAvailable);
    assert(hailGrid.summary.hailCappedGateCount == 16);
    assert(hailGrid.summary.rateCappedGateCount == 16);
    assert(hailGrid.summary.inputClampedGateCount == 0);
    for (const auto& gate : hailGrid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 375);
        assert((gate.flags & RainfallGateHailCapped) != 0);
        assert((gate.flags & RainfallGateRateCapped) != 0);
        assert((gate.flags & RainfallGateInputClamped) == 0);
    }
    assert(std::abs(hailGrid.summary.maximumMillimeters - 37.5) < 1e-9);

    // 40 dBZ + ZDR -5 dB: clamped to the -1 dB edge -> 25.0777 mm/h ->
    // 25.0777 * 0.25 h = 6.2694 mm = 63 tenths per gate. Below the ceiling.
    auto subRangeZdr = rainVolume("KTLX", 40.0);
    subRangeZdr.momentEncoding = MomentEncoding::NexradMessage31;
    attachRainCorrelation(subRangeZdr.rays.front(), 0.98);
    attachRainDifferentialReflectivity(subRangeZdr.rays.front(), -5.0);
    const auto subRangeGrid = accumulate(subRangeZdr, RainfallRelation::Zdr);
    assert(subRangeGrid.summary.valid);
    assert(subRangeGrid.summary.inputClampedGateCount == 16);
    assert(subRangeGrid.summary.rateCappedGateCount == 0);
    for (const auto& gate : subRangeGrid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 63);
        assert((gate.flags & RainfallGateInputClamped) != 0);
        assert((gate.flags & RainfallGateRateCapped) == 0);
    }

    // 40 dBZ + KDP 25 deg/km: magnitude clamped to 20 -> 44 * 20^0.822 =
    // 516.3 mm/h -> ceiling 150 mm/h -> 375 tenths per gate, clamped and capped.
    auto kdpSpike = rainVolume("KTLX", 40.0);
    kdpSpike.momentEncoding = MomentEncoding::Odim;
    attachRainSpecificDifferentialPhase(kdpSpike.rays.front(), 25.0);
    const auto spikeGrid = accumulate(kdpSpike, RainfallRelation::Kdp);
    assert(spikeGrid.summary.valid);
    assert(spikeGrid.summary.relationAvailable);
    assert(spikeGrid.summary.inputClampedGateCount == 16);
    assert(spikeGrid.summary.rateCappedGateCount == 16);
    for (const auto& gate : spikeGrid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 375);
        assert((gate.flags & RainfallGateInputClamped) != 0);
        assert((gate.flags & RainfallGateRateCapped) != 0);
    }
    assert(std::abs(spikeGrid.summary.maximumMillimeters - 37.5) < 1e-9);

    std::cout << "dual-pol clamps: R(Z,ZDR) hail ZDR=0dB depth="
              << hailGrid.rays.front().gates.front().depthTenthsMillimeters
              << " tenths hail_capped=" << hailGrid.summary.hailCappedGateCount
              << " rate_capped=" << hailGrid.summary.rateCappedGateCount
              << "; R(Z,ZDR) ZDR=-5dB depth="
              << subRangeGrid.rays.front().gates.front().depthTenthsMillimeters
              << " tenths input_clamped=" << subRangeGrid.summary.inputClampedGateCount
              << "; R(KDP) KDP=25deg/km depth="
              << spikeGrid.rays.front().gates.front().depthTenthsMillimeters
              << " tenths input_clamped=" << spikeGrid.summary.inputClampedGateCount
              << " rate_capped=" << spikeGrid.summary.rateCappedGateCount << "\n";
}

void testRainfallDualPolUnavailable() {
    // A single-pol chunk carries neither ZDR nor KDP. Both dual-pol relations
    // must report unavailability with the missing product named, and neither
    // may fall back to Z-R.
    const auto singlePol = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> samples{
        {&singlePol, 0.0}, {&singlePol, 300.0}, {&singlePol, 600.0}, {&singlePol, 900.0}};
    for (const auto relation : {RainfallRelation::Zdr, RainfallRelation::Kdp}) {
        RainfallConfig config;
        config.relation = relation;
        const auto grid = accumulateRainfall(samples, 370.0,
                                             std::numeric_limits<double>::quiet_NaN(), config);
        assert(!grid.summary.valid);
        assert(grid.summary.quality == RainfallQuality::Invalid);
        assert(!grid.summary.relationAvailable);
        assert(grid.summary.relation == relation);
        const std::string expected = relation == RainfallRelation::Zdr
                                         ? "Differential reflectivity"
                                         : "Specific differential phase";
        assert(grid.summary.relationUnavailableReason.find(expected) != std::string::npos);
        assert(grid.rays.empty());
        // The window itself was fine: the failure is the relation's input.
        assert(grid.summary.sampleCount == 4);
    }
    // Z-R is still available on that same volume.
    const auto zr = accumulateRainfall(samples, 370.0);
    assert(zr.summary.valid);
    assert(zr.summary.relationAvailable);
    assert(zr.summary.relation == RainfallRelation::MarshallPalmer);
    assert(zr.rays.front().gates.front().depthTenthsMillimeters == 31);

    // A moment that exists only on a higher tilt cannot produce the reference
    // grid's product: unavailable, not an all-Incomplete "valid" grid.
    RainfallConfig zdrConfig;
    zdrConfig.relation = RainfallRelation::Zdr;
    DecodedChunk higherTiltOnly;
    higherTiltOnly.radarId = "KTLX";
    higherTiltOnly.rays.push_back(
        syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 16, 40.0));
    auto upperTilt = syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60, 40.0);
    attachRainDifferentialReflectivity(upperTilt, 1.0);
    higherTiltOnly.rays.push_back(upperTilt);
    const std::vector<RainfallSample> higherSamples{
        {&higherTiltOnly, 0.0}, {&higherTiltOnly, 300.0},
        {&higherTiltOnly, 600.0}, {&higherTiltOnly, 900.0}};
    const auto higherGrid = accumulateRainfall(higherSamples, 370.0,
                                               std::numeric_limits<double>::quiet_NaN(),
                                               zdrConfig);
    assert(!higherGrid.summary.valid);
    assert(!higherGrid.summary.relationAvailable);
    assert(higherGrid.summary.relationUnavailableReason.find("lowest reflectivity tilt") !=
           std::string::npos);
    assert(higherGrid.rays.empty());

    // An older volume that lost ZDR is a coverage gap, never a Z-R substitute:
    // the newest volume carries ZDR, so the relation stays available and only
    // the 600-900 s interval is credited (2.9056 / 3 mm -> 10 tenths).
    auto withZdr = rainVolume("KTLX", 40.0);
    attachRainDifferentialReflectivity(withZdr.rays.front(), 1.0);
    const auto withoutZdr = rainVolume("KTLX", 40.0);
    const std::vector<RainfallSample> mixed{{&withoutZdr, 0.0}, {&withoutZdr, 300.0},
                                            {&withZdr, 600.0}, {&withZdr, 900.0}};
    const auto mixedGrid = accumulateRainfall(mixed, 370.0,
                                              std::numeric_limits<double>::quiet_NaN(),
                                              zdrConfig);
    assert(mixedGrid.summary.valid);
    assert(mixedGrid.summary.relationAvailable);
    assert(mixedGrid.summary.incompleteGateCount == 16);
    for (const auto& gate : mixedGrid.rays.front().gates) {
        assert(gate.depthTenthsMillimeters == 10);
        assert((gate.flags & RainfallGateIncomplete) != 0);
    }
    // 10 tenths, not the 31 a silent Z-R fallback would have produced.
    assert(mixedGrid.summary.quality == RainfallQuality::Marginal);
}

void testRainfallDualPolGuardParity() {
    // The AP/clutter guard, the gap clamp and the vertical-check accounting are
    // the same code for all three relations: same flags, same depth fate.
    const auto withDualPol = [](const bool echoAloft, const double reflectivityDbz,
                                const double zdrDb, const double kdp) {
        DecodedChunk chunk;
        chunk.radarId = "KTLX";
        chunk.momentEncoding = MomentEncoding::NexradMessage31;
        chunk.rays.push_back(
            syntheticRainRay(90.0F, 1, 0.5F, 10000, 1000, 16, reflectivityDbz));
        chunk.rays.push_back(
            syntheticRainRay(90.0F, 2, 30.0F, 10000, 1000, 60,
                             echoAloft ? reflectivityDbz : 0.0, echoAloft));
        attachRainCorrelation(chunk.rays.front(), 0.98);
        attachRainDifferentialReflectivity(chunk.rays.front(), zdrDb);
        attachRainSpecificDifferentialPhase(chunk.rays.front(), kdp);
        return chunk;
    };
    const auto configFor = [](const RainfallRelation relation) {
        RainfallConfig config;
        config.relation = relation;
        return config;
    };
    const auto fourSamples = [](const DecodedChunk& chunk) {
        return std::vector<RainfallSample>{
            {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};
    };

    // Strong low echo with no column above 3 km: clutter or AP. Every relation
    // must drop all 16 gates and say why.
    const auto clutter = withDualPol(false, 45.0, 0.0, 1.0);
    for (const auto relation : {RainfallRelation::MarshallPalmer, RainfallRelation::Zdr,
                                RainfallRelation::Kdp}) {
        const auto grid = accumulateRainfall(fourSamples(clutter), 370.0,
                                             std::numeric_limits<double>::quiet_NaN(),
                                             configFor(relation));
        assert(grid.summary.valid);
        assert(grid.summary.clutterSuspectGateCount == 16);
        assert(grid.summary.depthGateCount == 0);
        assert(grid.summary.quality == RainfallQuality::Poor);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == 0);
            assert((gate.flags & RainfallGateClutterSuspect) != 0);
        }
    }

    // Single-tilt volume: the column guard cannot run. Same NoVerticalCheck
    // accounting for all three, depth kept at each relation's own rate.
    const auto blind = withDualPol(false, 45.0, 0.0, 1.0);
    DecodedChunk singleTilt;
    singleTilt.radarId = "KTLX";
    singleTilt.momentEncoding = MomentEncoding::NexradMessage31;
    singleTilt.rays.push_back(blind.rays.front());
    // 45 dBZ, 0 dB ZDR: R = 41.4275 mm/h -> 103.57 tenths -> 104.
    const std::uint16_t expectedBlind[3] = {70, 104, 110};
    int index = 0;
    for (const auto relation : {RainfallRelation::MarshallPalmer, RainfallRelation::Zdr,
                                RainfallRelation::Kdp}) {
        const auto grid = accumulateRainfall(fourSamples(singleTilt), 370.0,
                                             std::numeric_limits<double>::quiet_NaN(),
                                             configFor(relation));
        assert(grid.summary.valid);
        assert(grid.summary.noVerticalCheckGateCount == 16);
        assert(grid.summary.clutterSuspectGateCount == 0);
        assert(grid.summary.quality == RainfallQuality::Marginal);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == expectedBlind[index]);
            assert((gate.flags & RainfallGateNoVerticalCheck) != 0);
        }
        ++index;
    }

    // A 20 min volume gap is credited as 600 s and flagged for every relation.
    // 45 dBZ + real column: Z-R 46 tenths (600 s), R(Z,ZDR) 69, R(KDP) 73.
    const auto storm = withDualPol(true, 45.0, 0.0, 1.0);
    const std::vector<RainfallSample> gapSamples{{&storm, 0.0}, {&storm, 1200.0}};
    const std::uint16_t expectedGap[3] = {46, 69, 73};
    index = 0;
    for (const auto relation : {RainfallRelation::MarshallPalmer, RainfallRelation::Zdr,
                                RainfallRelation::Kdp}) {
        const auto grid = accumulateRainfall(gapSamples, 370.0,
                                             std::numeric_limits<double>::quiet_NaN(),
                                             configFor(relation));
        assert(grid.summary.valid);
        assert(grid.summary.gapClampedIntervalCount == 1);
        assert(grid.summary.gapClampedGateCount == 16);
        for (const auto& gate : grid.rays.front().gates) {
            assert(gate.depthTenthsMillimeters == expectedGap[index]);
            assert((gate.flags & RainfallGateGapClamped) != 0);
        }
        ++index;
    }
}

void testDerivedProductsSupportNegativeFirstGate() {
    DecodedChunk chunk;
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 2, 5.0F, 10.0));
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    for (auto& ray : chunk.rays) {
        ray.firstGateByProduct.at(reflectivityIndex) = -375;
        ray.gateSpacingByProduct.at(reflectivityIndex) = 250;
    }
    const auto summary = appendDerivedProducts(chunk, 370.0);
    const auto echoIndex = static_cast<std::size_t>(ProductKind::EchoTop);
    const auto vilIndex = static_cast<std::size_t>(ProductKind::VerticallyIntegratedLiquid);
    assert(summary.echoTopGateCount > 0);
    assert(summary.vilGateCount > 0);
    assert(chunk.rays.front().fields.at(echoIndex).at(8) > 1);
    assert(chunk.rays.front().fields.at(vilIndex).at(8) > 1);
}
