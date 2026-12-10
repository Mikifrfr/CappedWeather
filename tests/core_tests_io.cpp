#include "core_tests_harness.hpp"


struct DualPolSweepCase {
    const char* fixture;
    ProductKind kind;
    // Physical values of ray 0, gates 0..2 as published in the source file.
    double gate0;
    double gate1;
    double gate2;
    // Round-trip tolerance: half a packing step for this product.
    double tolerance;
    double minimumBound;
    double maximumBound;
};


void testCatalog() {
    const auto sites = RadarCatalog::defaultSites();
    assert(sites.size() >= 200);
    assert(sites.front().id == "KABR");
    assert(std::any_of(sites.begin(), sites.end(), [](const RadarSite& site) { return site.id == "PAHG"; }));
    assert(std::any_of(sites.begin(), sites.end(), [](const RadarSite& site) { return site.id == "KTLX"; }));
    const auto tdwr = std::find_if(sites.begin(), sites.end(), [](const RadarSite& site) { return site.id == "TATL"; });
    assert(tdwr != sites.end());
    assert(tdwr->owner == "TDWR");
    assert(tdwr->latitude.has_value() && tdwr->longitude.has_value());
    // Offline outbreak-belt coordinates (api.weather.gov/radar/stations):
    // the mosaic probe and replay tools need these without a network round.
    for (const auto& [id, lat, lon] :
         {std::tuple{"KPAH", 37.06833, -88.77194}, {"KVWX", 38.26024, -87.72452},
          {"KOHX", 36.24722, -86.5625}, {"KHPX", 36.73666, -87.28499},
          {"KLVX", 37.97527, -85.94388}, {"KDGX", 32.27999, -89.98444},
          {"KHTX", 34.93055, -86.08361}, {"KGSP", 34.8833, -82.21983}}) {
        const auto found =
            std::find_if(sites.begin(), sites.end(), [&](const RadarSite& site) { return site.id == id; });
        assert(found != sites.end());
        assert(found->latitude.has_value() && found->longitude.has_value());
        assert(std::abs(*found->latitude - lat) < 1e-3 && std::abs(*found->longitude - lon) < 1e-3);
    }
    assert(RadarCatalog::isValidRadarId("KTLX"));
    assert(RadarCatalog::isValidRadarId("PAHG"));
    assert(RadarCatalog::isValidRadarId("TATL"));
    assert(!RadarCatalog::isValidRadarId("TLX"));
    assert(!RadarCatalog::isValidRadarId("K1LX"));
    assert(!RadarCatalog::isValidRadarId("ktlx"));
    // OPERA 5-letter codes ride alongside NEXRAD ids. 4-letter codes with
    // digits (ISX1) are real OPERA sites too, but this guard stays NEXRAD
    // strict on purpose: all of its callers are NEXRAD/archive paths, and
    // OPERA sites are validated by catalog membership (isOperaRadar).
    assert(RadarCatalog::isValidRadarId("NOHUR"));
    assert(!RadarCatalog::isValidRadarId("ISX1"));
    assert(!RadarCatalog::isValidRadarId("nohur"));
    assert(!RadarCatalog::isValidRadarId("NOHUR1"));
}

void testOperaCatalog() {
    const auto sites = RadarCatalog::operaSites();
    // Bucket-active sites only; dark national networks are excluded by the
    // generator (see tools/generate_opera_sites.py).
    assert(sites.size() >= 120);
    const auto hurum =
        std::find_if(sites.begin(), sites.end(),
                     [](const RadarSite& site) { return site.id == "NOHUR"; });
    assert(hurum != sites.end());
    assert(hurum->dataSource == "opera");
    assert(hurum->odimCode == "nohur");
    assert(hurum->countryCode == "NO");
    assert(hurum->latitude.has_value() && hurum->longitude.has_value());
    // Dark networks stay out of the picker (verified empty 2026-09-06).
    for (const char* dark : {"UKCLE", "ESMAD", "HUBUD", "SKKOJ"}) {
        assert(std::none_of(sites.begin(), sites.end(), [dark](const RadarSite& site) {
            return site.id == dark;
        }));
    }
    // Bucket-active additions are in (Croatia rename + new sharers).
    for (const char* live : {"HRPUN", "LTLAU", "LTVIL", "DKSAM", "FIKAU"}) {
        assert(std::find_if(sites.begin(), sites.end(), [live](const RadarSite& site) {
                   return site.id == live;
               }) != sites.end());
    }
    for (const auto& site : sites) {
        assert(site.dataSource == "opera");
        assert(!site.odimCode.empty() && !site.countryCode.empty());
        assert(RadarCatalog::isValidRadarId(site.id));
    }
    // Default US sites are untouched by the new fields.
    assert(RadarCatalog::defaultSites().front().dataSource == "nexrad");
}

void testBinaryPrimitives() {
    const std::array<std::byte, 6> bytes{
        std::byte{0x01}, std::byte{0x02}, std::byte{0x03}, std::byte{0x04},
        std::byte{0x05}, std::byte{0x06},
    };
    assert(readBigEndian16(bytes, 0).value() == 0x0102);
    assert(readBigEndian32(bytes, 1).value() == 0x02030405);
    assert(!readBigEndian32(bytes, 4).has_value());

    const auto decoded = decodeByte(100, Quantization{0.5, -32.0, 0});
    assert(decoded.has_value() && *decoded == 18.0);
    assert(!decodeByte(0, Quantization{0.5, -32.0, 0}).has_value());
}

void testNativeEncodings() {
    assert(nativeValue(ProductKind::Reflectivity, 66).value() == 0.0);
    assert(nativeValue(ProductKind::Velocity, 129).value() == 0.0);
    assert(nativeValue(ProductKind::CorrelationCoefficient, 1).has_value() == false);
}

void testMessage31MomentLayout() {
    constexpr std::size_t radialLength = 103;
    constexpr std::size_t momentOffset = 72;
    std::vector<std::byte> raw(radialLength);
    for (std::size_t index = 0; index < 4; ++index) {
        raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    }
    writeBigEndian16(raw, 18, static_cast<std::uint16_t>(radialLength));
    writeBigEndian32(raw, 12, std::bit_cast<std::uint32_t>(12.5F));
    raw[20] = static_cast<std::byte>(1);
    raw[22] = static_cast<std::byte>(3);
    writeBigEndian32(raw, 24, std::bit_cast<std::uint32_t>(0.5F));
    writeBigEndian16(raw, 30, 10);
    writeBigEndian32(raw, 44, static_cast<std::uint32_t>(momentOffset));

    raw[momentOffset] = static_cast<std::byte>('D');
    raw[momentOffset + 1] = static_cast<std::byte>('R');
    raw[momentOffset + 2] = static_cast<std::byte>('E');
    raw[momentOffset + 3] = static_cast<std::byte>('F');
    writeBigEndian16(raw, momentOffset + 8, 3);
    writeBigEndian16(raw, momentOffset + 10,
                     static_cast<std::uint16_t>(static_cast<std::int16_t>(-375)));
    writeBigEndian16(raw, momentOffset + 12, 250);
    raw[momentOffset + 19] = static_cast<std::byte>(8);
    writeBigEndian32(raw, momentOffset + 20, std::bit_cast<std::uint32_t>(2.0F));
    writeBigEndian32(raw, momentOffset + 24, std::bit_cast<std::uint32_t>(66.0F));
    raw[momentOffset + 28] = static_cast<std::byte>(66);
    raw[momentOffset + 29] = static_cast<std::byte>(67);
    raw[momentOffset + 30] = static_cast<std::byte>(68);

    const auto decoded = decodeMessage31Chunk(raw, "KTLX");
    assert(decoded.messageCount == 1);
    assert(decoded.rays.size() == 1);
    assert(decoded.rays.front().azimuthDegrees == 12.5F);
    assert(decoded.rays.front().azimuthResolutionDegrees == 0.5F);
    assert(decoded.rays.front().elevationNumber == 3);
    assert(decoded.rays.front().elevationDegrees == 0.5F);
    assert(decoded.rays.front().firstGateByProduct.at(
               static_cast<std::size_t>(ProductKind::Reflectivity)) == -375);
    assert(decoded.rays.front().fields.at(static_cast<std::size_t>(ProductKind::Reflectivity)) ==
           std::vector<std::uint16_t>({66, 67, 68}));
}

