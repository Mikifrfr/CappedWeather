#include "core_tests_harness.hpp"


void testRadarGeometry() {
    const auto east = destinationPoint({0.0, 0.0}, 90.0, 100000.0);
    assert(std::abs(east.latitude) < 0.001);
    assert(std::abs(east.longitude - 0.8993) < 0.002);
    const auto inverse = rangeAndBearing({0.0, 0.0}, east);
    assert(std::abs(inverse.distanceMeters - 100000.0) < 1.0);
    assert(std::abs(inverse.bearingDegrees - 90.0) < 0.01);
    const auto beam = standardBeamGeometry(100000.0, 0.5);
    assert(beam.heightAboveRadarMeters > 1400.0 && beam.heightAboveRadarMeters < 1550.0);
    assert(std::abs(slantRangeForSurfaceDistance(beam.surfaceDistanceMeters, 0.5) - 100000.0) < 0.1);
    assert(gateCenterSlantRange(-375, 250, 0) == -375.0);
    assert(gateCenterSlantRange(-375, 250, 2) == 125.0);
    assert(gateIndexForSlantRange(5000.0, 5000, 1000, 32).value() == 0);
    assert(gateIndexForSlantRange(6000.0, 5000, 1000, 32).value() == 1);
    assert(gateIndexForSlantRange(5490.0, 5000, 1000, 32).value() == 0);
    assert(gateIndexForSlantRange(5510.0, 5000, 1000, 32).value() == 1);
    assert(!gateIndexForSlantRange(5000.0, 5000, 0, 32).has_value());
}

void testScanDiagnostics() {
    DecodedChunk chunk;
    for (const float azimuth : {0.0F, 90.0F, 180.0F, 270.0F}) {
        DecodedRay ray;
        ray.azimuthDegrees = azimuth;
        ray.elevationNumber = 1;
        const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
        ray.fields.at(index).assign(100, 80);
        ray.gateSpacingByProduct.at(index) = 250;
        chunk.rays.push_back(std::move(ray));
    }
    const auto diagnostics = analyzeScan(chunk, ProductKind::Reflectivity, 1);
    assert(diagnostics.rayCount == 4);
    assert(diagnostics.tiltCount == 1);
    assert(std::abs(diagnostics.largestAzimuthGapDegrees - 90.0) < 0.01);
    assert(std::abs(diagnostics.maximumRangeMeters - 24875.0) < 0.01);
}

void testBrightBand() {
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (int step = 0; step < 120; ++step) {
        const float azimuth = static_cast<float>(step * 3);
        chunk.rays.push_back(syntheticBrightBandRay(azimuth, 1, 1.5F));
        chunk.rays.push_back(syntheticBrightBandRay(azimuth, 2, 3.0F));
    }
    const auto estimate = estimateBrightBand(chunk, 300.0, {});
    assert(estimate.valid);
    assert(estimate.quality == BrightBandQuality::Good);
    assert(std::abs(estimate.heightMslMeters - 3000.0) < 300.0);
    assert(estimate.azimuthCoverageDegrees > 340.0);
    // Clean air (no dip) has no melting level.
    {
        DecodedChunk clean;
        clean.radarId = "KTLX";
        clean.rays.push_back(syntheticBrightBandRay(90.0F, 1, 1.5F));
        for (auto& value : clean.rays.back().fields.at(
                 static_cast<std::size_t>(ProductKind::CorrelationCoefficient)))
            value = static_cast<std::uint16_t>(995);
        const auto none = estimateBrightBand(clean, 300.0, {});
        assert(!none.valid && none.quality == BrightBandQuality::Invalid);
    }
    // Convective-only echo (REF 55 everywhere) is excluded by the REF
    // window, even with a CC dip present.
    {
        DecodedChunk convective = chunk;
        for (auto& ray : convective.rays) {
            auto& ref = ray.fields.at(static_cast<std::size_t>(ProductKind::Reflectivity));
            std::fill(ref.begin(), ref.end(), static_cast<std::uint16_t>(55 * 2 + 66));
        }
        const auto none = estimateBrightBand(convective, 300.0, {});
        assert(!none.valid);
    }
    // Narrow-sector data cannot be Good, however clean the ring.
    {
        DecodedChunk sector;
        sector.radarId = "KTLX";
        for (int step = 0; step < 10; ++step)
            sector.rays.push_back(
                syntheticBrightBandRay(static_cast<float>(step * 3), 1, 1.5F));
        const auto narrow = estimateBrightBand(sector, 300.0, {});
        assert(narrow.quality != BrightBandQuality::Good);
    }
}

