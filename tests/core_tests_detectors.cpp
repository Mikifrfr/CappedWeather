#include "core_tests_harness.hpp"


void testVelocityProcessing() {
    DecodedRay ray;
    ray.azimuthDegrees = 0.0F;
    const auto index = static_cast<std::size_t>(ProductKind::Velocity);
    ray.fields.at(index) = {169, 89}; // +20 and -20 m/s with scale 2 / offset 129.
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 129.0F;
    DecodedChunk chunk{"KTLX", {ray}, 1};
    const auto native = processVelocity(chunk, {VelocityProcessingMode::Native, 25.0, 0.0, 0.0});
    assert(std::abs(native[0][0] - 20.0) < 0.01);
    assert(std::abs(native[0][1] + 20.0) < 0.01);
    const auto dealiased = processVelocity(chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0});
    assert(std::abs(dealiased[0][1] - 30.0) < 0.01);
    const auto stormRelative = processVelocity(
        chunk, {VelocityProcessingMode::StormRelative, 25.0, 0.0, 10.0});
    assert(std::abs(stormRelative[0][0] - 10.0) < 0.01);
}

void testZdrColumns() {
    // One compact column: 4 adjacent gates on four tilts (1, 3.5, 6.5 and
    // 10 deg). Every candidate sits inside a 3 km ball, and the intermediate
    // tilts keep each consecutive height gap below the 1 km continuity limit,
    // so seed-radius grouping yields exactly one column reaching past 3 km MSL.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticZdrRay(90.0F, 1, 1.0F, 2.5, 55.0, 15000, 4));
    chunk.rays.push_back(syntheticZdrRay(90.0F, 2, 3.5F, 2.5, 55.0, 15000, 4));
    chunk.rays.push_back(syntheticZdrRay(90.0F, 3, 6.5F, 2.5, 55.0, 15000, 4));
    chunk.rays.push_back(syntheticZdrRay(90.0F, 4, 10.0F, 2.5, 55.0, 15000, 4));
    const auto columns = detectZdrColumns(chunk, 35.0, -97.0, 300.0, {});
    assert(columns.size() == 1);
    assert(std::abs(columns.front().maxZdrDb - 2.5) < 0.05);
    assert(columns.front().topMslMeters > 3000.0);
    assert(columns.front().depthMeters > 1500.0);
    assert(columns.front().tiltCount == 4);
    assert(columns.front().maxReflectivityDbz > 50.0);
    // High ZDR in weak echo is not a column.
    {
        DecodedChunk weak = chunk;
        for (auto& ray : weak.rays) {
            auto& ref = ray.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity));
            std::fill(ref.begin(), ref.end(), static_cast<std::uint16_t>(66 + 20 * 2));
        }
        assert(detectZdrColumns(weak, 35.0, -97.0, 300.0, {}).empty());
    }
    // One tilt is never a column, however hot.
    {
        DecodedChunk single;
        single.radarId = "KTLX";
        single.rays.push_back(syntheticZdrRay(90.0F, 2, 5.0F, 3.0, 60.0));
        assert(detectZdrColumns(single, 35.0, -97.0, 300.0, {}).empty());
    }
    // Single-pol volumes (no ZDR moments, like OPERA today) yield nothing.
    {
        DecodedChunk singlePol;
        singlePol.radarId = "deneu";
        singlePol.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 55.0));
        assert(detectZdrColumns(singlePol, 50.0, 6.0, 100.0, {}).empty());
    }
    // Low-topped warmth stays out via the top guard.
    {
        ZdrColumnConfig low;
        low.minTopMslMeters = 20000.0;
        assert(detectZdrColumns(chunk, 35.0, -97.0, 300.0, low).empty());
    }
}

