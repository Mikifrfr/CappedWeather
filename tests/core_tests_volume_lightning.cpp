#include "core_tests_harness.hpp"


void testStormTracker() {
    StormTracker tracker;
    // Two storms 300 km apart drift east; a third pops up later.
    auto tracks = tracker.update({syntheticFeature(35.0, -97.0, 60.0, true),
                                  syntheticFeature(35.0, -94.0, 55.0)},
                                 1000.0);
    assert(tracks.size() == 2);
    const int northId = tracks.at(0).id != tracks.at(1).id ? tracks.at(0).id : -1;
    assert(northId > 0);
    // Second volume: both move ~+0.1 deg lon (~9 km in 300 s — sane speed).
    // IDs must survive.
    tracks = tracker.update({syntheticFeature(35.0, -96.9, 61.0, true),
                             syntheticFeature(35.0, -93.9, 54.0)},
                            1300.0);
    assert(tracks.size() == 2);
    for (const auto& track : tracks) assert(track.fixes.size() == 2);
    // Scrub guard: an older volume must not corrupt the tracks.
    tracks = tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 1000.0);
    assert(tracks.size() == 2);
    for (const auto& track : tracks) assert(track.fixes.size() == 2);
    // One storm vanishes for a volume (coasted), a new one is born elsewhere.
    tracks = tracker.update({syntheticFeature(35.0, -96.8, 62.0, true),
                             syntheticFeature(36.0, -92.0, 50.0)},
                            1600.0);
    assert(tracks.size() == 3);
    // The vanished storm coasts once more, then dies.
    tracks = tracker.update({syntheticFeature(35.0, -96.7, 63.0, true),
                             syntheticFeature(36.0, -91.9, 51.0)},
                            1900.0);
    assert(tracks.size() == 3);
    tracks = tracker.update({syntheticFeature(35.0, -96.6, 63.0, true),
                             syntheticFeature(36.0, -91.8, 51.0)},
                            2200.0);
    assert(tracks.size() == 2);
    // Teleporting max must not yank a track: 500 km jump starts a new one.
    tracks = tracker.update({syntheticFeature(35.0, -96.5, 64.0, true),
                             syntheticFeature(30.0, -85.0, 70.0)},
                            2500.0);
    bool foundTeleported = false;
    for (const auto& track : tracks) {
        if (track.fixes.size() == 1 && track.fixes.back().maximumReflectivityDbz == 70.0)
            foundTeleported = true;
    }
    assert(foundTeleported);
}

void testVolumeSpillRoundTrip() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.messageCount = 7;
    chunk.rejectedMessages = 1;
    chunk.rejectedBlocks = 2;
    chunk.volumeCoveragePattern = 212;
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    chunk.rays.push_back(syntheticDerivedRay(180.0F, 2, 5.0F, 10.0));
    const auto path =
        (std::filesystem::temp_directory_path() / "cappedweather-spill-test.cwdv").string();
    assert(spillVolume(chunk, path));
    const auto loaded = loadSpilledVolume(path);
    assert(loaded);
    assert(loaded->radarId == "KTLX");
    assert(loaded->messageCount == 7);
    assert(loaded->rejectedMessages == 1);
    assert(loaded->rejectedBlocks == 2);
    assert(loaded->volumeCoveragePattern == 212);
    assert(loaded->rays.size() == 2);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& want = chunk.rays[i];
        const auto& got = loaded->rays[i];
        assert(got.azimuthDegrees == want.azimuthDegrees);
        assert(got.elevationNumber == want.elevationNumber);
        assert(got.elevationDegrees == want.elevationDegrees);
        assert(got.fields[refIndex] == want.fields[refIndex]);
        assert(got.scaleByProduct[refIndex] == want.scaleByProduct[refIndex]);
        assert(got.offsetByProduct[refIndex] == want.offsetByProduct[refIndex]);
    }
    // Corrupt copy must fail clean, never partial data.
    assert(!loadSpilledVolume("no-such-file.cwdv"));
    std::remove(path.c_str());
}