void testBunkers() {
    // Uniform westerly flow (u=10 everywhere): zero shear, motion = mean.
    {
        const std::vector<VadLevel> levels = {
            syntheticVadLevel(500.0, 10.0, 0.0), syntheticVadLevel(1500.0, 10.0, 0.0),
            syntheticVadLevel(4500.0, 10.0, 0.0), syntheticVadLevel(5500.0, 10.0, 0.0)};
        const auto motion = estimateBunkersMotion(levels, 300.0, {});
        assert(motion.valid && motion.weakShear);
        assert(motion.quality == VadQuality::Good);
        assert(std::abs(motion.shearMagnitudeMps) < 0.01);
        assert(std::abs(motion.meanSpeedMps - 10.0) < 0.01);
        assert(std::abs(motion.meanFromDegrees - 270.0) < 0.5);
        assert(std::abs(motion.rightSpeedMps - 10.0) < 0.01);
    }
    // Sheared flow (5 m/s low, 20 m/s high, both westerly): mean 12.5 m/s,
    // shear 15 m/s east, right-mover deviated 7.5 south of the mean.
    {
        const std::vector<VadLevel> levels = {
            syntheticVadLevel(500.0, 5.0, 0.0), syntheticVadLevel(1500.0, 5.0, 0.0),
            syntheticVadLevel(4500.0, 20.0, 0.0), syntheticVadLevel(5500.0, 20.0, 0.0)};
        const auto motion = estimateBunkersMotion(levels, 300.0, {});
        assert(motion.valid && !motion.weakShear);
        assert(std::abs(motion.shearMagnitudeMps - 15.0) < 0.01);
        assert(std::abs(motion.meanSpeedMps - 12.5) < 0.01);
        assert(std::abs(motion.rightSpeedMps - 14.58) < 0.05);
        assert(std::abs(motion.rightFromDegrees - 301.0) < 1.0);
        // Left mover mirrors across the mean wind.
        assert(std::abs(motion.leftSpeedMps - 14.58) < 0.05);
        assert(std::abs(motion.leftFromDegrees - 239.0) < 1.0);
    }
    // Lower half missing: no shear, no motion.
    {
        const std::vector<VadLevel> levels = {syntheticVadLevel(4500.0, 20.0, 0.0),
                                              syntheticVadLevel(5500.0, 20.0, 0.0)};
        assert(!estimateBunkersMotion(levels, 300.0, {}).valid);
    }
    // Poor rows steer nothing: all-Poor profile is invalid.
    {
        const std::vector<VadLevel> levels = {
            syntheticVadLevel(500.0, 10.0, 0.0, 200, VadQuality::Poor),
            syntheticVadLevel(4500.0, 10.0, 0.0, 200, VadQuality::Poor)};
        assert(!estimateBunkersMotion(levels, 300.0, {}).valid);
    }
    // Two qualifying levels still give a Marginal motion.
    {
        const std::vector<VadLevel> levels = {syntheticVadLevel(1000.0, 10.0, 0.0),
                                              syntheticVadLevel(5000.0, 10.0, 0.0)};
        const auto motion = estimateBunkersMotion(levels, 300.0, {});
        assert(motion.valid && motion.quality == VadQuality::Marginal);
    }
}