void testTbss() {
    // Three adjacent rays with core + 10 km spike: one detection.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticTbssRay(90.0F, 1, 0.5F));
    chunk.rays.push_back(syntheticTbssRay(91.0F, 1, 0.5F));
    chunk.rays.push_back(syntheticTbssRay(92.0F, 1, 0.5F));
    const auto detections = detectTbss(chunk, 35.0, -97.0, 300.0, {});
    assert(detections.size() == 1);
    assert(detections.front().rayCount == 3);
    assert(std::abs(detections.front().maxCoreDbz - 65.0) < 0.6);
    assert(std::abs(detections.front().spikeLengthKm - 9.0) < 0.6);
    // Sub-60 core is not TBSS territory.
    {
        DecodedChunk weak = chunk;
        for (auto& ray : weak.rays)
            for (std::size_t gate = 20; gate <= 24; ++gate)
                ray.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity)).at(gate) =
                    static_cast<std::uint16_t>(std::lround(55.0 * 2.0 + 66.0));
        assert(detectTbss(weak, 35.0, -97.0, 300.0, {}).empty());
    }
    // A 2 km flicker is speckle, not a spike.
    {
        DecodedChunk shortSpike;
        shortSpike.radarId = "KTLX";
        shortSpike.rays.push_back(syntheticTbssRay(90.0F, 1, 0.5F, 65.0, 2));
        shortSpike.rays.push_back(syntheticTbssRay(91.0F, 1, 0.5F, 65.0, 2));
        shortSpike.rays.push_back(syntheticTbssRay(92.0F, 1, 0.5F, 65.0, 2));
        assert(detectTbss(shortSpike, 35.0, -97.0, 300.0, {}).empty());
    }
    // One lonely ray never marks, however clean the spike.
    {
        DecodedChunk single;
        single.radarId = "KTLX";
        single.rays.push_back(syntheticTbssRay(90.0F, 1, 0.5F));
        assert(detectTbss(single, 35.0, -97.0, 300.0, {}).empty());
    }
    // A spike running to the last gate is unterminated edge, not TBSS.
    {
        DecodedChunk edge;
        edge.radarId = "KTLX";
        for (const float azimuth : {90.0F, 91.0F, 92.0F}) {
            auto ray = syntheticTbssRay(azimuth, 1, 0.5F, 65.0, 35);
            edge.rays.push_back(ray);
        }
        assert(detectTbss(edge, 35.0, -97.0, 300.0, {}).empty());
    }
    // Strong echo right behind the core is storm zone, not a veto: the run
    // behind it still roots at a storm edge with a 60+ core 2 gates uprange.
    // What fails is a run with no 60+ core linked (core too far uprange).
    {
        DecodedChunk farCore;
        farCore.radarId = "KTLX";
        const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
        for (const float azimuth : {90.0F, 91.0F, 92.0F}) {
            auto ray = syntheticTbssRay(azimuth, 1, 0.5F, 65.0, 10);
            auto& field = ray.fields.at(refIndex);
            for (std::size_t gate = 20; gate <= 24; ++gate)
                field.at(gate) = static_cast<std::uint16_t>(1);  // clear the near core
            for (std::size_t gate = 2; gate <= 4; ++gate)
                field.at(gate) =
                    static_cast<std::uint16_t>(std::lround(65.0 * 2.0 + 66.0));  // 21 km uprange
            field.at(24) = static_cast<std::uint16_t>(std::lround(35.0 * 2.0 + 66.0));  // root
            farCore.rays.push_back(ray);
        }
        assert(detectTbss(farCore, 35.0, -97.0, 300.0, {}).empty());
    }
    // A weak run with no storm root (clear air before it) is not a spike.
    {
        DecodedChunk noRoot;
        noRoot.radarId = "KTLX";
        const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
        for (const float azimuth : {90.0F, 91.0F, 92.0F}) {
            auto ray = syntheticTbssRay(azimuth, 1, 0.5F, 65.0, 10);
            ray.fields.at(refIndex).at(24) = static_cast<std::uint16_t>(1);  // clear-air root
            noRoot.rays.push_back(ray);
        }
        assert(detectTbss(noRoot, 35.0, -97.0, 300.0, {}).empty());
    }
    // Fade-out end: weak echo dissolving into clear air still anchors.
    {
        DecodedChunk fade;
        fade.radarId = "KTLX";
        const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
        for (const float azimuth : {90.0F, 91.0F, 92.0F}) {
            auto ray = syntheticTbssRay(azimuth, 1, 0.5F, 65.0, 12);
            fade.rays.push_back(ray);
        }
        const auto faded = detectTbss(fade, 35.0, -97.0, 300.0, {});
        assert(faded.size() == 1);
        assert(std::abs(faded.front().spikeLengthKm - 11.0) < 0.6);
    }
    // A broad sheet (10 adjacent rays, 9 degrees wide) is stratiform edge,
    // not a spike, however clean each ray reads.
    {
        DecodedChunk sheet;
        sheet.radarId = "KTLX";
        for (int step = 0; step < 10; ++step)
            sheet.rays.push_back(syntheticTbssRay(90.0F + step, 1, 0.5F, 65.0, 10));
        assert(detectTbss(sheet, 35.0, -97.0, 300.0, {}).empty());
    }
    // A run ending at strong echo hits another echo mass, not clear air.
    {
        DecodedChunk dirty;
        dirty.radarId = "KTLX";
        const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
        for (const float azimuth : {90.0F, 91.0F, 92.0F}) {
            auto ray = syntheticTbssRay(azimuth, 1, 0.5F, 65.0, 6);
            ray.fields.at(refIndex).at(31) =
                static_cast<std::uint16_t>(std::lround(40.0 * 2.0 + 66.0));
            dirty.rays.push_back(ray);
        }
        assert(detectTbss(dirty, 35.0, -97.0, 300.0, {}).empty());
    }
}