void testMessage31SixteenBitMoment() {
    constexpr std::size_t radialLength = 106;
    constexpr std::size_t momentOffset = 72;
    std::vector<std::byte> raw(radialLength);
    for (std::size_t index = 0; index < 4; ++index) {
        raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    }
    writeBigEndian16(raw, 18, static_cast<std::uint16_t>(radialLength));
    raw[20] = static_cast<std::byte>(1);
    raw[22] = static_cast<std::byte>(2);
    writeBigEndian32(raw, 24, std::bit_cast<std::uint32_t>(0.5F));
    writeBigEndian16(raw, 30, 1);
    writeBigEndian32(raw, 32, static_cast<std::uint32_t>(momentOffset));
    raw[momentOffset] = static_cast<std::byte>('D');
    raw[momentOffset + 1] = static_cast<std::byte>('P');
    raw[momentOffset + 2] = static_cast<std::byte>('H');
    raw[momentOffset + 3] = static_cast<std::byte>('I');
    writeBigEndian16(raw, momentOffset + 8, 3);
    writeBigEndian16(raw, momentOffset + 12, 250);
    raw[momentOffset + 19] = static_cast<std::byte>(16);
    writeBigEndian32(raw, momentOffset + 20, std::bit_cast<std::uint32_t>(2.8361F));
    writeBigEndian32(raw, momentOffset + 24, std::bit_cast<std::uint32_t>(2.0F));
    writeBigEndian16(raw, momentOffset + 28, 2);
    writeBigEndian16(raw, momentOffset + 30, 512);
    writeBigEndian16(raw, momentOffset + 32, 1023);

    const auto decoded = decodeMessage31Chunk(raw, "KTLX");
    assert(decoded.rays.size() == 1);
    const auto index = static_cast<std::size_t>(ProductKind::DifferentialPhase);
    assert(decoded.rays.front().fields.at(index) == std::vector<std::uint16_t>({2, 512, 1023}));
    assert(std::abs(nativeValue(512, decoded.rays.front().scaleByProduct.at(index),
                                decoded.rays.front().offsetByProduct.at(index)).value() -
                    179.82) < 0.1);
}

void testMessage31SentinelConvention() {
    // Minimal single-radial Message 31 layout (ICD 2620001), not a synthesised
    // volume: the smallest transfer/radial/data-block headers a DR moment needs.
    // Gates 0/1/66 are the three cases: below threshold, range folded, valid.
    constexpr std::size_t radialLength = 103;
    constexpr std::size_t momentOffset = 72;
    std::vector<std::byte> raw(radialLength);
    for (std::size_t index = 0; index < 4; ++index) {
        raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    }
    writeBigEndian16(raw, 18, static_cast<std::uint16_t>(radialLength));
    writeBigEndian32(raw, 12, std::bit_cast<std::uint32_t>(12.5F));
    raw[20] = static_cast<std::byte>(1);
    raw[22] = static_cast<std::byte>(1);
    writeBigEndian32(raw, 24, std::bit_cast<std::uint32_t>(0.5F));
    writeBigEndian16(raw, 30, 1);
    writeBigEndian32(raw, 32, static_cast<std::uint32_t>(momentOffset));
    raw[momentOffset] = static_cast<std::byte>('D');
    raw[momentOffset + 1] = static_cast<std::byte>('R');
    raw[momentOffset + 2] = static_cast<std::byte>('E');
    raw[momentOffset + 3] = static_cast<std::byte>('F');
    writeBigEndian16(raw, momentOffset + 8, 3);
    writeBigEndian16(raw, momentOffset + 10,
                     static_cast<std::uint16_t>(static_cast<std::int16_t>(-375)));
    writeBigEndian16(raw, momentOffset + 12, 250);
    raw[momentOffset + 19] = static_cast<std::byte>(8);
    writeBigEndian32(raw, momentOffset + 20, std::bit_cast<std::uint32_t>(2.0F));
    writeBigEndian32(raw, momentOffset + 24, std::bit_cast<std::uint32_t>(66.0F));
    raw[momentOffset + 28] = static_cast<std::byte>(0);  // below threshold
    raw[momentOffset + 29] = static_cast<std::byte>(1);  // range folded
    raw[momentOffset + 30] = static_cast<std::byte>(66); // valid: 0.0 dBZ

    const auto decoded = decodeMessage31Chunk(raw, "KTLX");
    assert(decoded.messageCount == 1);
    assert(decoded.rays.size() == 1);
    assert(decoded.momentEncoding == MomentEncoding::NexradMessage31);
    const auto codes = momentSentinelCodes(decoded.momentEncoding);
    assert(codes.has_value());
    assert(codes->belowThreshold == 0);
    assert(codes->missing == 1);
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto& ray = decoded.rays.front();
    assert(ray.fields.at(index) == std::vector<std::uint16_t>({0, 1, 66}));
    assert(momentGateState(decoded.momentEncoding, 0) == MomentGateState::BelowThreshold);
    assert(momentGateState(decoded.momentEncoding, 1) == MomentGateState::Missing);
    assert(momentGateState(decoded.momentEncoding, 66) == MomentGateState::Valid);
    // The value path is untouched: both sentinel codes still decode to nullopt.
    assert(!nativeValue(0, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index)).has_value());
    assert(!nativeValue(1, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index)).has_value());
    const auto zero = nativeValue(66, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index));
    assert(zero.has_value());
    assert(std::abs(*zero) < 1e-9);
}