void testSrh() {
    // Zero SRH: uniform flow equal to storm motion, every (V-C) vanishes.
    {
        const std::vector<VadLevel> levels = {
            syntheticVadLevel(400.0, 10.0, 0.0), syntheticVadLevel(1000.0, 10.0, 0.0),
            syntheticVadLevel(1300.0, 10.0, 0.0), syntheticVadLevel(1800.0, 10.0, 0.0),
            syntheticVadLevel(2800.0, 10.0, 0.0), syntheticVadLevel(3300.0, 10.0, 0.0)};
        BunkersMotion motion;
        motion.valid = true;
        motion.weakShear = true;
        motion.meanFromDegrees = 270.0;
        motion.meanSpeedMps = 10.0;
        motion.quality = VadQuality::Good;
        const auto srh = estimateSrh(levels, motion, 300.0, {});
        assert(srh.valid && srh.srh01Valid && srh.srh03Valid);
        assert(srh.quality == VadQuality::Good);
        assert(std::abs(srh.srh01M2PerS2) < 0.01);
        assert(std::abs(srh.srh03M2PerS2) < 0.01);
    }
    // Curved hodograph: linear speed shear u = 10 + 0.005*z with an
    // off-line right-mover c = (12.5, -7.5). Rows at 1000 m and 3000 m AGL
    // keep both nominal layers complete; closed form per pair is
    // -cy * du = 7.5 * du, giving SRH01 = 28.2 and SRH03 = 103.3.
    {
        const std::vector<VadLevel> levels = {
            syntheticVadLevel(550.0, 11.25, 0.0), syntheticVadLevel(1050.0, 13.75, 0.0),
            syntheticVadLevel(1300.0, 15.0, 0.0), syntheticVadLevel(1800.0, 17.5, 0.0),
            syntheticVadLevel(2800.0, 22.5, 0.0), syntheticVadLevel(3300.0, 25.0, 0.0)};
        BunkersMotion motion;
        motion.valid = true;
        motion.weakShear = false;
        motion.rightFromDegrees = 301.0;
        motion.rightSpeedMps = 14.58;
        motion.quality = VadQuality::Good;
        const auto srh = estimateSrh(levels, motion, 300.0, {});
        assert(srh.valid && srh.srh01Valid && srh.srh03Valid);
        assert(srh.quality == VadQuality::Good);
        assert(std::abs(srh.srh01M2PerS2 - 28.2) < 1.5);
        assert(std::abs(srh.srh03M2PerS2 - 103.3) < 3.0);
    }
    // Single row: no pair, no helicity.
    {
        const std::vector<VadLevel> levels = {syntheticVadLevel(500.0, 10.0, 0.0)};
        BunkersMotion motion;
        motion.valid = true;
        motion.weakShear = true;
        motion.meanFromDegrees = 270.0;
        motion.meanSpeedMps = 10.0;
        assert(!estimateSrh(levels, motion, 300.0, {}).valid);
    }
    // No storm motion, no SRH.
    {
        const std::vector<VadLevel> levels = {syntheticVadLevel(500.0, 10.0, 0.0),
                                              syntheticVadLevel(1500.0, 10.0, 0.0)};
        assert(!estimateSrh(levels, BunkersMotion{}, 300.0, {}).valid);
    }
    // Two shallow rows: 0-1 km Marginal without the 0-3 km layer.
    {
        const std::vector<VadLevel> levels = {syntheticVadLevel(500.0, 10.0, 0.0),
                                              syntheticVadLevel(1100.0, 12.0, 0.0)};
        BunkersMotion motion;
        motion.valid = true;
        motion.weakShear = true;
        motion.meanFromDegrees = 270.0;
        motion.meanSpeedMps = 11.0;
        const auto srh = estimateSrh(levels, motion, 300.0, {});
        assert(srh.valid && srh.srh01Valid && !srh.srh03Valid);
        assert(srh.quality == VadQuality::Marginal);
    }
}

void testSounding() {
    // SRH parity: the same sheared hodograph through sounding levels must
    // integrate identically to the VAD path (18.75 / 84.38 closed form).
    // Sounding winds ride knots + FROM degrees; heights go MSL with the
    // first level as the AGL anchor.
    {
        Sounding sounding;
        sounding.stationId = "KOUN";
        sounding.validEpochSeconds = 1000;
        const double winds[][3] = {
            {550.0, 11.25, 0.0}, {1050.0, 13.75, 0.0}, {1550.0, 15.0, 0.0},
            {1800.0, 17.5, 0.0}, {2800.0, 22.5, 0.0}, {3550.0, 25.0, 0.0}};
        for (const auto& [msl, u, v] : winds) {
            SoundingLevel level;
            level.heightMslMeters = msl;
            level.tempCelsius = 10.0;
            // u/vwesterly-equivalent: FROM 270 at the matching speed.
            const double speed = std::hypot(u, v);
            level.directionFromDegrees =
                std::fmod(std::atan2(-u, -v) * 180.0 / 3.14159265358979323846 + 360.0, 360.0);
            level.speedKnots = speed / 0.5144444444444445;
            sounding.levels.push_back(level);
        }
        const auto points = soundingWindPoints(sounding);
        assert(points.size() == 6);
        assert(std::abs(points.front().aglMeters - 0.0) < 0.01);
        assert(std::abs(points.back().aglMeters - 3000.0) < 0.01);
        BunkersMotion motion;
        motion.valid = true;
        motion.weakShear = false;
        motion.rightFromDegrees = 301.0;
        motion.rightSpeedMps = 14.58;
        motion.quality = VadQuality::Good;
        double cx = 0.0, cy = 0.0;
        assert(resolveStormMotionUv(motion, cx, cy));
        const auto srh = integrateSrhPoints(points, cx, cy, {});
        assert(srh.valid && srh.srh01Valid && srh.srh03Valid);
        assert(srh.quality == VadQuality::Good);
        assert(std::abs(srh.srh01M2PerS2 - 28.2) < 1.5);
        assert(std::abs(srh.srh03M2PerS2 - 103.3) < 3.0);
    }
    // Windless levels never steer: null winds are skipped, not zeroed.
    {
        Sounding sounding;
        SoundingLevel calm;
        calm.heightMslMeters = 500.0;
        calm.tempCelsius = 10.0;
        sounding.levels.push_back(calm);
        SoundingLevel windy;
        windy.heightMslMeters = 1000.0;
        windy.tempCelsius = 8.0;
        windy.directionFromDegrees = 270.0;
        windy.speedKnots = 20.0;
        sounding.levels.push_back(windy);
        const auto points = soundingWindPoints(sounding);
        assert(points.size() == 1);
        assert(std::abs(points.front().aglMeters - 500.0) < 0.01);
    }
    // Freezing level: linear interpolation of the first upward crossing.
    {
        Sounding sounding;
        const double profile[][2] = {{500.0, 5.0}, {1500.0, 2.0}, {2500.0, -2.0}, {3500.0, -6.0}};
        for (const auto& [msl, temp] : profile) {
            SoundingLevel level;
            level.heightMslMeters = msl;
            level.tempCelsius = temp;
            sounding.levels.push_back(level);
        }
        // Crosses between 1500 (2 C) and 2500 (-2 C): 2000 m.
        assert(std::abs(soundingFreezingLevelMsl(sounding) - 2000.0) < 0.01);
    }
    // Never crosses: NaN, never a guess. All-below-freezing included.
    {
        Sounding warm;
        SoundingLevel a;
        a.heightMslMeters = 500.0;
        a.tempCelsius = 10.0;
        SoundingLevel b;
        b.heightMslMeters = 1500.0;
        b.tempCelsius = 5.0;
        warm.levels = {a, b};
        assert(std::isnan(soundingFreezingLevelMsl(warm)));
        Sounding cold;
        SoundingLevel c;
        c.heightMslMeters = 500.0;
        c.tempCelsius = -5.0;
        SoundingLevel d;
        d.heightMslMeters = 1500.0;
        d.tempCelsius = -10.0;
        cold.levels = {c, d};
        assert(std::isnan(soundingFreezingLevelMsl(cold)));
        Sounding empty;
        assert(std::isnan(soundingFreezingLevelMsl(empty)));
        assert(soundingWindPoints(empty).empty());
    }
}