void testHailSwaths() {
    const auto trackAt = [](const int id, const double lat, const double lon) {
        StormTrack track;
        track.id = id;
        track.fixes.push_back({lat, lon, 55.0, 0.0, false, 1000.0});
        return track;
    };
    const auto coreAt = [](const double lat, const double lon, const int tier) {
        HailCore core;
        core.latitudeDeg = lat;
        core.longitudeDeg = lon;
        core.tier = tier;
        core.maxReflectivityDbz = 60.0;
        return core;
    };
    // Three volumes, one storm: fixes accumulate on the same swath.
    HailSwathTracker tracker;
    const std::vector<StormTrack> tracks = {trackAt(7, 35.0, -97.0)};
    tracker.update(tracks, {coreAt(35.01, -97.0, 1)}, 1000.0);
    tracker.update(tracks, {coreAt(35.02, -96.99, 2)}, 1300.0);
    tracker.update(tracks, {coreAt(35.0, -96.98, 1)}, 1600.0);
    assert(tracker.swaths().size() == 1);
    assert(tracker.swaths().front().trackId == 7);
    assert(tracker.swaths().front().fixes.size() == 3);
    assert(tracker.swaths().front().maxTier == 2);
    assert(hailSwathHull(tracker.swaths().front()).size() >= 3);
    // A distant core belongs to no storm.
    {
        HailSwathTracker far;
        far.update(tracks, {coreAt(36.0, -95.0, 3)}, 1000.0);
        assert(far.swaths().empty());
    }
    // Tier-0 and non-finite cores never seed fixes.
    {
        HailSwathTracker junk;
        junk.update(tracks, {coreAt(35.01, -97.0, 0)}, 1000.0);
        HailCore nan = coreAt(35.01, -97.0, 2);
        nan.latitudeDeg = std::numeric_limits<double>::quiet_NaN();
        junk.update(tracks, {nan}, 1300.0);
        assert(junk.swaths().empty());
    }
    // Collinear fixes are a path, not a footprint: no hull.
    {
        HailSwath line;
        line.trackId = 9;
        line.fixes = {{35.0, -97.0, 1, 1000.0}, {35.01, -97.0, 1, 1300.0}, {35.02, -97.0, 1, 1600.0}};
        assert(hailSwathHull(line).empty());
    }
    // Fix cap keeps the newest.
    {
        HailSwathConfig small;
        small.maxFixesPerSwath = 4;
        HailSwathTracker capped(small);
        for (int i = 0; i < 6; ++i)
            capped.update(tracks, {coreAt(35.0 + i * 0.005, -97.0, 1)}, 1000.0 + i * 300.0);
        assert(capped.swaths().front().fixes.size() == 4);
        assert(capped.swaths().front().fixes.back().epochSeconds == 2500.0);
    }
    // Bad epochs fail closed.
    {
        HailSwathTracker bad;
        bad.update(tracks, {coreAt(35.01, -97.0, 2)},
                   std::numeric_limits<double>::quiet_NaN());
        bad.update(tracks, {coreAt(35.01, -97.0, 2)}, -5.0);
        assert(bad.swaths().empty());
    }
}