void testMessage31MalformedInputs() {
    std::mt19937 generator(0xCA77EDu);
    std::uniform_int_distribution<int> sizeDistribution(0, 2048);
    std::uniform_int_distribution<int> byteDistribution(0, 255);
    for (int iteration = 0; iteration < 1000; ++iteration) {
        std::vector<std::byte> raw(static_cast<std::size_t>(sizeDistribution(generator)));
        for (auto& value : raw) value = static_cast<std::byte>(byteDistribution(generator));
        const auto decoded = decodeMessage31Chunk(raw, "KTLX");
        assert(decoded.rays.size() == decoded.messageCount);
    }

    std::vector<std::byte> malformed(80);
    for (std::size_t index = 0; index < 4; ++index)
        malformed[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    writeBigEndian16(malformed, 18, 79);
    writeBigEndian16(malformed, 30, 10);
    const auto decoded = decodeMessage31Chunk(malformed, "KTLX");
    assert(decoded.rays.empty());
    assert(decoded.rejectedMessages == 1);
}

void testOptionalRealChunk() {
    const char* path = std::getenv("CAPPEDWEATHER_DECOMPRESSED_CHUNK");
    if (!path || *path == '\0') {
        return;
    }
    std::ifstream input(path, std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(!raw.empty());
    const char* configuredRadarId = std::getenv("CAPPEDWEATHER_RADAR_ID");
    const std::string radarId = configuredRadarId && *configuredRadarId != '\0' ? configuredRadarId : "KTLX";
    const auto* bytes = reinterpret_cast<const std::byte*>(raw.data());
    const auto decoded = decodeMessage31Chunk(
        std::span<const std::byte>(bytes, raw.size()), radarId);
    assert(decoded.momentEncoding == MomentEncoding::NexradMessage31);
    assert(decoded.messageCount > 0);
    assert(!decoded.rays.empty());
    assert(decoded.rays.front().has(ProductKind::Reflectivity));
    assert(std::any_of(decoded.rays.begin(), decoded.rays.end(), [](const DecodedRay& ray) {
        return ray.has(ProductKind::Velocity);
    }));
    assert(std::any_of(decoded.rays.begin(), decoded.rays.end(), [](const DecodedRay& ray) {
        return ray.has(ProductKind::SpectrumWidth);
    }));
    const auto isTdwr = radarId.starts_with('T') && radarId != "TJUA";
    if (!isTdwr) {
        for (const auto kind : productDescriptors()) {
            // Message 31 has no DPKP block; KDP arrives only from ODIM_H5
            // volumes, so a US chunk must never be expected to carry it.
            if (kind.kind == ProductKind::SpecificDifferentialPhase) continue;
            assert(std::any_of(decoded.rays.begin(), decoded.rays.end(), [kind](const DecodedRay& ray) {
                return ray.has(kind.kind);
            }));
        }
    }
}

void testGlmL2Keys() {
    assert(glmLcfaPrefix(2026, 201, 14) == "GLM-L2-LCFA/2026/201/14/");
    assert(glmLcfaPrefix(2026, 3, 4) == "GLM-L2-LCFA/2026/003/04/");

    const auto start = parseGlmLcfaStartTime(
        "OR_GLM-L2-LCFA_G19_s20262011400000_e20262011400200_c20262011400220.nc");
    assert(start.has_value());
    assert(*start == 1784556000); // 2026-07-20T14:00:00Z (doy 201)

    assert(!parseGlmLcfaStartTime("OR_ABI-L2-CMIPC_G19_s20262011400000.nc").has_value());
    assert(!parseGlmLcfaStartTime("OR_GLM-L2-LCFA_G19_s20269991400000.nc").has_value());
    assert(!parseGlmLcfaStartTime("random_file.nc").has_value());
}

void testGlmReaderBuildContract() {
#ifdef CAPPEDWEATHER_EXPECT_NETCDF
    assert(glmL2ReaderAvailable());
#endif
}

void testRainfallDualPolRealArchive() {
    // Real KTLX 2013-05-20 (Moore) radial, sliced from an archive volume:
    // reflectivity, ZDR and RHOHV are real decoded gates. NEXRAD Message 31
    // has no DPKP block, so R(KDP) must be unavailable on the same bytes —
    // the real single-pol-moment case, not a synthetic stand-in.
    const auto bytes = readFixtureBytes("level2_radial_ktlx_20130520_vcp12.bin");
    assert(!bytes.empty());
    const auto chunk = decodeMessage31Chunk(bytes, "KTLX");
    assert(chunk.rays.size() == 1);
    const auto& ray = chunk.rays.front();
    assert(ray.has(ProductKind::Reflectivity));
    assert(ray.has(ProductKind::DifferentialReflectivity));
    assert(ray.has(ProductKind::CorrelationCoefficient));
    assert(!ray.has(ProductKind::SpecificDifferentialPhase));
    const std::vector<RainfallSample> samples{
        {&chunk, 0.0}, {&chunk, 300.0}, {&chunk, 600.0}, {&chunk, 900.0}};

    const auto zr = accumulateRainfall(samples, 370.0);
    assert(zr.summary.valid);
    assert(zr.summary.relationAvailable);
    assert(zr.summary.relation == RainfallRelation::MarshallPalmer);

    RainfallConfig zdrConfig;
    zdrConfig.relation = RainfallRelation::Zdr;
    const auto zdr = accumulateRainfall(samples, 370.0,
                                        std::numeric_limits<double>::quiet_NaN(), zdrConfig);
    assert(zdr.summary.valid);
    assert(zdr.summary.relationAvailable);
    assert(zdr.summary.relation == RainfallRelation::Zdr);
    assert(zdr.summary.depthGateCount > 0);
    assert(zdr.summary.nonMeteorologicalGateCount <= zr.summary.nonMeteorologicalGateCount);

    RainfallConfig kdpConfig;
    kdpConfig.relation = RainfallRelation::Kdp;
    const auto kdp = accumulateRainfall(samples, 370.0,
                                        std::numeric_limits<double>::quiet_NaN(), kdpConfig);
    assert(!kdp.summary.valid);
    assert(!kdp.summary.relationAvailable);
    assert(kdp.summary.relationUnavailableReason.find("Specific differential phase") !=
           std::string::npos);

    std::cout << "real KTLX Moore radial: Z-R peak=" << zr.summary.maximumMillimeters
              << " mm mean=" << zr.summary.meanMillimeters
              << " gates=" << zr.summary.depthGateCount
              << " no_vertical_check=" << zr.summary.noVerticalCheckGateCount
              << "; R(Z,ZDR) peak=" << zdr.summary.maximumMillimeters
              << " mm mean=" << zdr.summary.meanMillimeters
              << " gates=" << zdr.summary.depthGateCount
              << " input_clamped=" << zdr.summary.inputClampedGateCount
              << " rate_capped=" << zdr.summary.rateCappedGateCount
              << "; R(KDP): " << kdp.summary.relationUnavailableReason << "\n";
}

void testLevel2VolumeCoveragePattern() {
    // Real Message 31 radials sliced verbatim out of archive volumes under
    // data/ (provenance: docs/vcp-parsing.md). Byte 40 of each radial's RVOL
    // volume constant block is the Volume Coverage Pattern — ICD 2620001
    // Table XVII-E, confirmed by the published elevation table each pattern
    // scans (VCP 12/212: 14 cuts to 19.5 deg, VCP 35: 9 cuts to 6.4 deg).
    struct RealRadial {
        const char* fixture;
        const char* radarId;
        std::uint16_t pattern;
        float elevationDegrees;
        float azimuthDegrees;
    };
    const RealRadial radials[] = {
        // KTLX 2013-05-20 20:12:29Z (Moore tornado), 44-byte v1.0 RVOL block.
        {"level2_radial_ktlx_20130520_vcp12.bin", "KTLX", 12, 0.68F, 245.25F},
        // KPAH 2021-12-11 01:03:21Z (Mayfield supercell), 52-byte v3.0 block.
        {"level2_radial_kpah_20211211_vcp212.bin", "KPAH", 212, 0.57F, 252.22F},
        // KTLX 2026-10-09 16:37:06Z (clear air), 52-byte v3.0 block.
        {"level2_radial_ktlx_20261009_vcp35.bin", "KTLX", 35, 0.60F, 171.25F},
    };
    for (const auto& radial : radials) {
        const auto bytes = readFixtureBytes(radial.fixture);
        assert(!bytes.empty());
        const auto decoded = decodeMessage31Chunk(bytes, radial.radarId);
        assert(decoded.messageCount == 1);
        assert(decoded.rays.size() == 1);
        assert(!decoded.volumeCoveragePatternConflicting);
        assert(decoded.volumeCoveragePattern == radial.pattern);
        assert(std::abs(decoded.rays.front().elevationDegrees - radial.elevationDegrees) < 0.01F);
        assert(std::abs(decoded.rays.front().azimuthDegrees - radial.azimuthDegrees) < 0.01F);
        assert(decoded.rays.front().has(ProductKind::Reflectivity));
        // RVOL/RELV/RRAD are constant blocks every radial carries; a clean
        // radial must not report them as rejected blocks.
        assert(decoded.rejectedBlocks == 0);
    }
}

void testLevel2VolumeCoveragePatternSyntheticBytesOnly() {
    // Only the byte layout the Message 31 spec requires: a data header, a block
    // pointer and one volume constant block. The real radials above cover the
    // positive cases; these cover the fail-closed paths they cannot show.
    constexpr std::size_t kBlockOffset = 64;
    const auto buildRadial = [](const std::uint16_t pattern, const std::uint16_t declaredSize,
                                const bool includeBlock) {
        const std::size_t length = kBlockOffset + 44;
        std::vector<std::byte> raw(length);
        for (std::size_t index = 0; index < 4; ++index)
            raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
        writeBigEndian16(raw, 18, static_cast<std::uint16_t>(length));
        raw[20] = static_cast<std::byte>(1);
        raw[22] = static_cast<std::byte>(1);
        writeBigEndian32(raw, 24, std::bit_cast<std::uint32_t>(0.5F));
        writeBigEndian16(raw, 30, 1);
        writeBigEndian32(raw, 32, static_cast<std::uint32_t>(kBlockOffset));
        const char* tag = includeBlock ? "RVOL" : "XXXX";
        for (std::size_t index = 0; index < 4; ++index)
            raw[kBlockOffset + index] =
                static_cast<std::byte>(static_cast<unsigned char>(tag[index]));
        writeBigEndian16(raw, kBlockOffset + 4, declaredSize);
        writeBigEndian16(raw, kBlockOffset + 40, pattern);
        return raw;
    };

    // The pattern is volume-level: it decodes even when no moment block follows.
    const auto parsed = decodeMessage31Chunk(buildRadial(212, 44, true), "KTLX");
    assert(parsed.volumeCoveragePattern == 212);
    assert(!parsed.volumeCoveragePatternConflicting);
    assert(parsed.rejectedBlocks == 0);

    // Missing block, a block declaring less than the 44 spec bytes, a zero
    // pattern and an out-of-range pattern all report "no pattern" instead of a
    // number that would land on the console.
    assert(decodeMessage31Chunk(buildRadial(212, 44, false), "KTLX").volumeCoveragePattern == 0);
    const auto shortBlock = decodeMessage31Chunk(buildRadial(212, 40, true), "KTLX");
    assert(shortBlock.volumeCoveragePattern == 0);
    assert(shortBlock.rejectedBlocks == 1); // a malformed constant block is a real defect
    assert(decodeMessage31Chunk(buildRadial(0, 44, true), "KTLX").volumeCoveragePattern == 0);
    assert(decodeMessage31Chunk(buildRadial(1000, 44, true), "KTLX").volumeCoveragePattern == 0);

    // Two radials of one volume disagreeing: no single number describes the
    // volume, so nothing is reported. The 28-byte transfer gap is the stride
    // decodeMessage31Chunk expects between messages.
    auto mixed = buildRadial(212, 44, true);
    const auto second = buildRadial(35, 44, true);
    mixed.insert(mixed.end(), 28, std::byte{0});
    mixed.insert(mixed.end(), second.begin(), second.end());
    const auto conflicting = decodeMessage31Chunk(mixed, "KTLX");
    assert(conflicting.volumeCoveragePattern == 0);
    assert(conflicting.volumeCoveragePatternConflicting);

    // The record-by-record merge (archive: one volume split into bzip records;
    // live: one volume split into chunks) keeps a pattern only while every
    // piece agrees, and a conflict is sticky: a later agreeing piece must not
    // resurrect a number that describes only part of the volume.
    DecodedChunk accumulated;
    DecodedChunk first;
    first.volumeCoveragePattern = 212;
    mergeVolumeCoveragePattern(accumulated, first);
    assert(accumulated.volumeCoveragePattern == 212);
    assert(!accumulated.volumeCoveragePatternConflicting);
    DecodedChunk agreeing;
    agreeing.volumeCoveragePattern = 212;
    mergeVolumeCoveragePattern(accumulated, agreeing);
    assert(accumulated.volumeCoveragePattern == 212);
    DecodedChunk patternless; // a piece with no RVOL block must not clear the number
    mergeVolumeCoveragePattern(accumulated, patternless);
    assert(accumulated.volumeCoveragePattern == 212);
    DecodedChunk different;
    different.volumeCoveragePattern = 35;
    mergeVolumeCoveragePattern(accumulated, different);
    assert(accumulated.volumeCoveragePattern == 0);
    assert(accumulated.volumeCoveragePatternConflicting);
    mergeVolumeCoveragePattern(accumulated, first);
    assert(accumulated.volumeCoveragePattern == 0);
    assert(accumulated.volumeCoveragePatternConflicting);
}

void testMessage31RealArchiveChunkSentinelConvention() {
    // Real bytes, not a synthesised volume: 60 Message 31 radials cut verbatim
    // from KINX20130520_201333_V06 (Moore, OK outbreak), elevation 2, transfer
    // headers included. Only the offset and length were chosen.
    const auto bytes = readFixtureBytes("nexrad_m31_kinx_20130520.bin");
    if (bytes.empty()) {
        std::cout << "note: KINX fixture missing, skipping real-chunk asserts\n";
        return;
    }
    const auto chunk = decodeMessage31Chunk(bytes, "KINX");
    assert(chunk.momentEncoding == MomentEncoding::NexradMessage31);
    assert(chunk.rays.size() == chunk.messageCount);
    assert(chunk.messageCount == 60);
    const auto codes = momentSentinelCodes(chunk.momentEncoding);
    assert(codes.has_value());
    assert(codes->belowThreshold == 0);
    assert(codes->missing == 1);

    std::size_t below = 0, folded = 0, valid = 0;
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
    for (const auto& ray : chunk.rays) {
        for (const auto encoded : ray.fields.at(index)) {
            switch (momentGateState(chunk.momentEncoding, encoded)) {
            case MomentGateState::BelowThreshold: ++below; break;
            case MomentGateState::Missing: ++folded; break;
            case MomentGateState::Valid: ++valid; break;
            case MomentGateState::Undetermined: assert(false); break;
            }
        }
    }
    std::cout << "KINX real sweep sentinels: below=" << below << " folded=" << folded
              << " valid=" << valid << " gates\n";
    // A real sweep mixes all three: dry air below threshold, range-folded gates
    // that carry no measurement, and echoes.
    assert(below > 0);
    assert(folded > 0);
    assert(valid > 0);
}

void testOdimSentinelConvention() {
    // ODIM packs the opposite way round from Message 31: 0 = missing (nodata),
    // 1 = below threshold (undetect). Proven on both real DWD/OPERA fixtures.
    if (!odimReaderAvailable()) return;
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);

    const auto deneuBytes = readFixtureBytes("odim_deneu_dbzh.h5");
    if (deneuBytes.empty()) {
        std::cout << "note: deneu fixture missing, skipping sentinel asserts\n";
        return;
    }
    std::string error;
    const auto deneu = readOdimPvol(deneuBytes, "deneu", &error);
    assert(deneu.has_value());
    assert(deneu->momentEncoding == MomentEncoding::Odim);
    assert(momentSentinelCodes(deneu->momentEncoding).has_value());
    assert(momentSentinelCodes(deneu->momentEncoding)->missing == 0);
    assert(momentSentinelCodes(deneu->momentEncoding)->belowThreshold == 1);
    std::size_t deneuMissing = 0, deneuBelow = 0, deneuValid = 0;
    for (const auto& ray : deneu->rays) {
        for (const auto encoded : ray.fields.at(index)) {
            switch (momentGateState(deneu->momentEncoding, encoded)) {
            case MomentGateState::Missing: ++deneuMissing; break;
            case MomentGateState::BelowThreshold: ++deneuBelow; break;
            case MomentGateState::Valid: ++deneuValid; break;
            case MomentGateState::Undetermined: assert(false); break;
            }
        }
    }
    // The DWD fixture is a dense clear-air sweep: every gate is undetect, so it
    // pins the below-threshold code but cannot show nodata.
    std::cout << "DWD deneu ODIM sentinels: missing=" << deneuMissing << " below=" << deneuBelow
              << " valid=" << deneuValid << " gates\n";
    assert(deneuMissing == 0);
    assert(deneuBelow > 0);
    assert(deneuValid == 0);

    const auto nohurBytes = readFixtureBytes("odim_nohur_dbzh.h5");
    if (nohurBytes.empty()) {
        std::cout << "note: nohur fixture missing, skipping mixed-sweep asserts\n";
        return;
    }
    const auto nohur = readOdimPvol(nohurBytes, "nohur", &error);
    assert(nohur.has_value());
    assert(nohur->momentEncoding == MomentEncoding::Odim);
    std::size_t nohurMissing = 0, nohurBelow = 0, nohurValid = 0;
    for (const auto& ray : nohur->rays) {
        for (const auto encoded : ray.fields.at(index)) {
            switch (momentGateState(nohur->momentEncoding, encoded)) {
            case MomentGateState::Missing: ++nohurMissing; break;
            case MomentGateState::BelowThreshold: ++nohurBelow; break;
            case MomentGateState::Valid: ++nohurValid; break;
            case MomentGateState::Undetermined: assert(false); break;
            }
        }
    }
    std::cout << "OPERA nohur ODIM sentinels: missing=" << nohurMissing << " below=" << nohurBelow
              << " valid=" << nohurValid << " gates\n";
    assert(nohurBelow > 0);
    assert(nohurValid > 0);
    // Whatever the fixtures hold, the same numeric code must classify the other
    // way under Message 31: that is the bug this discriminator closes.
    assert(momentGateState(MomentEncoding::NexradMessage31, 0) == MomentGateState::BelowThreshold);
    assert(momentGateState(MomentEncoding::NexradMessage31, 1) == MomentGateState::Missing);
}

void testOdimMinimalContainerMixedSentinels() {
    // Minimal ODIM_H5 container per the ODIM spec (dataset1/data1/what + where
    // plus a 1-ray, 4-gate DBZH array), NOT a radar volume: it exists only to
    // exercise nodata, which neither real fixture contains (both are dense
    // sweeps where every gate is either undetect or a value). Gates are
    // 255 = nodata, 0 = undetect, 20 dBZ, 30 dBZ.
    if (!odimReaderAvailable()) return;
    const auto bytes = readFixtureBytes("odim_minimal_mixed.h5");
    if (bytes.empty()) {
        std::cout << "note: minimal ODIM fixture missing, skipping nodata asserts\n";
        return;
    }
    std::string error;
    const auto chunk = readOdimPvol(bytes, "TEST", &error);
    assert(chunk.has_value());
    assert(chunk->momentEncoding == MomentEncoding::Odim);
    assert(chunk->rays.size() == 1);
    const auto index = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto& ray = chunk->rays.front();
    // 20 dBZ -> 20*2+66 = 106, 30 dBZ -> 126, the same packing the reader uses.
    assert(ray.fields.at(index) == std::vector<std::uint16_t>({0, 1, 106, 126}));
    assert(momentGateState(chunk->momentEncoding, 0) == MomentGateState::Missing);
    assert(momentGateState(chunk->momentEncoding, 1) == MomentGateState::BelowThreshold);
    assert(momentGateState(chunk->momentEncoding, 106) == MomentGateState::Valid);
    // Both sentinel codes still read as "no value" downstream.
    assert(!nativeValue(0, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index)).has_value());
    assert(!nativeValue(1, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index)).has_value());
    const auto value = nativeValue(106, ray.scaleByProduct.at(index), ray.offsetByProduct.at(index));
    assert(value.has_value());
    assert(std::abs(*value - 20.0) < 1e-9);
}