void testLambert() {
    // HRRR conic: tangent at 25 N, meridian 265 E, GRS-ish sphere 6371229 m.
    LambertConformal hrrr{25.0, 265.0, 25.0, 25.0, 6371229.0};
    // Origin maps to the apex offset (0, 0) and back.
    const auto origin = lambertForward(hrrr, -95.0, 25.0);
    assert(std::abs(origin.xMeters) < 1e-6 && std::abs(origin.yMeters) < 1e-6);
    const auto back = lambertInverse(hrrr, 0.0, 0.0);
    assert(std::abs(back.longitudeDeg + 95.0) < 1e-9);
    assert(std::abs(back.latitudeDeg - 25.0) < 1e-9);
    // Mirror symmetry about the central meridian.
    const auto east = lambertForward(hrrr, -90.0, 35.0);
    const auto west = lambertForward(hrrr, -100.0, 35.0);
    assert(std::abs(east.xMeters + west.xMeters) < 1e-6);
    assert(std::abs(east.yMeters - west.yMeters) < 1e-6);
    // Round trip over the CONUS domain to sub-micron degrees.
    for (double lat = 25.0; lat <= 50.0; lat += 2.5) {
        for (double lon = -125.0; lon <= -65.0; lon += 2.5) {
            const auto projected = lambertForward(hrrr, lon, lat);
            const auto unprojected = lambertInverse(hrrr, projected.xMeters, projected.yMeters);
            assert(std::abs(unprojected.longitudeDeg - lon) < 1e-9);
            assert(std::abs(unprojected.latitudeDeg - lat) < 1e-9);
        }
    }
    // NaN in, NaN out; degenerate sphere fails closed.
    const auto bad = lambertForward(hrrr, std::numeric_limits<double>::quiet_NaN(), 35.0);
    assert(std::isnan(bad.xMeters) && std::isnan(bad.yMeters));
    LambertConformal flat = hrrr;
    flat.earthRadiusMeters = 0.0;
    const auto flatOut = lambertForward(flat, -95.0, 35.0);
    assert(std::isnan(flatOut.xMeters));
    const auto flatBack = lambertInverse(flat, 1000.0, 1000.0);
    assert(std::isnan(flatBack.longitudeDeg));
}