void testCirculationMesocyclonePositive() {
    auto chunk = twoTiltCoupletChunk(45.0);
    // deltaV 20: above meso gate (~13.2 at 53 km) but below TVS gate (~29.3).
    // Gates 168-178 sit at ~52-54.5 km slant where the 0.5/4.0-deg tilt
    // pair gives ~3.2 km depth (meso needs 3000 m).
    auto grid = coupletGrid(chunk, -10.0F, 10.0F, 168, 178);
    std::vector<ShearWatchCandidate> watch;
    const auto dets =
        detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}, nullptr, &watch);
    assert(dets.size() == 1);
    assert(dets.front().kind == CirculationKind::Mesocyclone);
    assert(dets.front().tiltCount == 2);
    assert(dets.front().depthMeters >= 3000.0);
    assert(std::abs(dets.front().maxDeltaVelocityMetersPerSecond - 20.0) < 0.01);
    assert(watch.empty()); // classified detections never double as watch
}

void testCirculationTvsClassification() {
    // TVS-strength compact couplet -> TornadoVortex.
    auto chunk = twoTiltCoupletChunk(50.0);
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 168, 178); // deltaV 60
    auto dets = detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {});
    assert(dets.size() == 1);
    assert(dets.front().kind == CirculationKind::TornadoVortex);
    assert(dets.front().diameterKm <= 3.0);
    // Same strength but 4-deg separation -> diameter >3 km -> meso only.
    auto wide = twoTiltCoupletChunk(50.0, 0.5F, 4.0F, 90.0F, 94.0F);
    auto wideGrid = coupletGrid(wide, -30.0F, 30.0F, 168, 178);
    dets = detectCirculations(wide, wideGrid, 35.333, -97.278, 370.0, {});
    assert(dets.size() == 1);
    assert(dets.front().kind == CirculationKind::Mesocyclone);
    assert(dets.front().diameterKm > 3.0);
}

void testCirculationReflectivityVeto() {
    // Strong couplet in echo-free air must fail closed.
    auto clear = twoTiltCoupletChunk(-3.0);
    auto grid = coupletGrid(clear, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(clear, grid, 35.333, -97.278, 370.0, {}).empty());
    // Missing reflectivity moment entirely -> also empty.
    auto missing = twoTiltCoupletChunk(45.0);
    for (auto& ray : missing.rays) {
        ray.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity)).clear();
    }
    auto missingGrid = coupletGrid(missing, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(missing, missingGrid, 35.333, -97.278, 370.0, {}).empty());
}

void testCirculationSingleTiltVeto() {
    // Vertical continuity requires 2+ tilts.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticCoupletRay(90.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(91.0F, 1, 0.5F, 50.0));
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
}

void testCirculationDealiasAndWeakVeto() {
    // Folded/missing gate (NaN) on one side kills the couplet.
    auto chunk = twoTiltCoupletChunk(50.0);
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 150, 160);
    for (auto& row : grid) {
        for (std::size_t g = 150; g <= 160; ++g) row[g] = std::numeric_limits<float>::quiet_NaN();
    }
    // Restore only the negative side; positive side stays NaN.
    for (std::size_t r = 0; r < grid.size(); r += 2) {
        for (std::size_t g = 150; g <= 160; ++g) grid[r][g] = -30.0F;
    }
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
    // Weak couplet below the range-dependent meso gate (10+0.06*~48 = ~12.9).
    auto weak = twoTiltCoupletChunk(50.0);
    auto weakGrid = coupletGrid(weak, -6.0F, 6.0F, 150, 160); // deltaV 12
    assert(detectCirculations(weak, weakGrid, 35.333, -97.278, 370.0, {}).empty());
    // Single-gate speckle never forms a run (minRunGates 2).
    auto speck = twoTiltCoupletChunk(50.0);
    auto speckGrid = coupletGrid(speck, -30.0F, 30.0F, 155, 155);
    assert(detectCirculations(speck, speckGrid, 35.333, -97.278, 370.0, {}).empty());
}