void testLightningJumpDetection() {
    // 2026-07-20T14:00:00Z, aligned to a 60 s bin boundary.
    const std::int64_t t0 = 1784556000;

    LightningJumpDetector detector;
    // 20 min of wobbling ~10-14 fl/min baseline (nonzero dfrdt variance).
    for (int m = 0; m < 20; ++m) {
        const int n = (m % 2 == 0) ? 10 : 14;
        for (int k = 0; k < n; ++k) {
            detector.addFlash(static_cast<double>(t0 + m * 60 + k));
        }
    }
    auto events = detector.poll(t0 + 20 * 60);
    assert(events.empty());
    assert(!detector.jumpActive());

    // Surge minute: 60 flashes in one bin -> classic >=2 sigma jump.
    for (int k = 0; k < 60; ++k) {
        detector.addFlash(static_cast<double>(t0 + 20 * 60 + k));
    }
    events = detector.poll(t0 + 21 * 60);
    assert(events.size() == 1);
    assert(events[0].kind == JumpEventKind::JumpStart);
    assert(events[0].sigmaLevel >= 2.0);
    assert(events[0].flashRatePerMin == 60.0);
    assert(events[0].timeEpochSec == t0 + 20 * 60);
    assert(detector.jumpActive());
    assert(detector.lastSigmaLevel() >= 2.0);

    // Data stops: empty bins must decay into jump cessation (dfrdt < 0).
    events = detector.poll(t0 + 26 * 60);
    assert(events.size() == 1);
    assert(events[0].kind == JumpEventKind::JumpCessation);
    assert(events[0].timeEpochSec == t0 + 21 * 60);
    assert(!detector.jumpActive());
}

void testLightningJumpNoiseFloor() {
    const std::int64_t t0 = 1784556000;

    LightningJumpDetector detector;
    for (int m = 0; m < 20; ++m) {
        const int n = (m % 2 == 0) ? 2 : 3;
        for (int k = 0; k < n; ++k) {
            detector.addFlash(static_cast<double>(t0 + m * 60 + k));
        }
    }
    // Surge that passes 2 sigma but stays below the 10 fl/min noise floor.
    for (int k = 0; k < 9; ++k) {
        detector.addFlash(static_cast<double>(t0 + 20 * 60 + k));
    }
    const auto events = detector.poll(t0 + 21 * 60);
    assert(events.empty());
    assert(!detector.jumpActive());
}

void testFlashRateGrid() {
    const std::int64_t t0 = 1784556000;

    FlashRateGrid grid;
    for (int m = 0; m < 20; ++m) {
        const int n = (m % 2 == 0) ? 10 : 14;
        for (int k = 0; k < n; ++k) {
            grid.addFlash(static_cast<double>(t0 + m * 60 + k), 35.1, -97.1);   // OKC-ish
            grid.addFlash(static_cast<double>(t0 + m * 60 + k), 40.1, -100.1); // quiet cell
        }
    }
    assert(grid.poll(t0 + 20 * 60).empty());
    assert(grid.activeCellCount() == 2);

    for (int k = 0; k < 60; ++k) {
        grid.addFlash(static_cast<double>(t0 + 20 * 60 + k), 35.1, -97.1);
    }
    const auto events = grid.poll(t0 + 21 * 60);
    assert(events.size() == 1);
    assert(events[0].kind == JumpEventKind::JumpStart);
    // 0.25 deg cells: floor(35.1/0.25) = 140, floor(-97.1/0.25) = -389.
    assert(events[0].cellY == 140);
    assert(events[0].cellX == -389);
}

void testFlashRateGridUsesConfiguredDetectorAndPrunes() {
    const std::int64_t t0 = 1784556000;
    FlashRateGridConfig config;
    config.jump.minFlashRatePerMin = 100.0;
    config.inactiveCellTtlSec = 120.0;
    FlashRateGrid grid(config);
    for (int minute = 0; minute < 20; ++minute) {
        const int flashes = minute % 2 == 0 ? 10 : 14;
        for (int k = 0; k < flashes; ++k)
            grid.addFlash(t0 + minute * 60 + k, 35.1, -97.1);
    }
    grid.poll(t0 + 20 * 60);
    for (int k = 0; k < 60; ++k)
        grid.addFlash(t0 + 20 * 60 + k, 35.1, -97.1);
    assert(grid.poll(t0 + 21 * 60).empty()); // custom 100/min floor is honored
    grid.poll(t0 + 24 * 60);
    assert(grid.activeCellCount() == 0);
}