void testMomentSentinelConventionFlipsBetweenFormats() {
    // Same gate codes, two formats: 0 and 1 swap meaning. A chunk with no
    // recorded convention must not pretend to know which is which.
    for (const auto encoding : {MomentEncoding::NexradMessage31, MomentEncoding::Odim}) {
        assert(momentGateState(encoding, 66) == MomentGateState::Valid);
        assert(momentGateState(encoding, 65534) == MomentGateState::Valid);
    }
    assert(momentGateState(MomentEncoding::NexradMessage31, 0) == MomentGateState::BelowThreshold);
    assert(momentGateState(MomentEncoding::NexradMessage31, 1) == MomentGateState::Missing);
    assert(momentGateState(MomentEncoding::Odim, 0) == MomentGateState::Missing);
    assert(momentGateState(MomentEncoding::Odim, 1) == MomentGateState::BelowThreshold);
    assert(!momentSentinelCodes(MomentEncoding::Unknown).has_value());
    assert(momentGateState(MomentEncoding::Unknown, 0) == MomentGateState::Undetermined);
    assert(momentGateState(MomentEncoding::Unknown, 1) == MomentGateState::Undetermined);
    assert(momentGateState(MomentEncoding::Unknown, 66) == MomentGateState::Valid);
}

void testSpillCarriesMomentEncoding() {
    DecodedChunk chunk;
    chunk.radarId = "KINX";
    chunk.rays.push_back(syntheticDerivedRay(90.0F, 1, 0.5F, 30.0));
    const auto path =
        (std::filesystem::temp_directory_path() / "cappedweather-spill-encoding.cwdv").string();
    chunk.momentEncoding = MomentEncoding::NexradMessage31;
    assert(spillVolume(chunk, path));
    {
        const auto loaded = loadSpilledVolume(path);
        assert(loaded);
        assert(loaded->momentEncoding == MomentEncoding::NexradMessage31);
    }
    chunk.momentEncoding = MomentEncoding::Odim;
    assert(spillVolume(chunk, path));
    {
        const auto loaded = loadSpilledVolume(path);
        assert(loaded);
        assert(loaded->momentEncoding == MomentEncoding::Odim);
    }
    // Unknown writes no trailer, so files from before the field existed still
    // load and stay Unknown instead of assuming a format.
    chunk.momentEncoding = MomentEncoding::Unknown;
    assert(spillVolume(chunk, path));
    {
        const auto loaded = loadSpilledVolume(path);
        assert(loaded);
        assert(loaded->momentEncoding == MomentEncoding::Unknown);
    }
    std::remove(path.c_str());
}