void testCirculationOverUnfoldVeto() {
    // Stacked 2*Nyquist unfolding (e.g. 4x56 = 224 m/s at Nyquist 28) must not
    // become a detection: gates above maxDeltaV break the run.
    auto chunk = twoTiltCoupletChunk(50.0);
    auto grid = coupletGrid(chunk, -112.0F, 112.0F, 168, 178);  // deltaV 224
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
    // Disabled cap recovers the old behavior (test-only, proves the veto did it).
    CirculationConfig noCap{};
    noCap.maxDeltaVelocityMetersPerSecond = 0.0;
    assert(!detectCirculations(chunk, grid, 35.333, -97.278, 370.0, noCap).empty());
}

void testVelocityRespectsRayNyquist() {
    // HRGOL-style fold boundary at panel Nyquist 25: raw -5.9 / +5.9 passes
    // through unfolded (delta 11.8: a phantom meso gate at close range).
    // With the ray's true NI 6.1 the same pair unfolds to one interval.
    DecodedRay ray;
    ray.azimuthDegrees = 0.0F;
    const auto index = static_cast<std::size_t>(ProductKind::Velocity);
    ray.fields.at(index) = {117, 141};  // (-5.9, +5.9) at scale 2 / offset 129
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 129.0F;
    DecodedChunk chunk{"HRGOL", {ray}, 1};
    const auto folded =
        processVelocity(chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
    assert(std::abs(folded[0][0] - folded[0][1]) > 10.0);  // no unfold at NI 25
    chunk.rays.front().nyquistMetersPerSecond = 6.1F;  // ODIM how/NI
    const auto unfolded =
        processVelocity(chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
    assert(std::abs(unfolded[0][0] - unfolded[0][1]) < 1.0);  // one interval
}

void testVelocityConditionalUnfold() {    // Small gate-to-gate drift must not accumulate into stacked folds;
    // true folds (jump > Nyquist) still unfold; over-physical unfolds NaN.
    DecodedRay ray;
    ray.azimuthDegrees = 0.0F;
    const auto index = static_cast<std::size_t>(ProductKind::Velocity);
    // 4 gates near +10 m/s with scale 2 / offset 129: encoded = v*2+129? No:
    // nativeValue(enc, scale, offset) = (enc - offset)/scale? Check helper:
    // use same convention as testVelocityProcessing: 169 -> +20, 89 -> -20.
    // So +10 -> 149, +12 -> 153.
    ray.fields.at(index) = {149, 153, 151, 155};
    ray.scaleByProduct.at(index) = 2.0F;
    ray.offsetByProduct.at(index) = 129.0F;
    DecodedChunk chunk{"KTLX", {ray}, 1};
    const auto out =
        processVelocity(chunk, {VelocityProcessingMode::Dealiased, 25.0, 0.0, 0.0, 90.0});
    assert(out[0].size() == 4);
    for (const auto v : out[0]) assert(std::isfinite(v) && std::abs(v) < 20.0);
}

void testCirculationSameSign() {
    // Storm-motion-biased shear (both sides positive) is missed by the classic
    // opposite-sign gate but caught when sameSignBoost is enabled; disabled by
    // default since the Moore sweep showed it adds FAR without hits.
    auto chunk = twoTiltCoupletChunk(45.0);
    auto grid = coupletGrid(chunk, 6.0F, 30.0F, 168, 178);  // deltaV 24, same sign
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
    CirculationConfig cfg{};
    cfg.sameSignBoost = 1.8;
    assert(!detectCirculations(chunk, grid, 35.333, -97.278, 370.0, cfg).empty());
}

void testCirculationSingleTiltTvsOptIn() {
    // Single-tilt strong compact couplet: vetoed by default, allowed opt-in.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticCoupletRay(90.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(91.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(200.0F, 1, 0.5F, 10.0));
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
    CirculationConfig opt{};
    opt.allowSingleTiltTvs = true;
    const auto dets = detectCirculations(chunk, grid, 35.333, -97.278, 370.0, opt);
    assert(!dets.empty());
    assert(dets.front().kind == CirculationKind::TornadoVortex);
}

void testShearGridFindsCouplet() {
    // LLSD shear must fire on the same synthetic couplet the gate-to-gate
    // detector fires on, and stay quiet on uniform flow.
    auto chunk = twoTiltCoupletChunk(45.0);
    auto grid = coupletGrid(chunk, -10.0F, 10.0F, 168, 178);  // deltaV 20
    ShearGridConfig cfg{};
    cfg.minShearPerSecond = 0.002;
    const auto peaks = detectShearPeaks(chunk, grid, 35.333, -97.278, 370.0, cfg);
    assert(!peaks.empty());
    assert(peaks.front().equivalentDeltaVMps > 10.0);
    auto flat = coupletGrid(chunk, 10.0F, 10.0F, 168, 178);  // no shear
    assert(detectShearPeaks(chunk, flat, 35.333, -97.278, 370.0, cfg).empty());
}

void testCirculationShallowVeto() {
    // TVS-strength but 0.5/1.0-deg tilts at ~30 km slant -> depth ~260 m.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticCoupletRay(90.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(91.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(200.0F, 1, 0.5F, 10.0));
    chunk.rays.push_back(syntheticCoupletRay(90.0F, 2, 1.0F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(91.0F, 2, 1.0F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(200.0F, 2, 1.0F, 10.0));
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 80, 90); // slant ~30-32 km
    std::vector<ShearWatchCandidate> watch;
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}, nullptr, &watch).empty());
    // TVS-strength but ~260 m deep: no marker, exactly one shear-watch
    // candidate carrying the same column.
    assert(watch.size() == 1);
    assert(std::abs(watch.front().maxDeltaVelocityMetersPerSecond - 60.0) < 0.01);
    assert(watch.front().tiltCount == 2);
    assert(watch.front().depthMeters < 3000.0);
}