void testHrrrFixture() {
    if (!hrrrReaderAvailable()) return;
#ifdef CAPPEDWEATHER_EXPECT_NETCDF
    assert(hrrrReaderAvailable());
#endif
    const auto path = fixturePath("hrrr_refc_ok.nc");
    assert(!path.empty());
    const auto frame = readHrrrRefc(path);
    assert(frame.has_value());
    assert(frame->nx == 223 && frame->ny == 183);
    assert(frame->reflectivityDbz.size() == 223 * 183);
    assert(std::abs(frame->dxKm - 2.54) < 0.01 && std::abs(frame->dyKm - 2.54) < 0.01);
    assert(std::abs(frame->projection.latitudeOriginDeg - 25.0) < 1e-9);
    assert(std::abs(frame->projection.longitudeMeridianEastDeg - 265.0) < 1e-9);
    assert(std::abs(frame->projection.firstParallelDeg - 25.0) < 1e-9);
    assert(std::abs(frame->projection.earthRadiusMeters - 6371229.0) < 1.0);
    // Requested bbox was 33-37 N, 100-94 W: the grid must cover it (NCSS
    // snaps outward by an unspecified margin, so assert coverage with a
    // 0.2-degree skirt, not corner coincidence). Orientation-free: every
    // grid corner inverse-projects inside the skirted box.
    const double gridX[2] = {frame->x0Km, frame->x0Km + (frame->nx - 1) * frame->dxKm};
    const double gridY[2] = {frame->y0Km, frame->y0Km + (frame->ny - 1) * frame->dyKm};
    for (const double gx : gridX) {
        for (const double gy : gridY) {
            const auto corner =
                lambertInverse(frame->projection, gx * 1000.0, gy * 1000.0);
            assert(std::isfinite(corner.latitudeDeg) && std::isfinite(corner.longitudeDeg));
            assert(corner.latitudeDeg > 33.0 - 0.2 && corner.latitudeDeg < 37.0 + 0.2);
            assert(corner.longitudeDeg > -100.0 - 0.2 && corner.longitudeDeg < -94.0 + 0.2);
        }
    }
    // And the requested corners land on the grid plane within one skirt of
    // some grid edge: forward maps the bbox into the grid extent.
    const double requestCorners[4][2] = {{33.0, -100.0}, {33.0, -94.0},
                                         {37.0, -100.0}, {37.0, -94.0}};
    const double minGx = std::min(gridX[0], gridX[1]);
    const double maxGx = std::max(gridX[0], gridX[1]);
    const double minGy = std::min(gridY[0], gridY[1]);
    const double maxGy = std::max(gridY[0], gridY[1]);
    for (const auto& [cornerLat, cornerLon] : requestCorners) {
        const auto projected = lambertForward(frame->projection, cornerLon, cornerLat);
        const double px = projected.xMeters / 1000.0;
        const double py = projected.yMeters / 1000.0;
        assert(px > minGx - 15.0 && px < maxGx + 15.0);
        assert(py > minGy - 15.0 && py < maxGy + 15.0);
    }
    // Valid time decodes: 13Z on 2026-10-10 (1791637200 UTC, base
    // 2026-10-07T00:00Z plus the file's 85 h time step).
    assert(frame->validEpochSeconds == 1791637200LL);
    // Quiet morning box: every gate reads the -10 dB floor, all finite
    // after fill handling (no NaN leaks, no phantom echo).
    for (const float value : frame->reflectivityDbz) {
        assert(std::isfinite(value));
        assert(value < -9.0F);
    }
    // Garbage fails closed.
    assert(!readHrrrRefc("tests/fixtures/does-not-exist.nc").has_value());
}

void testFixedGrid() {
    // GOES-18/West geometry straight from the fixture's projection record.
    GoesFixedGrid west{35786023.0, 6378137.0, 6356752.31414, -137.0};
    // Subpoint maps to the grid origin and back.
    const auto origin = goesFixedForward(west, -137.0, 0.0);
    assert(std::abs(origin.xRadians) < 1e-9 && std::abs(origin.yRadians) < 1e-9);
    const auto back = goesFixedInverse(west, 0.0, 0.0);
    assert(std::abs(back.longitudeDeg + 137.0) < 1e-6);
    assert(std::abs(back.latitudeDeg) < 1e-6);
    // Mirror symmetry about the subpoint meridian.
    const auto east = goesFixedForward(west, -130.0, 35.0);
    const auto wside = goesFixedForward(west, -144.0, 35.0);
    assert(std::abs(east.xRadians + wside.xRadians) < 1e-9);
    assert(std::abs(east.yRadians - wside.yRadians) < 1e-6);
    // Round trip over the West scene and over CONUS under East. Tolerance
    // is 0.01 deg (10x the measured 1-3e-3 worst case at high-latitude
    // limb corners; interior round-trips to 1e-9). Longitudes compare
    // wrap-aware so the Aleutian dateline stays quiet.
    const auto wrapDiff = [](double a, double b) {
        double delta = std::fmod(a - b + 540.0, 360.0) - 180.0;
        return std::abs(delta);
    };
    for (double lat = 15.0; lat <= 50.0; lat += 2.5) {
        for (double lon = -170.0; lon <= -100.0; lon += 2.5) {
            const auto projected = goesFixedForward(west, lon, lat);
            const auto unprojected = goesFixedInverse(west, projected.xRadians, projected.yRadians);
            assert(wrapDiff(unprojected.longitudeDeg, lon) < 1e-2);
            assert(std::abs(unprojected.latitudeDeg - lat) < 1e-2);
        }
    }
    // Same code path under GOES-19/East (the app default bucket).
    GoesFixedGrid eastGrid{35786023.0, 6378137.0, 6356752.31414, -75.2};
    for (double lat = 20.0; lat <= 50.0; lat += 2.5) {
        for (double lon = -125.0; lon <= -65.0; lon += 2.5) {
            const auto projected = goesFixedForward(eastGrid, lon, lat);
            const auto unprojected =
                goesFixedInverse(eastGrid, projected.xRadians, projected.yRadians);
            assert(wrapDiff(unprojected.longitudeDeg, lon) < 1e-2);
            assert(std::abs(unprojected.latitudeDeg - lat) < 1e-2);
        }
    }
    const auto norman = goesFixedForward(eastGrid, -97.44, 35.22);
    const auto normanBack = goesFixedInverse(eastGrid, norman.xRadians, norman.yRadians);
    assert(wrapDiff(normanBack.longitudeDeg, -97.44) < 1e-2);
    assert(std::abs(normanBack.latitudeDeg - 35.22) < 1e-2);
    // Off-limb sight lines fail closed, never clamped to the disc edge.
    const auto limb = goesFixedInverse(west, 0.3, 0.3);
    assert(std::isnan(limb.longitudeDeg) && std::isnan(limb.latitudeDeg));
    // NaN in, NaN out; degenerate ellipsoid fails closed.
    const auto bad = goesFixedForward(west, std::numeric_limits<double>::quiet_NaN(), 35.0);
    assert(std::isnan(bad.xRadians) && std::isnan(bad.yRadians));
    GoesFixedGrid flat = west;
    flat.semiMinorMeters = 0.0;
    const auto flatOut = goesFixedForward(flat, -137.0, 20.0);
    assert(std::isnan(flatOut.xRadians));
    const auto flatBack = goesFixedInverse(flat, 0.01, 0.01);
    assert(std::isnan(flatBack.longitudeDeg));
}