void testOdimReader() {
    if (!odimReaderAvailable()) {
        // Stubbed build: everything fails closed with a message.
        std::string error;
        assert(!readOdimPvol({}, "nohur", &error).has_value());
        assert(!error.empty());
        return;
    }
    const auto bytes = readFixtureBytes("odim_nohur_dbzh.h5");
    if (bytes.empty()) {
        std::cout << "note: odim fixture missing, skipping decode asserts\n";
        return;
    }
    // Real OPERA volume: nohur 2026-09-05, DBZH over 10 elevations
    // (0.5..90 deg), CC BY 4.0 EUMETNET OPERA.
    std::string error;
    const auto chunk = readOdimPvol(bytes, "nohur", &error);
    assert(chunk.has_value());
    assert(chunk->radarId == "nohur");
    // 720 rays on the lowest sweep, 360 on each of the other nine.
    assert(chunk->rays.size() == 720 + 9 * 360);
    std::vector<int> elevationNumbers;
    for (const auto& ray : chunk->rays) elevationNumbers.push_back(ray.elevationNumber);
    std::sort(elevationNumbers.begin(), elevationNumbers.end());
    elevationNumbers.erase(std::unique(elevationNumbers.begin(), elevationNumbers.end()),
                           elevationNumbers.end());
    assert(elevationNumbers.size() == 10);
    for (std::size_t i = 0; i < elevationNumbers.size(); ++i) {
        assert(elevationNumbers[i] == static_cast<int>(i + 1));
    }
    const auto reflectivityIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto velocityIndex = static_cast<std::size_t>(ProductKind::Velocity);
    bool sawValid = false;
    bool sawBelowThreshold = false;
    double minValid = 1e9;
    double maxValid = -1e9;
    for (const auto& ray : chunk->rays) {
        assert(ray.azimuthDegrees >= 0.0F && ray.azimuthDegrees < 360.0F);
        assert(ray.has(ProductKind::Reflectivity));
        assert(!ray.has(ProductKind::Velocity));  // DBZH-only fixture
        for (const auto encoded : ray.fields[reflectivityIndex]) {
            if (encoded <= 1) {
                sawBelowThreshold = true;
                continue;
            }
            const auto value = nativeValue(encoded, ray.scaleByProduct[reflectivityIndex],
                                           ray.offsetByProduct[reflectivityIndex]);
            assert(value.has_value());
            sawValid = true;
            minValid = std::min(minValid, *value);
            maxValid = std::max(maxValid, *value);
        }
    }
    assert(sawValid && sawBelowThreshold);
    assert(minValid >= -32.5 && maxValid <= 60.0);
    assert(maxValid > 20.0);  // real echoes, not just noise floor
    // Malformed inputs fail closed, never partially.
    assert(!readOdimPvol({}, "nohur", &error).has_value());
    const std::vector<std::byte> garbage = {std::byte{'n'}, std::byte{'o'},
                                            std::byte{'t'}, std::byte{' '},
                                            std::byte{'h'}, std::byte{'d'},
                                            std::byte{'f'}, std::byte{'5'}};
    assert(!readOdimPvol(garbage, "nohur", &error).has_value());
    assert(!readOdimPvol(std::span(bytes).first(100), "nohur", &error).has_value());
}