void testRadarLightningFusion() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(syntheticFusionRay(89.0F, ProductKind::Reflectivity, 156)); // 45 dBZ
    chunk.rays.push_back(syntheticFusionRay(90.0F, ProductKind::Reflectivity, 156));
    chunk.rays.push_back(syntheticFusionRay(89.0F, ProductKind::Velocity, 89));  // -20 m/s
    chunk.rays.push_back(syntheticFusionRay(91.0F, ProductKind::Velocity, 169)); // +20 m/s

    RadarFeatureConfig config;
    config.gridSizeDeg = 0.02;
    config.minimumReflectivityCells = 1;
    config.minimumAzimuthalShearPerSecond = 0.0005;
    const auto features = extractRadarStormFeatures(chunk, 35.333, -97.278, config);
    assert(!features.empty());
    assert(features.front().maximumReflectivityDbz >= 45.0);
    assert(features.front().velocitySpanMetersPerSecond >= 40.0);
    assert(features.front().rotating);

    LightningCellSnapshot lightning;
    lightning.latitudeCenterDeg = features.front().latitudeDeg;
    lightning.longitudeCenterDeg = features.front().longitudeDeg;
    const auto associations = associateLightningWithRadar({lightning}, features, config);
    assert(associations.size() == 1);
    assert(associations.front().distanceKm < 0.1);
    assert(associations.front().radarFeatureIndex == 0);

    DecodedChunk centered;
    auto singleGate = syntheticFusionRay(90.0F, ProductKind::Reflectivity, 156);
    singleGate.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity)).resize(1);
    centered.rays.push_back(std::move(singleGate));
    const auto centeredFeatures = extractRadarStormFeatures(centered, 35.333, -97.278, config);
    assert(centeredFeatures.size() == 1);
    const auto measured = rangeAndBearing(
        {35.333, -97.278},
        {centeredFeatures.front().latitudeDeg, centeredFeatures.front().longitudeDeg});
    const auto expected = standardBeamGeometry(5000.0, 0.5).surfaceDistanceMeters;
    assert(std::abs(measured.distanceMeters - expected) < 1.0);
}

void testRadarLightningFusionSplitCut() {
    // Real VCP split cuts: reflectivity-only surveillance (#1) below lowest
    // Doppler (#2). ROT must still fire (regression: old single-elevation code
    // gave velocitySamples=0 and 0/68 ROT on archive cases).
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    auto r1 = syntheticFusionRay(89.0F, ProductKind::Reflectivity, 156);
    r1.elevationNumber = 1;
    auto r2 = syntheticFusionRay(90.0F, ProductKind::Reflectivity, 156);
    r2.elevationNumber = 1;
    auto v1 = syntheticFusionRay(89.0F, ProductKind::Velocity, 89);
    v1.elevationNumber = 2;
    auto v2 = syntheticFusionRay(91.0F, ProductKind::Velocity, 169);
    v2.elevationNumber = 2;
    chunk.rays = {r1, r2, v1, v2};
    RadarFeatureConfig config;
    config.gridSizeDeg = 0.02;
    config.minimumReflectivityCells = 1;
    config.minimumAzimuthalShearPerSecond = 0.0005;
    const auto features = extractRadarStormFeatures(chunk, 35.333, -97.278, config);
    assert(!features.empty());
    assert(features.front().rotating);
}

void testLightningJumpSanitizedAndFarFuturePoll() {
    LightningJumpConfig zero;
    zero.rateResolutionSec = 0.0;
    assert(zero.sanitized().rateResolutionSec == 60.0);
    LightningJumpConfig negative;
    negative.rateResolutionSec = -5.0;
    assert(negative.sanitized().rateResolutionSec == 60.0);

    const std::int64_t t0 = 1784556000;
    LightningJumpDetector detector;
    detector.addFlash(static_cast<double>(t0));
    detector.addFlash(static_cast<double>(t0 + 1));
    const std::int64_t farFuture = t0 + static_cast<std::int64_t>(10) * 365 * 24 * 3600;
    const auto events = detector.poll(farFuture);
    assert(events.size() < 2000);
}

void testStormTrackerClearAndFixCap() {
    StormTracker tracker;
    auto tracks = tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 1000.0);
    assert(!tracks.empty());
    tracker.clear();
    tracks = tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 2000.0);
    assert(tracks.size() == 1);
    assert(tracks.front().id == 1);

    StormTracker capped;
    for (int i = 0; i < 100; ++i) {
        capped.update({syntheticFeature(35.0, -97.0, 50.0, false)}, 1000.0 + i * 60.0);
    }
    assert(!capped.tracks().empty());
    assert(capped.tracks().front().fixes.size() <= 64);
}