void testShearWatchQuietUniformFlow() {
    // Uniform environmental flow with light ripple: no opposite-sign pairs,
    // so neither a marker nor a watch candidate may result. Regression for
    // the quiet-echo pink soup (span-heuristic ROT fired on such volumes).
    auto chunk = twoTiltCoupletChunk(40.0);
    auto grid = coupletGrid(chunk, 8.0F, 12.0F, 150, 160); // deltaV 4, same sign
    std::vector<ShearWatchCandidate> watch;
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}, nullptr, &watch).empty());
    assert(watch.empty());
}

void testCirculationMisalignedAndGapVeto() {
    // Upper-tilt couplet displaced far in azimuth -> two size-1 columns.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticCoupletRay(90.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(91.0F, 1, 0.5F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(100.0F, 2, 4.0F, 50.0));
    chunk.rays.push_back(syntheticCoupletRay(101.0F, 2, 4.0F, 50.0));
    auto grid = coupletGrid(chunk, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(chunk, grid, 35.333, -97.278, 370.0, {}).empty());
    // 6-deg pair separation exceeds the 5-deg adjacency cap -> skipped.
    auto wide = twoTiltCoupletChunk(50.0, 0.5F, 4.0F, 90.0F, 96.0F);
    auto wideGrid = coupletGrid(wide, -30.0F, 30.0F, 150, 160);
    assert(detectCirculations(wide, wideGrid, 35.333, -97.278, 370.0, {}).empty());
}

void testHailTierBoundaries() {
    assert(hailTier(3.49) == 0);
    assert(hailTier(3.5) == 1);
    assert(hailTier(3.99) == 1);
    assert(hailTier(4.0) == 2);
    assert(hailTier(4.49) == 2);
    assert(hailTier(4.5) == 3);
    assert(hailTier(9.0) == 3);
    assert(hailTier(std::numeric_limits<double>::quiet_NaN()) == 0);
    assert(!hailSizeHint(1).empty() && !hailSizeHint(3).empty());
}

void testHailCorePositive() {
    // VIL 40 + ET 30 kft MSL at KTLX (370 m) -> 40000/(9144-370) = 4.56 g/m3,
    // tier 3. The density denominator is AGL.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticHailRay(90.0F, 40.0, 30.0, 60.0));
    const auto cores = detectHailCores(chunk, 35.333, -97.278, 370.0, {});
    assert(cores.size() == 1);
    assert(cores.front().tier == 3);
    assert(std::abs(cores.front().maxVildGPerCubicMeter - 4.56) < 0.05);
    assert(std::abs(cores.front().maxVilKgPerSquareMeter - 40.0) < 0.2);
    assert(std::abs(cores.front().maxReflectivityDbz - 60.0) < 0.6);
}

