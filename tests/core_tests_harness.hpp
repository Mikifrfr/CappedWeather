#include "core/level2_primitives.hpp"
#include "core/level2_decoder.hpp"
#include "core/product.hpp"
#include "core/radar_catalog.hpp"
#include "core/radar_geometry.hpp"
#include "core/scan_diagnostics.hpp"
#include "core/velocity_processing.hpp"
#include "core/vad.hpp"
#include "core/bright_band.hpp"
#include "core/bunkers.hpp"
#include "core/hail_swath.hpp"
#include "core/hrrr_frame.hpp"
#include "core/lambert.hpp"
#include "core/goes_frame.hpp"
#include "core/fixedgrid.hpp"
#include "core/mosaic_frame.hpp"
#include "core/sounding.hpp"
#include "core/srh.hpp"
#include "core/tbss_detector.hpp"
#include "core/zdr_column.hpp"
#include "core/lightning_jump.hpp"
#include "core/flash_rate_grid.hpp"
#include "core/glm_l2_reader.hpp"
#include "core/odim_reader.hpp"
#include "core/radar_lightning_fusion.hpp"
#include "core/circulation_detector.hpp"
#include "core/hail_detector.hpp"
#include "core/debris_detector.hpp"
#include "core/shear_grid.hpp"
#include "core/storm_tracker.hpp"
#include "core/volume_brick.hpp"
#include "core/volume_spill.hpp"
#include "core/derived_products.hpp"

#include <array>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <random>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

using namespace cappedweather;

// Shared harness for the split core tests. Every test translation unit
// includes this header; the single main runner in core_tests.cpp keeps the
// original invocation order.

#undef assert

inline void check(const bool condition, const char* expression, const char* file,
                    const int line) {
    if (!condition) {
        std::cerr << file << ':' << line << ": check failed: " << expression << std::endl;
        std::exit(EXIT_FAILURE);
    }
}

#define assert(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

// Synthetic chunk/ray builders and fixture helpers shared by the test lanes.
DecodedRay syntheticDerivedRay(const float azimuth, const std::uint8_t elevationNumber,
                               const float elevationDegrees, const double reflectivityDbz);
DecodedRay syntheticRainRay(const float azimuth, const std::uint8_t elevationNumber,
                            const float elevationDegrees, const int firstGateMeters,
                            const int gateSpacingMeters, const std::size_t gateCount,
                            const double reflectivityDbz, const bool echo = true);
void attachRainCorrelation(DecodedRay& ray, const double correlationCoefficient);
DecodedChunk rainVolume(const std::string& radarId, const double reflectivityDbz,
                        const std::size_t gateCount = 16, const double topReflectivityDbz = 40.0,
                        const bool echo = true);
void attachRainDifferentialReflectivity(DecodedRay& ray,
                                        const double differentialReflectivityDb);
void attachRainSpecificDifferentialPhase(DecodedRay& ray, const double kdpDegreesPerKm);
RadarStormFeature syntheticFeature(const double lat, const double lon, const double dbz,
                                                 const bool rotating = false);
DecodedRay syntheticVadRay(const float azimuth, const std::uint8_t elevationNumber,
                           const float elevationDegrees, const double radialVelocity);
DecodedRay syntheticZdrRay(const float azimuth, const std::uint8_t elevationNumber,
                           const float elevationDegrees, const double zdrDb,
                           const double reflectivityDbz, const int firstGateMeters = 0,
                           const std::size_t gateCount = 40);
DecodedRay syntheticBrightBandRay(const float azimuth, const std::uint8_t elevationNumber,
                                  const float elevationDegrees);
DecodedRay syntheticTbssRay(const float azimuth, const std::uint8_t elevationNumber,
                            const float elevationDegrees, const double coreDbz = 65.0,
                            const std::size_t spikeGates = 10);
VadLevel syntheticVadLevel(const double heightMslMeters, const double uEast, const double vNorth,
                           const std::size_t gates = 200,
                           const VadQuality quality = VadQuality::Good);
std::string fixturePath(const char* name);
void writeBigEndian16(std::vector<std::byte>& bytes, const std::size_t offset, const std::uint16_t value);
void writeBigEndian32(std::vector<std::byte>& bytes, const std::size_t offset, const std::uint32_t value);
DecodedRay syntheticFusionRay(const float azimuth, const ProductKind product,
                              const std::uint16_t encoded);
std::vector<std::byte> readFixtureBytes(const char* name);
DecodedRay syntheticCoupletRay(const float azimuth, const std::uint8_t elevationNumber,
                               const float elevationDegrees, const double reflectivityDbz);
std::vector<std::vector<float>> coupletGrid(const DecodedChunk& chunk, const float neg,
                                            const float pos, const std::size_t firstGate,
                                            const std::size_t lastGate);