void testOdimAzimuthConvention() {
    // Regression: the reader once used a1gate (a RANGE index) as the azimuth
    // offset, rotating whole OPERA sweeps by 100+ degrees (DWD echoes drawn
    // in the wrong direction). Azimuths must follow how/startazA (+stopazA
    // midpoint) per ray, or uniform-from-north when the how group is absent.
    if (!odimReaderAvailable()) return;
    const auto deneu = readFixtureBytes("odim_deneu_dbzh.h5");
    if (deneu.empty()) {
        std::cout << "note: deneu fixture missing, skipping azimuth asserts\n";
        return;
    }
    // Real DWD SCAN file: 360 rays, per-ray startazA ~= index, a1gate = 104
    // (the old code put ray 0 at 104 degrees).
    std::string error;
    const auto chunk = readOdimPvol(deneu, "deneu", &error);
    assert(chunk.has_value());
    assert(chunk->rays.size() == 360);
    for (const std::size_t ray : {0, 45, 90, 135, 180, 225, 270, 315, 359}) {
        const double azimuth = chunk->rays[ray].azimuthDegrees;
        double distance = std::fabs(azimuth - static_cast<double>(ray));
        if (distance > 180.0) distance = 360.0 - distance;
        assert(distance < 1.0);
    }
    // Fixture without a how group (nohur): uniform from north, one ray per
    // resolution step, no a1gate rotation (dataset1: a1gate 634, 720 rays).
    const auto nohur = readFixtureBytes("odim_nohur_dbzh.h5");
    if (nohur.empty()) {
        std::cout << "note: nohur fixture missing, skipping uniform asserts\n";
        return;
    }
    const auto flat = readOdimPvol(nohur, "nohur", &error);
    assert(flat.has_value());
    for (const auto& ray : flat->rays) {
        if (ray.elevationNumber != 1) continue;
        const double expected =
            std::fmod(static_cast<double>(&ray - flat->rays.data()) * 0.5, 360.0);
        double distance = std::fabs(static_cast<double>(ray.azimuthDegrees) - expected);
        if (distance > 180.0) distance = 360.0 - distance;
        assert(distance < 0.01);
    }
}

void testOdimNyquistFromHow() {
    // Regression: OPERA volumes used to unfold at the 25 m/s panel default
    // while C-band scans fold as low as ~6 m/s (HRGOL NI 6.1/8.3), leaving
    // fold boundaries in the grid that pass meso gates at close range.
    // Rays must carry their dataset how/NI so unfolding uses the true fold.
    if (!odimReaderAvailable()) return;
    const auto deneu = readFixtureBytes("odim_deneu_dbzh.h5");
    if (deneu.empty()) {
        std::cout << "note: deneu fixture missing, skipping NI asserts\n";
        return;
    }
    std::string error;
    const auto chunk = readOdimPvol(deneu, "deneu", &error);
    assert(chunk.has_value());
    // DWD fixture dataset1 how/NI is 31.97 m/s.
    for (const auto& ray : chunk->rays) {
        assert(ray.nyquistMetersPerSecond > 0.0F);
        assert(std::abs(ray.nyquistMetersPerSecond - 31.97F) < 0.05F);
    }
}

void testOdimDualPolAbsentOnSinglePolVolumes() {
    // updateProductAvailability() greys a product when no ray in the frame
    // carries it. That gate is only honest if a single-pol volume reports no
    // dual-pol field at all: both real DWD fixtures carry DBZH and nothing
    // else, so ZDR/CC/PHI must stay absent (and the panels stay disabled).
    if (!odimReaderAvailable()) return;
    for (const char* fixture : {"odim_deneu_dbzh.h5", "odim_nohur_dbzh.h5"}) {
        const auto bytes = readFixtureBytes(fixture);
        if (bytes.empty()) {
            std::cout << "note: " << fixture << " missing, skipping dual-pol absence asserts\n";
            continue;
        }
        std::string error;
        const auto chunk = readOdimPvol(bytes, "deneu", &error);
        assert(chunk.has_value());
        for (const auto& ray : chunk->rays) {
            assert(ray.has(ProductKind::Reflectivity));
            assert(!ray.has(ProductKind::DifferentialReflectivity));
            assert(!ray.has(ProductKind::CorrelationCoefficient));
            assert(!ray.has(ProductKind::DifferentialPhase));
            assert(!ray.has(ProductKind::Velocity));
        }
    }
}

void testOdimDualPolFromRealDwdSweeps() {
    // Each file is one real DWD dual-pol moment: UZDR, URHOHV, UPHIDP, 360
    // rays x 600 gates at 0.802 deg, rstart 0, rscale 250 m. No gate value is
    // altered; the asserts below are the published ray 0 gates and the
    // published value range.
    if (!odimReaderAvailable()) return;
    const DualPolSweepCase cases[] = {
        {"odim_deneu_uzdr.h5", ProductKind::DifferentialReflectivity, 0.3472, 5.1365, -1.3111,
         0.002, -32.001, 32.001},
        {"odim_deneu_urhohv.h5", ProductKind::CorrelationCoefficient, 0.8141, 0.8496, 0.8414,
         0.0001, 0.0, 1.0001},
        {"odim_deneu_uphidp.h5", ProductKind::DifferentialPhase, 61.9245, 46.4221, -43.9061,
         0.02, -180.001, 180.001},
    };
    for (const auto& c : cases) {
        const auto bytes = readFixtureBytes(c.fixture);
        if (bytes.empty()) {
            std::cout << "note: " << c.fixture << " missing, skipping dual-pol decode asserts\n";
            continue;
        }
        std::string error;
        const auto chunk = readOdimPvol(bytes, "deneu", &error);
        assert(chunk.has_value());
        assert(chunk->rays.size() == 360);
        const auto index = static_cast<std::size_t>(c.kind);
        std::size_t validGates = 0;
        double minimum = 1.0e9;
        double maximum = -1.0e9;
        for (const auto& ray : chunk->rays) {
            assert(ray.has(c.kind));
            assert(!ray.has(ProductKind::Reflectivity));  // one moment per file
            assert(!ray.has(ProductKind::Velocity));
            assert(!ray.has(ProductKind::SpectrumWidth));
            for (const ProductKind other : {ProductKind::DifferentialReflectivity,
                                            ProductKind::CorrelationCoefficient,
                                            ProductKind::DifferentialPhase}) {
                if (other != c.kind) assert(!ray.has(other));
            }
            assert(ray.elevationNumber == 1);
            assert(std::fabs(ray.elevationDegrees - 0.802F) < 0.001F);
            assert(ray.gateCount == 600);
            assert(ray.firstGateByProduct.at(index) == 125);  // rstart 0 + rscale/2
            assert(ray.gateSpacingByProduct.at(index) == 250);
            assert(ray.scaleByProduct.at(index) > 0.0F);
            for (const auto encoded : ray.fields.at(index)) {
                const auto value = nativeValue(encoded, ray.scaleByProduct.at(index),
                                               ray.offsetByProduct.at(index));
                if (!value.has_value()) continue;
                ++validGates;
                minimum = std::min(minimum, *value);
                maximum = std::max(maximum, *value);
            }
        }
        assert(minimum >= c.minimumBound);
        assert(maximum <= c.maximumBound);
        // DWD publishes no nodata/undetect gates in this sweep.
        assert(validGates == 360 * 600);
        // Azimuths come from the per-ray how/startazA+stopazA midpoint, not
        // from a1gate (33 in this sweep) and not from a uniform guess.
        assert(std::fabs(chunk->rays[0].azimuthDegrees - 0.5219) < 0.01);
        assert(std::fabs(chunk->rays[90].azimuthDegrees - 90.5219) < 0.01);
        assert(std::fabs(chunk->rays[359].azimuthDegrees - 359.5193) < 0.01);
        // Published ray 0 gates survive the 16-bit re-encode within half a
        // packing step (no gate is invented, none is shifted).
        const auto& firstRay = chunk->rays.front();
        const double expected[3] = {c.gate0, c.gate1, c.gate2};
        for (std::size_t gate = 0; gate < 3; ++gate) {
            const auto value = nativeValue(firstRay.fields.at(index).at(gate),
                                           firstRay.scaleByProduct.at(index),
                                           firstRay.offsetByProduct.at(index));
            assert(value.has_value());
            assert(std::fabs(*value - expected[gate]) < c.tolerance);
        }
        std::cout << "odim dual-pol " << c.fixture << ": rays=" << chunk->rays.size()
                  << " gates=" << chunk->rays.front().gateCount << " valid=" << validGates
                  << " range=[" << minimum << ", " << maximum << "]"
                  << " ray0_gate0=" << expected[0] << "\n";
    }
}