void testGoesFixture() {
    if (!goesReaderAvailable()) return;
#ifdef CAPPEDWEATHER_EXPECT_NETCDF
    assert(goesReaderAvailable());
#endif
    const auto path = fixturePath("goes13_ok.nc");
    assert(!path.empty());
    const auto frame = readGoesRad(path);
    assert(frame.has_value());
    assert(frame->nx == 250 && frame->ny == 150);
    assert(frame->brightnessCelsius.size() == 250 * 150);
    assert(frame->channel == 13);
    assert(std::abs(frame->grid.subpointLongitudeDeg + 137.0) < 1e-9);
    assert(std::abs(frame->grid.perspectiveHeightMeters - 35786023.0) < 1.0);
    // Absolute placement against the file's own `geospatial_lat_lon_extent`
    // record (west 175.62E, north 53.5, east -89.62, south 14.57, center
    // -137/29.97): grid corners land on those bounds to 1 deg, which a
    // spherical-`a` got wrong by 20 deg. y runs north-down in storage, so
    // row 0 is the north edge; longitudes compare wrap-aware.
    const double cornerLon[2][2] = {{175.63, -90.21}, {-161.59, -112.6}};
    const double cornerLat[2][2] = {{53.5, 53.44}, {14.98, 14.98}};
    for (std::size_t iy = 0; iy < 2; ++iy) {
        for (std::size_t ix = 0; ix < 2; ++ix) {
            const double gx = (ix == 0) ? frame->x0Radians
                                        : frame->x0Radians + (frame->nx - 1) * frame->dxRadians;
            const double gy = (iy == 0) ? frame->y0Radians
                                        : frame->y0Radians + (frame->ny - 1) * frame->dyRadians;
            const auto corner = goesFixedInverse(frame->grid, gx, gy);
            assert(std::isfinite(corner.latitudeDeg) && std::isfinite(corner.longitudeDeg));
            double lonDelta = std::fmod(corner.longitudeDeg - cornerLon[iy][ix] + 540.0, 360.0);
            lonDelta -= 180.0;
            assert(std::abs(lonDelta) < 1.0);
            assert(std::abs(corner.latitudeDeg - cornerLat[iy][ix]) < 1.0);
        }
    }
    // Scan-start time: 2026-10-10 15:02:38Z (J2000 seconds + 946728000).
    assert(frame->validEpochSeconds == 1791644558LL);
    // Live afternoon scene: real BT spread (cold tops near -53 C, warm
    // ground near +25 C), median near +12 C, spot gate near +6.9 C.
    // Tolerances are loose (float32 Planck math), the shape is the contract.
    float finiteMin = std::numeric_limits<float>::infinity();
    float finiteMax = -std::numeric_limits<float>::infinity();
    double sum = 0.0;
    std::size_t finite = 0;
    for (const float value : frame->brightnessCelsius) {
        if (!std::isfinite(value)) continue;
        finiteMin = std::min(finiteMin, value);
        finiteMax = std::max(finiteMax, value);
        sum += value;
        ++finite;
    }
    assert(finite == 250 * 150);
    assert(finiteMin > -60.0F && finiteMin < -45.0F);
    assert(finiteMax > 20.0F && finiteMax < 30.0F);
    assert(sum / finite > 5.0 && sum / finite < 20.0);
    assert(std::abs(frame->brightnessCelsius[75 * 250 + 125] - 6.9F) < 1.0F);
    // Garbage fails closed.
    assert(!readGoesRad("tests/fixtures/does-not-exist.nc").has_value());
}