DecodedChunk twoTiltCoupletChunk(const double reflDbz, const float lowElev = 0.5F,
                                 const float highElev = 4.0F, const float azA = 90.0F,
                                 const float azB = 91.0F);
DecodedRay syntheticHailRay(const float azimuth, const double vilKgPerM2,
                            const double echoTopKft, const double reflectivityDbz,
                            const std::size_t firstGate = 150, const std::size_t lastGate = 159);
DecodedRay syntheticTdsRay(const float azimuth, const double cc, const double refDbz,
                           const double zdrDb = 0.5);
CirculationDetection syntheticTdsParent(double lat, double lon);

// Test entry points, one per lane.
void testProducts();
void testDerivedProducts();
void testDerivedEchoTopLowerBoundWithMissingUpperData();
void testDerivedProductsRequireVolumeDepth();
void testCrefIsColumnMax();
void testCappiInterpolatesAndClamps();
void testDerivedSupportGate();
void testZrRateRelation();
void testRainfallAccumulationClosedForm();
void testRainfallClutterGuard();
void testRainfallDualPolVeto();
void testRainfallBeamHeightGuard();
void testRainfallGapClamping();
void testRainfallGeometryRemap();
void testRainfallIncompleteCoverage();
void testRainfallSentinelConvention();
void testRainfallInvalidWindows();
void testRainfallPartialReferenceRays();
void testDualPolRateRelations();
void testRainfallZdrAccumulationClosedForm();
void testRainfallKdpAccumulationClosedForm();
void testRainfallDualPolClampFlags();
void testRainfallDualPolUnavailable();
void testRainfallDualPolGuardParity();
void testStormTracker();
void testVolumeSpillRoundTrip();
void testDerivedProductsSupportNegativeFirstGate();
void testCatalog();
void testOperaCatalog();
void testBinaryPrimitives();
void testNativeEncodings();
void testRadarGeometry();
void testScanDiagnostics();
void testVelocityProcessing();
void testZdrColumns();
void testBrightBand();
void testTbss();
void testBunkers();
void testSrh();
void testHailSwaths();
void testSounding();
void testLambert();
void testHrrrFixture();
void testFixedGrid();
void testGoesFixture();
void testGoes08Fixture();
void testMosaicFrame();
void testVadProfile();
void testMessage31MomentLayout();
void testMessage31SixteenBitMoment();
void testMessage31SentinelConvention();
void testMessage31MalformedInputs();
void testOptionalRealChunk();
void testLightningJumpDetection();
void testLightningJumpNoiseFloor();
void testFlashRateGrid();
void testFlashRateGridUsesConfiguredDetectorAndPrunes();
void testRadarLightningFusion();
void testRadarLightningFusionSplitCut();
void testGlmL2Keys();
void testGlmReaderBuildContract();
void testRainfallDualPolRealArchive();
void testLevel2VolumeCoveragePattern();
void testLevel2VolumeCoveragePatternSyntheticBytesOnly();
void testMessage31RealArchiveChunkSentinelConvention();
void testOdimSentinelConvention();
void testOdimMinimalContainerMixedSentinels();
void testMomentSentinelConventionFlipsBetweenFormats();
void testSpillCarriesMomentEncoding();
void testOdimReader();
void testOdimAzimuthConvention();
void testOdimNyquistFromHow();
void testOdimDualPolAbsentOnSinglePolVolumes();
void testOdimDualPolFromRealDwdSweeps();
void testOdimDualPolSpecShapedDataset();
void testSlantRangeVerticalBeam();
void testLightningJumpSanitizedAndFarFuturePoll();
void testStormTrackerClearAndFixCap();
void testStormTrackerMotionPrediction();
void testStormTrackerSplitParent();
void testStormTrackerIntensityGate();
void testCirculationMesocyclonePositive();
void testCirculationTvsClassification();
void testCirculationReflectivityVeto();
void testCirculationSingleTiltVeto();
void testCirculationDealiasAndWeakVeto();
void testCirculationOverUnfoldVeto();
void testVelocityRespectsRayNyquist();
void testVelocityConditionalUnfold();
void testCirculationSameSign();
void testCirculationSingleTiltTvsOptIn();
void testShearGridFindsCouplet();
void testCirculationShallowVeto();
void testShearWatchQuietUniformFlow();
void testCirculationMisalignedAndGapVeto();
void testHailTierBoundaries();
void testHailCorePositive();
void testHailVetoes();
void testHailZeroTopNeverDivides();
void testHailClustering();
void testTdsPositive();
void testTdsContrastVeto();
void testTdsVetoes();
void testTdsNanParentFailsClosed();
void testDecodedRayLegacyGeometryMaxGates();
void testVolumeBrickTrilinear();
void testVolumeBrick();
void testVolumeBrickFillsBetweenTilts();
void testVolumeBrickDoesNotFillOneCone();
void testOdimParallelDecode();