void testOdimDualPolSpecShapedDataset() {
    // NOT an observation. odim_specshape_dualpol_3ray.h5 is a minimal ODIM_H5
    // container constructed byte by byte (see make_odim_dualpol_specshape.py):
    // dataset1 holds DBZH+ZDR+RHOHV+PHIDP in one sweep, dataset2 holds the
    // U-prefixed (unfiltered) aliases, dataset3 holds UKDP only (raw 100 at
    // gain 0.01 -> 1.0 deg/km).
    if (!odimReaderAvailable()) return;
    const auto bytes = readFixtureBytes("odim_specshape_dualpol_3ray.h5");
    if (bytes.empty()) {
        std::cout << "note: spec-shaped dual-pol fixture missing, skipping layout asserts\n";
        return;
    }
    std::string error;
    const auto chunk = readOdimPvol(bytes, "specc", &error);
    assert(chunk.has_value());
    // Every dataset now has a product slot, including the KDP-only one.
    assert(chunk->rejectedBlocks == 0);
    assert(chunk->rays.size() == 9);
    const auto refIndex = static_cast<std::size_t>(ProductKind::Reflectivity);
    const auto zdrIndex = static_cast<std::size_t>(ProductKind::DifferentialReflectivity);
    const auto ccIndex = static_cast<std::size_t>(ProductKind::CorrelationCoefficient);
    const auto phiIndex = static_cast<std::size_t>(ProductKind::DifferentialPhase);
    const auto kdpIndex = static_cast<std::size_t>(ProductKind::SpecificDifferentialPhase);
    auto decoded = [&](const std::size_t ray, const std::size_t index, const std::size_t gate) {
        const auto& r = chunk->rays.at(ray);
        return nativeValue(r.fields.at(index).at(gate), r.scaleByProduct.at(index),
                           r.offsetByProduct.at(index));
    };
    // dataset1: standard names, elangle 1.5, startazA 0/120/240.
    const float expectedAzimuth[3] = {60.0F, 180.0F, 300.0F};
    for (std::size_t ray = 0; ray < 3; ++ray) {
        const auto& r = chunk->rays.at(ray);
        assert(r.elevationNumber == 1);
        assert(std::fabs(r.elevationDegrees - 1.5F) < 0.001F);
        // Wrap-aware midpoint: the third ray runs 240 -> 0 deg, so its center
        // is 300, not 370.
        assert(std::fabs(r.azimuthDegrees - expectedAzimuth[ray]) < 0.01F);
        assert(r.gateCount == 4);
        assert(r.firstGateByProduct.at(refIndex) == 250);  // rstart 0 + rscale/2
        assert(r.gateSpacingByProduct.at(refIndex) == 500);
        assert(r.has(ProductKind::Reflectivity));
        assert(r.has(ProductKind::DifferentialReflectivity));
        assert(r.has(ProductKind::CorrelationCoefficient));
        assert(r.has(ProductKind::DifferentialPhase));
        assert(!r.has(ProductKind::Velocity));
        // DBZH: gain 0.5 offset -32 -> 100 = 18 dBZ, 200 = 68 dBZ, then
        // undetect (0) and nodata (65535).
        assert(std::fabs(*decoded(ray, refIndex, 0) - 18.0) < 0.26);
        assert(std::fabs(*decoded(ray, refIndex, 1) - 68.0) < 0.26);
        assert(!decoded(ray, refIndex, 2).has_value());
        assert(!decoded(ray, refIndex, 3).has_value());
        // ZDR: gain 0.01 offset -5 -> 1000 = 5 dB, 0 = undetect,
        // 65535 = nodata, 500 = 0 dB.
        assert(std::fabs(*decoded(ray, zdrIndex, 0) - 5.0) < 0.002);
        assert(!decoded(ray, zdrIndex, 1).has_value());
        assert(!decoded(ray, zdrIndex, 2).has_value());
        assert(std::fabs(*decoded(ray, zdrIndex, 3) - 0.0) < 0.002);
        // RHOHV: gain 1/65535 -> 65534 ~ 0.99998, 32768 ~ 0.5.
        assert(std::fabs(*decoded(ray, ccIndex, 0) - 65534.0 / 65535.0) < 0.0001);
        assert(!decoded(ray, ccIndex, 1).has_value());
        assert(!decoded(ray, ccIndex, 2).has_value());
        assert(std::fabs(*decoded(ray, ccIndex, 3) - 32768.0 / 65535.0) < 0.0001);
        // PHIDP: gain 0.01 offset -180 -> 18000 = 0 deg, 27000 = 90 deg.
        assert(std::fabs(*decoded(ray, phiIndex, 0) - 0.0) < 0.02);
        assert(!decoded(ray, phiIndex, 1).has_value());
        assert(!decoded(ray, phiIndex, 2).has_value());
        assert(std::fabs(*decoded(ray, phiIndex, 3) - 90.0) < 0.02);
    }
    // dataset2: U-prefixed aliases, elangle 2.5, startazA 10/130/250.
    for (std::size_t ray = 3; ray < 6; ++ray) {
        const auto& r = chunk->rays.at(ray);
        assert(r.elevationNumber == 2);
        assert(std::fabs(r.elevationDegrees - 2.5F) < 0.001F);
        assert(!r.has(ProductKind::Reflectivity));  // no DBZH in this sweep
        assert(r.has(ProductKind::DifferentialReflectivity));
        assert(r.has(ProductKind::CorrelationCoefficient));
        assert(r.has(ProductKind::DifferentialPhase));
        assert(std::fabs(*decoded(ray, zdrIndex, 0) - 3.0) < 0.002);
        assert(std::fabs(*decoded(ray, zdrIndex, 3) - 2.0) < 0.002);
        assert(std::fabs(*decoded(ray, ccIndex, 0) - 32768.0 / 65535.0) < 0.0001);
        assert(std::fabs(*decoded(ray, ccIndex, 3) - 65534.0 / 65535.0) < 0.0001);
        assert(std::fabs(*decoded(ray, phiIndex, 0) + 90.0) < 0.02);
        assert(std::fabs(*decoded(ray, phiIndex, 3) - 0.0) < 0.02);
    }
    assert(std::fabs(chunk->rays.at(4).azimuthDegrees - 190.0F) < 0.01F);
    assert(std::fabs(chunk->rays.at(5).azimuthDegrees - 310.0F) < 0.01F);
    // Neither dataset1 nor dataset2 carries KDP, so its slot must stay empty:
    // absence is absence, never a zero-filled moment.
    for (std::size_t ray = 0; ray < 6; ++ray) {
        assert(!chunk->rays.at(ray).has(ProductKind::SpecificDifferentialPhase));
    }
    // dataset3: UKDP-only sweep, elangle 3.5, startazA 20/140/260. It decodes
    // now that ProductKind::SpecificDifferentialPhase exists.
    for (std::size_t ray = 6; ray < 9; ++ray) {
        const auto& r = chunk->rays.at(ray);
        assert(r.elevationNumber == 3);
        assert(std::fabs(r.elevationDegrees - 3.5F) < 0.001F);
        assert(r.gateCount == 4);
        assert(r.has(ProductKind::SpecificDifferentialPhase));
        // Honest absence: a UKDP-only container puts gates ONLY into the KDP
        // slot; nothing smears into DBZH/ZDR/RHOHV/PHIDP/VEL.
        assert(!r.has(ProductKind::Reflectivity));
        assert(!r.has(ProductKind::Velocity));
        assert(!r.has(ProductKind::DifferentialReflectivity));
        assert(!r.has(ProductKind::CorrelationCoefficient));
        assert(!r.has(ProductKind::DifferentialPhase));
        // UKDP: gain 0.01 offset 0 -> raw 100 = 1.0 deg/km, raw 200 = 2.0.
        // Packing step is 1/1023.9375 = 0.000977 deg/km, so half a step is
        // 0.00049: anything coarser would mean the gate was clipped.
        const auto kdp0 = decoded(ray, kdpIndex, 0);
        assert(kdp0.has_value());
        assert(std::fabs(*kdp0 - 1.0) < 0.00049);
        // raw 0 is undetect (below threshold), raw 65535 is nodata: both are
        // missing, never a clipped -32/+32 value.
        assert(!decoded(ray, kdpIndex, 1).has_value());
        assert(!decoded(ray, kdpIndex, 2).has_value());
        const auto kdp3 = decoded(ray, kdpIndex, 3);
        assert(kdp3.has_value());
        assert(std::fabs(*kdp3 - 2.0) < 0.00049);
        // Gates are real codes in the shared 16-bit convention, not sentinels.
        assert(r.fields.at(kdpIndex).at(0) >= 2);
        assert(r.fields.at(kdpIndex).at(3) >= 2);
    }
    assert(std::fabs(chunk->rays.at(7).azimuthDegrees - 200.0F) < 0.01F);
    assert(std::fabs(chunk->rays.at(8).azimuthDegrees - 320.0F) < 0.01F);
    std::cout << "odim dual-pol spec-shaped: rays=" << chunk->rays.size()
              << " rejected_datasets=" << chunk->rejectedBlocks
              << " kdp_gate0=" << *decoded(6, kdpIndex, 0)
              << " kdp_gate3=" << *decoded(6, kdpIndex, 3) << "\n";
}