void testGoes08Fixture() {
    // Water-vapor twin of the C13 contract: band 8 from GOES-19/East,
    // uint16 counts in int16 containers plus out-of-range strays, so this
    // exercises the _Unsigned reinterpretation and the valid_range gate
    // the C13 fixture never touches.
    if (!goesReaderAvailable()) return;
    const auto path = fixturePath("goes08_ok.nc");
    assert(!path.empty());
    const auto frame = readGoesRad(path);
    assert(frame.has_value());
    assert(frame->nx == 250 && frame->ny == 150);
    assert(frame->brightnessCelsius.size() == 250 * 150);
    assert(frame->channel == 8);
    assert(std::abs(frame->grid.subpointLongitudeDeg + 75.0) < 1e-9);
    assert(frame->validEpochSeconds == 1791644556LL);
    // Upper-tropospheric water vapor: cold throughout (-78..-18 C,
    // median near -36 C), 500 off-disc gates NaN, spot gate near -30 C.
    std::size_t finite = 0;
    float finiteMin = std::numeric_limits<float>::infinity();
    float finiteMax = -std::numeric_limits<float>::infinity();
    double sum = 0.0;
    for (const float value : frame->brightnessCelsius) {
        if (!std::isfinite(value)) continue;
        ++finite;
        finiteMin = std::min(finiteMin, value);
        finiteMax = std::max(finiteMax, value);
        sum += value;
    }
    assert(finite == 37000);
    assert(finiteMin > -85.0F && finiteMin < -70.0F);
    assert(finiteMax > -25.0F && finiteMax < -10.0F);
    assert(sum / finite > -45.0 && sum / finite < -25.0);
    assert(std::abs(frame->brightnessCelsius[75 * 250 + 125] - -30.11F) < 0.5F);
}

void testMosaicFrame() {
    // Filename clock: n0q_202610101730.png is 2026-10-10 17:30Z (1791653400).
    // Full keys, query suffixes, and garbage behave.
    assert(parseMosaicTime("n0q_202610101730.png") == 1791653400LL);
    assert(parseMosaicTime("GIS/uscomp/n0q_202610101730.png?x=1") == 1791653400LL);
    assert(!parseMosaicTime("n0q_2026101017.png").has_value());
    assert(!parseMosaicTime("n0q_202613011730.png").has_value());
    assert(!parseMosaicTime("n0r_202610101730.png").has_value());
    assert(!parseMosaicTime("").has_value());
    // Live world file: 0.005 deg pixels, UL (-126, 50).
    const std::string world("0.005\n0.0\n0.0\n-0.005\n-126.0\n50.0\n");
    const auto grid = parseWorldFile(world, 12200, 5400);
    assert(grid.has_value());
    assert(grid->nx == 12200 && grid->ny == 5400);
    assert(std::abs(grid->degreesPerPixelX - 0.005) < 1e-12);
    assert(std::abs(grid->degreesPerPixelY + 0.005) < 1e-12);
    assert(std::abs(grid->westLongitude + 126.0) < 1e-12);
    assert(std::abs(grid->northLatitude - 50.0) < 1e-12);
    // Corners land on the documented domain (126 W..65 W, 50 N..23 N).
    double lon = 0.0, lat = 0.0;
    mosaicCellLonLat(*grid, 0, 0, lon, lat);
    assert(std::abs(lon + 125.9975) < 1e-9 && std::abs(lat - 49.9975) < 1e-9);
    mosaicCellLonLat(*grid, 12199, 5399, lon, lat);
    assert(std::abs(lon + 65.0025) < 1e-6 && std::abs(lat - 23.0025) < 1e-6);
    // Rotated worlds, north-up flips, and degenerate sizes fail closed.
    assert(!parseWorldFile("0.005\n0.1\n0.0\n-0.005\n-126.0\n50.0\n", 100, 100).has_value());
    assert(!parseWorldFile("0.005\n0.0\n0.0\n0.005\n-126.0\n50.0\n", 100, 100).has_value());
    assert(!parseWorldFile(world, 0, 100).has_value());
    assert(!parseWorldFile("junk", 100, 100).has_value());
    mosaicCellLonLat(*grid, 12200, 0, lon, lat);
    assert(std::isnan(lon) && std::isnan(lat));
}