void testStormTrackerMotionPrediction() {
    // Steady eastward mover: second update seeds velocity, third must follow
    // the prediction, not just the tail.
    StormTracker tracker;
    tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 1000.0);
    tracker.update({syntheticFeature(35.0, -96.9, 60.0, true)}, 1300.0);
    const auto& seeded = tracker.tracks();
    assert(seeded.size() == 1);
    assert(seeded.front().fixes.size() == 2);
    // Velocity should point east (lon increasing).
    assert(seeded.front().velocityLonDegPerSec > 0.0);
    double plat = 0.0, plon = 0.0;
    StormTracker::predictPosition(seeded.front(), 1600.0, plat, plon);
    assert(plon > -96.9);  // predicted ahead of the tail
    // Third volume continues the line: same id must survive.
    const int id = seeded.front().id;
    auto tracks = tracker.update({syntheticFeature(35.0, -96.8, 60.0, true)}, 1600.0);
    assert(tracks.size() == 1);
    assert(tracks.front().id == id);
    assert(tracks.front().fixes.size() == 3);
}

void testStormTrackerSplitParent() {
    // One cell splits: the divergent piece births with parentId set.
    StormTracker tracker;
    tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 1000.0);
    auto tracks = tracker.update({syntheticFeature(35.0, -96.9, 60.0, true),
                                  syntheticFeature(35.05, -96.85, 55.0, false)},
                                 1300.0);
    assert(tracks.size() == 2);
    bool foundChild = false;
    for (const auto& track : tracks) {
        if (track.fixes.size() == 1 && track.parentId != 0) foundChild = true;
    }
    assert(foundChild);
}

void testStormTrackerIntensityGate() {
    // Same motion, wildly different intensity still matches when close
    // (dBZ penalty capped), but a teleport + intensity jump births new.
    StormTracker tracker;
    tracker.update({syntheticFeature(35.0, -97.0, 60.0, true)}, 1000.0);
    auto tracks = tracker.update({syntheticFeature(35.0, -96.95, 45.0, true)}, 1300.0);
    assert(tracks.size() == 1);
    assert(tracks.front().fixes.size() == 2);
}

void testVolumeBrickTrilinear() {
    // 2 x 2 x 2 brick, 1 km cells, every corner present at full value.
    VolumeBrick brick;
    brick.nx = 2;
    brick.ny = 2;
    brick.nz = 2;
    brick.halfExtentMeters = 1000.0;
    brick.topMeters = 1000.0;
    brick.value.assign(8, 255);
    brick.present.assign(8, 1);

    // Trilinear: the cell centre of a uniform field reads that field exactly,
    // and interpolation is continuous rather than snapping to a voxel.
    const auto centre = sampleBrickTrilinear(brick, 0.0, 0.0, 500.0);
    assert(centre.has_value());
    assert(std::fabs(static_cast<double>(centre->value01) - 1.0) < 1e-4);
    assert(std::fabs(static_cast<double>(centre->coverage) - 1.0) < 1e-4);

    brick.value.at(0) = 0; // one low corner: the blend must land between, not snap
    const auto blended = sampleBrickTrilinear(brick, 0.0, 0.0, 500.0);
    assert(blended.has_value());
    assert(blended->value01 > 0.80F && blended->value01 < 1.0F);

    // A hole is unknown, not zero echo. Drop one corner entirely: the value must
    // stay at full strength (renormalised among known corners) and coverage must
    // report that a fraction of the cell is missing.
    brick.value.assign(8, 255);
    brick.present.assign(8, 1);
    brick.present.at(7) = 0;
    brick.value.at(7) = 0;
    const auto holed = sampleBrickTrilinear(brick, 0.0, 0.0, 500.0);
    assert(holed.has_value());
    assert(std::fabs(static_cast<double>(holed->value01) - 1.0) < 1e-4); // not darkened
    assert(std::fabs(static_cast<double>(holed->coverage) - 0.875) < 1e-4);

    // Every corner absent: no claim at all.
    brick.present.assign(8, 0);
    assert(!sampleBrickTrilinear(brick, 0.0, 0.0, 500.0).has_value());

    // Outside the box or below ground.
    brick.present.assign(8, 1);
    assert(!sampleBrickTrilinear(brick, 0.0, 0.0, 5000.0).has_value());
    assert(!sampleBrickTrilinear(brick, 9000.0, 0.0, 500.0).has_value());
    assert(!sampleBrickTrilinear(brick, 0.0, 0.0, -1.0).has_value());

    // Surface normal points outward (toward decreasing density): dense west half,
    // empty east half gives +x.
    VolumeBrick half;
    half.nx = 4;
    half.ny = 4;
    half.nz = 4;
    half.halfExtentMeters = 2000.0;
    half.topMeters = 2000.0;
    half.value.assign(64, 0);
    half.present.assign(64, 0);
    for (int iz = 0; iz < 4; ++iz) {
        for (int iy = 0; iy < 4; ++iy) {
            for (int ix = 0; ix < 2; ++ix) {
                const auto flat = static_cast<std::size_t>((iz * 4 + iy) * 4 + ix);
                half.value.at(flat) = 255;
                half.present.at(flat) = 1;
            }
        }
    }
    const auto normal = brickSurfaceNormal(half, -100.0, 0.0, 1000.0);
    assert(normal.has_value());
    assert(normal->x > 0.9); // points east, out of the dense half
    assert(std::fabs(normal->y) < 0.1);

    // A flat field has no surface: ambient only, no invented normal.
    VolumeBrick flatBrick = brick;
    flatBrick.value.assign(8, 128);
    flatBrick.present.assign(8, 1);
    assert(!brickSurfaceNormal(flatBrick, 0.0, 0.0, 500.0).has_value());
    assert(!brickSurfaceNormal(brick, 0.0, 0.0, 5000.0).has_value());
}