void testOdimParallelDecode() {
    // Regression for the hdf5.dll AVs: ODIM decodes fan out across the pool
    // while GLM netCDF reads run on theirs, all inside one non-threadsafe
    // HDF5. Decode the DWD fixture from several threads at once; every copy
    // must come back identical.
    if (!odimReaderAvailable()) return;
    const auto bytes = readFixtureBytes("odim_deneu_dbzh.h5");
    if (bytes.empty()) {
        std::cout << "note: deneu fixture missing, skipping parallel asserts\n";
        return;
    }
    constexpr int kThreads = 4;
    constexpr int kIters = 5;
    std::mutex mutex;
    std::vector<std::size_t> rayCounts;
    std::vector<double> firstAzimuths;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&] {
            for (int i = 0; i < kIters; ++i) {
                std::string error;
                const auto chunk = readOdimPvol(bytes, "deneu", &error);
                if (!chunk.has_value() || chunk->rays.empty()) {
                    failures.fetch_add(1);
                    return;
                }
                const std::lock_guard<std::mutex> guard(mutex);
                rayCounts.push_back(chunk->rays.size());
                firstAzimuths.push_back(chunk->rays.front().azimuthDegrees);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    assert(failures.load() == 0);
    assert(rayCounts.size() == static_cast<std::size_t>(kThreads * kIters));
    for (const auto count : rayCounts) assert(count == rayCounts.front());
    for (const auto azimuth : firstAzimuths) assert(azimuth == firstAzimuths.front());
}

void testDecodedRayLegacyGeometryMaxGates() {
    // Wide product first, narrow second: legacy gateCount must be the max,
    // not the last block parsed.
    constexpr std::size_t radialLength = 140;
    constexpr std::size_t wideOffset = 72;
    constexpr std::size_t narrowOffset = 105;
    std::vector<std::byte> raw(radialLength);
    for (std::size_t index = 0; index < 4; ++index) {
        raw[index] = static_cast<std::byte>(static_cast<unsigned char>("KTLX"[index]));
    }
    writeBigEndian16(raw, 18, static_cast<std::uint16_t>(radialLength));
    writeBigEndian32(raw, 12, std::bit_cast<std::uint32_t>(90.0F));
    raw[20] = static_cast<std::byte>(1);
    raw[22] = static_cast<std::byte>(1);
    writeBigEndian32(raw, 24, std::bit_cast<std::uint32_t>(0.5F));
    writeBigEndian16(raw, 30, 2);
    writeBigEndian32(raw, 32, static_cast<std::uint32_t>(wideOffset));
    writeBigEndian32(raw, 36, static_cast<std::uint32_t>(narrowOffset));

    raw[wideOffset] = static_cast<std::byte>('D');
    raw[wideOffset + 1] = static_cast<std::byte>('R');
    raw[wideOffset + 2] = static_cast<std::byte>('E');
    raw[wideOffset + 3] = static_cast<std::byte>('F');
    writeBigEndian16(raw, wideOffset + 8, 5);
    writeBigEndian16(raw, wideOffset + 10, static_cast<std::uint16_t>(static_cast<std::int16_t>(0)));
    writeBigEndian16(raw, wideOffset + 12, 1000);
    raw[wideOffset + 19] = static_cast<std::byte>(8);
    writeBigEndian32(raw, wideOffset + 20, std::bit_cast<std::uint32_t>(2.0F));
    writeBigEndian32(raw, wideOffset + 24, std::bit_cast<std::uint32_t>(66.0F));
    for (std::size_t gate = 0; gate < 5; ++gate) {
        raw[wideOffset + 28 + gate] = static_cast<std::byte>(66);
    }

    raw[narrowOffset] = static_cast<std::byte>('D');
    raw[narrowOffset + 1] = static_cast<std::byte>('V');
    raw[narrowOffset + 2] = static_cast<std::byte>('E');
    raw[narrowOffset + 3] = static_cast<std::byte>('L');
    writeBigEndian16(raw, narrowOffset + 8, 3);
    writeBigEndian16(raw, narrowOffset + 10, static_cast<std::uint16_t>(static_cast<std::int16_t>(0)));
    writeBigEndian16(raw, narrowOffset + 12, 250);
    raw[narrowOffset + 19] = static_cast<std::byte>(8);
    writeBigEndian32(raw, narrowOffset + 20, std::bit_cast<std::uint32_t>(2.0F));
    writeBigEndian32(raw, narrowOffset + 24, std::bit_cast<std::uint32_t>(129.0F));
    for (std::size_t gate = 0; gate < 3; ++gate) {
        raw[narrowOffset + 28 + gate] = static_cast<std::byte>(129);
    }

    const auto decoded = decodeMessage31Chunk(raw, "KTLX");
    assert(decoded.rays.size() == 1);
    assert(decoded.rays.front().gateCount == 5);
}