void testVadProfile() {
    // Known wind: 10 m/s east + 5 m/s north. Vr(az) = (u sin + v cos) cos(el).
    // True speed hypot(10,5) = 11.18; toward = atan2(10,5) = 63.4, FROM = 243.4.
    constexpr double kWindU = 10.0;
    constexpr double kWindV = 5.0;
    DecodedChunk chunk;
    chunk.radarId = "KTLX";
    for (int step = 0; step < 36; ++step) {
        const double azimuth = step * 10.0;
        const double azimuthRad = azimuth * 3.14159265358979323846 / 180.0;
        const double radial =
            (kWindU * std::sin(azimuthRad) + kWindV * std::cos(azimuthRad)) * std::cos(0.5 * 3.14159265358979323846 / 180.0);
        chunk.rays.push_back(syntheticVadRay(static_cast<float>(azimuth), 1, 0.5F, radial));
    }
    for (int step = 0; step < 36; ++step) {
        const double azimuth = step * 10.0;
        const double azimuthRad = azimuth * 3.14159265358979323846 / 180.0;
        const double radial =
            (kWindU * std::sin(azimuthRad) + kWindV * std::cos(azimuthRad)) * std::cos(15.0 * 3.14159265358979323846 / 180.0);
        chunk.rays.push_back(syntheticVadRay(static_cast<float>(azimuth), 2, 15.0F, radial));
    }
    const auto dealiased = processVelocity(chunk, {VelocityProcessingMode::Native, 25.0, 0.0, 0.0});
    const auto levels = fitVadProfile(chunk, dealiased, 300.0);
    assert(levels.size() == 2);
    for (const auto& level : levels) {
        assert(level.quality == VadQuality::Good);
        assert(level.gateCount == 720);
        assert(std::abs(level.speedMetersPerSecond - 11.18) < 0.3);
        assert(std::abs(level.directionFromDegrees - 243.4) < 2.0);
        assert(level.azimuthCoverageDegrees > 340.0);
        assert(level.rmseMetersPerSecond < 1.0);
    }
    // Height separates the tilts: low tilt near the radar level, 15-degree
    // tilt kilometres up. Catches a forgotten /cos(elevation) or a height
    // mixup between tilts.
    assert(levels[0].heightMslMeters < 3000.0);
    assert(levels[1].heightMslMeters > 4000.0);
    // Fail-closed inputs produce no output, never phantoms.
    assert(fitVadProfile(DecodedChunk{}, ProcessedVelocity{}).empty());
    assert(fitVadProfile(chunk, ProcessedVelocity{}).empty());
    // Single-ray tilt: degenerate azimuth spread goes singular, which must
    // surface as one Invalid row, not a phantom wind and not a dropped tilt.
    {
        DecodedChunk single;
        single.radarId = "KTLX";
        single.rays.push_back(syntheticVadRay(90.0F, 1, 0.5F, 8.0));
        // Widen the single ray so the gate-count guard cannot mask the
        // singular-matrix path.
        single.rays.back().fields.at(static_cast<std::size_t>(ProductKind::Velocity)).assign(64, 2016);
        const auto singleDealiased =
            processVelocity(single, {VelocityProcessingMode::Native, 25.0, 0.0, 0.0});
        const auto singleLevels = fitVadProfile(single, singleDealiased, 0.0);
        assert(singleLevels.size() == 1);
        assert(singleLevels.front().quality == VadQuality::Invalid);
    }
    // All-missing tilt: no usable gates, no row at all.
    {
        DecodedChunk missing;
        missing.radarId = "KTLX";
        DecodedRay ray;
        ray.azimuthDegrees = 0.0F;
        ray.elevationNumber = 1;
        ray.elevationDegrees = 0.5F;
        ray.fields.at(static_cast<std::size_t>(ProductKind::Velocity)).assign(20, 0);
        missing.rays.push_back(ray);
        const auto missingDealiased =
            processVelocity(missing, {VelocityProcessingMode::Native, 25.0, 0.0, 0.0});
        assert(fitVadProfile(missing, missingDealiased, 0.0).empty());
    }
    // Non-finite gates (inf) are skipped, never fitted.
    {
        ProcessedVelocity inf(1, std::vector<float>(32, std::numeric_limits<float>::infinity()));
        DecodedChunk infChunk;
        infChunk.radarId = "KTLX";
        DecodedRay ray;
        ray.azimuthDegrees = 0.0F;
        ray.elevationNumber = 1;
        ray.elevationDegrees = 0.5F;
        ray.fields.at(static_cast<std::size_t>(ProductKind::Velocity))
            .assign(32, static_cast<std::uint16_t>(2000));
        infChunk.rays.push_back(ray);
        assert(fitVadProfile(infChunk, inf, 0.0).empty());
    }
}

void testSlantRangeVerticalBeam() {
    const double slant = slantRangeForSurfaceDistance(10000.0, 90.0);
    assert(std::isfinite(slant));
    assert(slant > 9000.0 && slant < 11000.0);
}