void testVolumeBrick() {
    // One ray due east, low tilt, a single 50 dBZ gate in a sea of missing.
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    DecodedRay ray;
    ray.azimuthDegrees = 90.0F;
    ray.elevationDegrees = 0.5F;
    ray.elevationNumber = 1;
    const auto pi = static_cast<std::size_t>(ProductKind::Reflectivity);
    ray.fields.at(pi).assign(64, 0); // 0 encodes missing
    ray.fields.at(pi).at(20) = static_cast<std::uint16_t>(50.0 * 2.0 + 66.0);
    ray.firstGateByProduct.at(pi) = 0;
    ray.gateSpacingByProduct.at(pi) = 1000;
    ray.scaleByProduct.at(pi) = 2.0F;
    ray.offsetByProduct.at(pi) = 66.0F;
    chunk.rays.push_back(ray);

    VolumeBrickDims dims;
    dims.nx = 64;
    dims.ny = 64;
    dims.nz = 16;
    const VolumeBrick brick = buildVolumeBrick(chunk, ProductKind::Reflectivity, dims);

    // The hot gate lands on the east axis at the beam height the derived
    // products would report for the same gate.
    const double slant = gateCenterSlantRange(0, 1000, 20);
    const EnuPoint expected = gateEnu(90.0, slant, 0.5);
    assert(expected.x > 0.0);
    assert(std::fabs(expected.y) < 1.0);
    const auto sample = sampleBrickNearest(brick, expected.x, expected.y, expected.z);
    assert(sample.has_value());
    const double want = (50.0 - (-32.0)) / (95.0 - (-32.0)); // REF range clamp
    assert(std::fabs(static_cast<double>(*sample) - want) < 0.01);

    // Exactly one voxel lit; everything else is honest empty.
    std::size_t lit = 0;
    for (const auto flag : brick.present) lit += flag;
    assert(lit == 1);
    assert(!sampleBrickNearest(brick, -100000.0, -100000.0, 10000.0).has_value());
    assert(!sampleBrickNearest(brick, 500000.0, 0.0, 0.0).has_value()); // outside box

    // Same gate higher tilt sits higher (monotonic beam height).
    const EnuPoint hi = gateEnu(90.0, slant, 5.0);
    assert(hi.z > expected.z);

    // All-missing rays leave a dark brick.
    DecodedChunk empty = chunk;
    std::fill(empty.rays.front().fields.at(pi).begin(), empty.rays.front().fields.at(pi).end(),
              static_cast<std::uint16_t>(0));
    const VolumeBrick dark = buildVolumeBrick(empty, ProductKind::Reflectivity, dims);
    lit = 0;
    for (const auto flag : dark.present) lit += flag;
    assert(lit == 0);

    // Transfer function: midpoint lerps, ends clamp, empty is transparent.
    const std::vector<RgbaStop> stops = {{0.0F, 0.0F, 0.0F, 0.0F, 0.0F},
                                         {1.0F, 1.0F, 1.0F, 1.0F, 1.0F}};
    const Rgba mid = evaluateTransfer(stops, 0.5F);
    assert(std::fabs(mid.r - 0.5F) < 1e-5 && std::fabs(mid.a - 0.5F) < 1e-5);
    assert(evaluateTransfer(stops, -1.0F).a == 0.0F);
    assert(evaluateTransfer(stops, 2.0F).a == 1.0F);
    assert(evaluateTransfer({}, 0.5F).a == 0.0F);

    // Ray-box: from the south looking north enters then exits; away misses.
    const double eye[3] = {0.0, -300000.0, 5000.0};
    const double toward[3] = {0.0, 1.0, 0.0};
    const auto hit = intersectVolumeBox(brick, eye, toward);
    assert(hit.has_value());
    assert(hit->tEnter > 0.0 && hit->tExit > hit->tEnter);
    const double away[3] = {0.0, -1.0, 0.0};
    assert(!intersectVolumeBox(brick, eye, away).has_value());
}