void testHailVetoes() {
    // Thin VIL divides into a huge quotient on a tiny top: guarded.
    DecodedChunk thin;
    thin.radarId = "KTLX";
    thin.rays.push_back(syntheticHailRay(90.0F, 5.0, 30.0, 60.0));
    assert(detectHailCores(thin, 35.333, -97.278, 370.0, {}).empty());
    // Tiny echo top: geometry noise, not a storm column.
    DecodedChunk shallow;
    shallow.radarId = "KTLX";
    shallow.rays.push_back(syntheticHailRay(90.0F, 40.0, 5.0, 60.0));
    assert(detectHailCores(shallow, 35.333, -97.278, 370.0, {}).empty());
    // High density math but stratiform reflectivity: guarded.
    DecodedChunk weakRef;
    weakRef.radarId = "KTLX";
    weakRef.rays.push_back(syntheticHailRay(90.0F, 40.0, 30.0, 40.0));
    assert(detectHailCores(weakRef, 35.333, -97.278, 370.0, {}).empty());
    // Missing echo-top moment entirely: fail closed.
    DecodedChunk noTop;
    noTop.radarId = "KTLX";
    noTop.rays.push_back(syntheticHailRay(90.0F, 40.0, 30.0, 60.0));
    noTop.rays.front().fields.at(static_cast<std::size_t>(ProductKind::EchoTop)).clear();
    assert(detectHailCores(noTop, 35.333, -97.278, 370.0, {}).empty());
}

void testHailZeroTopNeverDivides() {
    // Zero echo top with the floor zeroed out: the old code divided into
    // inf VILD and pushed a phantom core. Must stay empty.
    DecodedChunk zeroTop;
    zeroTop.radarId = "KTLX";
    zeroTop.rays.push_back(syntheticHailRay(90.0F, 40.0, 0.0, 60.0));
    HailConfig noFloor{};
    noFloor.minEchoTopMeters = 0.0;
    assert(detectHailCores(zeroTop, 35.333, -97.278, 370.0, noFloor).empty());
}

void testHailClustering() {
    // Two azimuth-separated cores survive; neighbors merge.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticHailRay(90.0F, 40.0, 30.0, 60.0));
    chunk.rays.push_back(syntheticHailRay(91.0F, 45.0, 28.0, 62.0));
    chunk.rays.push_back(syntheticHailRay(200.0F, 42.0, 29.0, 61.0));
    const auto cores = detectHailCores(chunk, 35.333, -97.278, 370.0, {});
    assert(cores.size() == 2);
    // Strongest first.
    assert(cores.front().maxVildGPerCubicMeter >= cores.back().maxVildGPerCubicMeter);
}

void testTdsPositive() {
    // Localized debris hole: inner rays at 0.65, surrounding rays at 0.96.
    // Contrast gate (median-outer minus min-inner >= 0.05) passes.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticTdsRay(86.0F, 0.96, 55.0));
    chunk.rays.push_back(syntheticTdsRay(87.0F, 0.96, 55.0));
    chunk.rays.push_back(syntheticTdsRay(90.0F, 0.65, 55.0));
    chunk.rays.push_back(syntheticTdsRay(91.0F, 0.65, 55.0));
    chunk.rays.push_back(syntheticTdsRay(94.0F, 0.96, 55.0));
    chunk.rays.push_back(syntheticTdsRay(95.0F, 0.96, 55.0));
    // Parent at gate-155 geometry on the 90.5-deg radial (~48 km slant).
    const double slant = 10000.0 + 155.0 * 250.0;
    const auto beam = standardBeamGeometry(slant, 0.5);
    const auto pos = destinationPoint({35.333, -97.278}, 90.5, beam.surfaceDistanceMeters);
    const auto dets = detectDebrisSignatures(
        chunk, {syntheticTdsParent(pos.latitude, pos.longitude)}, 35.333, -97.278, 370.0, {});
    assert(dets.size() == 1);
    assert(std::abs(dets.front().minCorrelationCoefficient - 0.65) < 0.02);
    assert(dets.front().maxReflectivityDbz >= 20.0);
    assert(dets.front().hasDifferentialReflectivity);
    assert(std::abs(dets.front().meanDifferentialReflectivityDb - 0.5) < 0.15);
    assert(dets.front().parentKind == CirculationKind::TornadoVortex);
}