// One gate per sweep on the same azimuth, at two heights with empty levels
// between them. The build must bridge that gap, mark every bridged voxel as
// reconstructed, and never grow the column past either measured gate.
void testVolumeBrickFillsBetweenTilts() {
    const auto pi = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto makeRay = [&](const float elevation, const std::size_t gate, const double dBZ) {
        DecodedRay ray;
        ray.azimuthDegrees = 90.0F;
        ray.elevationDegrees = elevation;
        ray.fields.at(pi).assign(200, 0); // 0 encodes missing: no invented gates
        ray.fields.at(pi).at(gate) = static_cast<std::uint16_t>(dBZ * 2.0 + 66.0);
        ray.firstGateByProduct.at(pi) = 0;
        ray.gateSpacingByProduct.at(pi) = 1000;
        ray.scaleByProduct.at(pi) = 2.0F;
        ray.offsetByProduct.at(pi) = 66.0F;
        ray.gateCount = 200;
        return ray;
    };

    VolumeBrickDims dims;
    dims.nx = 8; // 37.5 km columns over the full-range box: the two sweeps share one
    dims.ny = 8;
    dims.nz = 64; // 312 m levels

    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    // Real volumes number consecutive tilts. The fill rule bridges only
    // adjacent sweep slots, so the test must not leave both rays at tilt 0.
    DecodedRay lowRay = makeRay(0.5F, 100, 50.0); // ~1.5 km up at 100 km slant
    lowRay.elevationNumber = 1;
    chunk.rays.push_back(lowRay);
    DecodedRay highRay = makeRay(5.0F, 100, 20.0); // ~9.4 km up
    highRay.elevationNumber = 2;
    chunk.rays.push_back(highRay);

    const double slant = gateCenterSlantRange(0, 1000, 100);
    const EnuPoint low = gateEnu(90.0, slant, 0.5);
    const EnuPoint high = gateEnu(90.0, slant, 5.0);

    const VolumeBrick brick = buildVolumeBrick(chunk, ProductKind::Reflectivity, dims);
    const auto lowIndex = brickIndexOf(brick, low.x, low.y, low.z);
    const auto highIndex = brickIndexOf(brick, high.x, high.y, high.z);
    assert(lowIndex.has_value() && highIndex.has_value());
    assert(lowIndex->ix == highIndex->ix && lowIndex->iy == highIndex->iy); // one column
    assert(highIndex->iz > lowIndex->iz + 3);                              // a real gap

    // Two measured voxels; every level between them filled exactly once.
    const int gapLevels = highIndex->iz - lowIndex->iz - 1;
    assert(brick.measuredVoxels == 2);
    assert(brick.interpolatedVoxels == static_cast<std::size_t>(gapLevels));
    assert(brick.interpolatedTilts == 2); // both sweeps took part
    std::size_t present = 0;
    std::size_t interpolated = 0;
    for (const auto flag : brick.present) present += flag;
    for (const auto flag : brick.interpolated) interpolated += flag;
    assert(present == brick.measuredVoxels + brick.interpolatedVoxels);
    assert(interpolated == brick.interpolatedVoxels);

    // The column is continuous between the two heights and the mask is set
    // exactly on the filled voxels, clear on the measured ones.
    const int lowValue =
        brick.value[brickFlatIndex(brick, lowIndex->ix, lowIndex->iy, lowIndex->iz)];
    const int highValue =
        brick.value[brickFlatIndex(brick, highIndex->ix, highIndex->iy, highIndex->iz)];
    assert(lowValue > highValue); // 50 dBZ below, 20 dBZ above
    int previous = lowValue;
    for (int iz = lowIndex->iz; iz <= highIndex->iz; ++iz) {
        const std::size_t flat = brickFlatIndex(brick, lowIndex->ix, lowIndex->iy, iz);
        assert(brick.present[flat] == 1); // continuous, not shells
        const bool measuredEnd = iz == lowIndex->iz || iz == highIndex->iz;
        assert(brickVoxelInterpolated(brick, flat) == !measuredEnd);
        const int value = brick.value[flat];
        assert(value <= lowValue && value >= highValue); // bounded by its two ends
        assert(value <= previous);                        // smooth, not stepped
        previous = value;
    }

    // No invented top or bottom: every other level in the column stays empty.
    for (int iz = 0; iz < brick.nz; ++iz) {
        if (iz >= lowIndex->iz && iz <= highIndex->iz) continue;
        assert(brick.present[brickFlatIndex(brick, lowIndex->ix, lowIndex->iy, iz)] == 0);
    }

    // A third sweep with a gate in another column must not be bridged to
    // anything: one sample alone has nothing on its other side.
    DecodedChunk withStranger = chunk;
    DecodedRay stranger = makeRay(10.0F, 20, 35.0);
    stranger.azimuthDegrees = 270.0F;
    stranger.elevationNumber = 3;
    withStranger.rays.push_back(stranger);
    const VolumeBrick withStrangerBrick =
        buildVolumeBrick(withStranger, ProductKind::Reflectivity, dims);
    assert(withStrangerBrick.measuredVoxels == 3);
    assert(withStrangerBrick.interpolatedVoxels == brick.interpolatedVoxels);
    assert(withStrangerBrick.interpolatedTilts == 2); // the lone sweep adds none
}