void testTdsContrastVeto() {
    // Broad hail-shield depression (0.72 everywhere): under the CC line but
    // with no compact hole, so the contrast gate holds it back. Disabling
    // contrast recovers the old behavior (proves the gate did it).
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (const float az : {86.0F, 87.0F, 90.0F, 91.0F, 94.0F, 95.0F}) {
        chunk.rays.push_back(syntheticTdsRay(az, 0.72, 55.0));
    }
    const double slant = 10000.0 + 155.0 * 250.0;
    const auto beam = standardBeamGeometry(slant, 0.5);
    const auto pos = destinationPoint({35.333, -97.278}, 90.5, beam.surfaceDistanceMeters);
    const std::vector<CirculationDetection> parents{
        syntheticTdsParent(pos.latitude, pos.longitude)};
    assert(detectDebrisSignatures(chunk, parents, 35.333, -97.278, 370.0, {}).empty());
    TdsConfig noContrast{};
    noContrast.minContrast = 0.0;
    assert(!detectDebrisSignatures(chunk, parents, 35.333, -97.278, 370.0, noContrast).empty());
}

void testTdsVetoes() {
    const double slant = 10000.0 + 155.0 * 250.0;
    const auto beam = standardBeamGeometry(slant, 0.5);
    const auto pos = destinationPoint({35.333, -97.278}, 90.5, beam.surfaceDistanceMeters);
    const std::vector<CirculationDetection> parents{
        syntheticTdsParent(pos.latitude, pos.longitude)};
    // Meteorological CC: no debris call.
    DecodedChunk clean;
    clean.radarId = "KTLX";
    clean.rays.push_back(syntheticTdsRay(90.0F, 0.97, 55.0));
    clean.rays.push_back(syntheticTdsRay(91.0F, 0.97, 55.0));
    assert(detectDebrisSignatures(clean, parents, 35.333, -97.278, 370.0, {}).empty());
    // Low CC but weak echo: signal-quality floor holds.
    DecodedChunk weak;
    weak.radarId = "KTLX";
    weak.rays.push_back(syntheticTdsRay(90.0F, 0.60, 10.0));
    weak.rays.push_back(syntheticTdsRay(91.0F, 0.60, 10.0));
    assert(detectDebrisSignatures(weak, parents, 35.333, -97.278, 370.0, {}).empty());
    // No CC moment at all (single-pol): never a guess.
    DecodedChunk noCc;
    noCc.radarId = "KTLX";
    noCc.rays.push_back(syntheticCoupletRay(90.0F, 1, 0.5F, 55.0));
    noCc.rays.push_back(syntheticCoupletRay(91.0F, 1, 0.5F, 55.0));
    assert(detectDebrisSignatures(noCc, parents, 35.333, -97.278, 370.0, {}).empty());
    // No parent circulation: CC drops alone are hail or clutter, not debris.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticTdsRay(90.0F, 0.65, 55.0));
    chunk.rays.push_back(syntheticTdsRay(91.0F, 0.65, 55.0));
    assert(detectDebrisSignatures(chunk, {}, 35.333, -97.278, 370.0, {}).empty());
}

void testTdsNanParentFailsClosed() {
    // NaN vortex fix must not bypass the range gate (all NaN comparisons
    // are false) and must never emit a phantom detection. Proved with
    // contrast disabled: with the default contrast gate the empty outer
    // annulus would screen it anyway, hiding the range-gate hole.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticTdsRay(90.0F, 0.60, 55.0));
    chunk.rays.push_back(syntheticTdsRay(91.0F, 0.60, 55.0));
    TdsConfig noContrast{};
    noContrast.minContrast = 0.0;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const std::vector<CirculationDetection> parents{
        syntheticTdsParent(nan, nan)};
    assert(detectDebrisSignatures(chunk, parents, 35.333, -97.278, 370.0, noContrast).empty());
    const std::vector<CirculationDetection> halfNan{
        syntheticTdsParent(35.5, nan)};
    assert(detectDebrisSignatures(chunk, halfNan, 35.333, -97.278, 370.0, noContrast).empty());
    // And with default contrast on, still clean.
    assert(detectDebrisSignatures(chunk, parents, 35.333, -97.278, 370.0, {}).empty());
}