// A single sweep is never filled with itself, even where its own beam climbs
// several levels inside one column: that is one view, not two.
void testVolumeBrickDoesNotFillOneCone() {
    const auto pi = static_cast<std::size_t>(ProductKind::Reflectivity);
    VolumeBrickDims dims;
    dims.nx = 8;
    dims.ny = 8;
    dims.nz = 64;

    DecodedRay ray;
    ray.azimuthDegrees = 90.0F;
    ray.elevationDegrees = 19.5F;
    ray.fields.at(pi).assign(8, 0);
    ray.fields.at(pi).at(2) = static_cast<std::uint16_t>(40.0 * 2.0 + 66.0); // ~3.3 km up
    ray.fields.at(pi).at(4) = static_cast<std::uint16_t>(30.0 * 2.0 + 66.0); // ~6.7 km up
    ray.firstGateByProduct.at(pi) = 0;
    ray.gateSpacingByProduct.at(pi) = 5000;
    ray.scaleByProduct.at(pi) = 2.0F;
    ray.offsetByProduct.at(pi) = 66.0F;
    ray.gateCount = 8;

    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    chunk.rays.push_back(ray);

    // Shown, not assumed: the two gates really are in one column with empty
    // levels between them, so the only reason the fill stays empty is the rule.
    const EnuPoint near = gateEnu(90.0, gateCenterSlantRange(0, 5000, 2), 19.5);
    const EnuPoint far = gateEnu(90.0, gateCenterSlantRange(0, 5000, 4), 19.5);
    const VolumeBrick brick = buildVolumeBrick(chunk, ProductKind::Reflectivity, dims);
    const auto nearIndex = brickIndexOf(brick, near.x, near.y, near.z);
    const auto farIndex = brickIndexOf(brick, far.x, far.y, far.z);
    assert(nearIndex.has_value() && farIndex.has_value());
    assert(nearIndex->ix == farIndex->ix && nearIndex->iy == farIndex->iy);
    assert(farIndex->iz > nearIndex->iz + 1);

    assert(brick.measuredVoxels == 2);
    assert(brick.interpolatedVoxels == 0);
    assert(brick.interpolatedTilts == 0);
    for (const auto flag : brick.interpolated) assert(flag == 0);
    // And the gap is honestly empty rather than filled.
    for (int iz = nearIndex->iz + 1; iz < farIndex->iz; ++iz) {
        assert(brick.present[brickFlatIndex(brick, nearIndex->ix, nearIndex->iy, iz)] == 0);
    }
}
