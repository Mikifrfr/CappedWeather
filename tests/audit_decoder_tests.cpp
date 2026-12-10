// P0-1..P0-4 decoder trust-boundary regressions.
// Worker lane: memory & concurrency.
//
// The netCDF and HDF5 cases build their own malformed containers in the temp
// directory, so they do not depend on the committed fixtures. A build without
// the dependency skips with a printed reason; a build that promised the
// dependency but reports the reader unavailable fails instead of passing.

#include "core/flash_rate_grid.hpp"
#include "core/glm_l2_reader.hpp"
#include "core/odim_reader.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#if defined(CAPPEDWEATHER_EXPECT_NETCDF)
#include <netcdf.h>
#endif
#if defined(CAPPEDWEATHER_EXPECT_HDF5)
#include <hdf5.h>
#endif

using namespace cappedweather;

namespace {

int failures = 0;

void checkImpl(const bool condition, const char* expression, const int line) {
    if (condition) return;
    std::cerr << "audit_decoder_tests.cpp:" << line << ": check failed: " << expression << '\n';
    ++failures;
}

#define CHECK(expression) checkImpl(static_cast<bool>(expression), #expression, __LINE__)

std::string tempPath(const char* stem, const char* extension) {
    static std::atomic<unsigned> counter{0};
    std::error_code error;
    std::filesystem::path directory = std::filesystem::temp_directory_path(error);
    if (error) directory = std::filesystem::current_path(error);
    return (directory / (std::string("cappedweather-audit-") + stem + "-" +
                         std::to_string(++counter) + extension))
        .string();
}

struct TempFile {
    std::string path;
    explicit TempFile(const char* stem) : path(tempPath(stem, ".tmp")) {}
    ~TempFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};

std::vector<std::byte> readFileBytes(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    if (size <= 0) return {};
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

// P0-4 defense in depth: the reader rejects non-finite coordinates, but
// FlashRateGrid is a public boundary of its own. A NaN must never reach the
// floor() -> int cell key.
void testFlashRateGridRejectsNonFiniteCoordinates() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    FlashRateGrid grid;
    grid.addFlash(nan, 35.0, -97.0);
    grid.addFlash(1000.0, nan, -97.0);
    grid.addFlash(1000.0, 35.0, nan);
    grid.addFlash(inf, 35.0, -97.0);
    grid.addFlash(1000.0, 35.0, inf);
    grid.addFlash(1000.0, 91.0, -97.0);
    grid.addFlash(1000.0, 35.0, -181.0);
    CHECK(grid.activeCellCount() == 0);

    // A finite flash still lands in exactly one cell.
    grid.addFlash(1000.0, 35.1, -97.1);
    CHECK(grid.activeCellCount() == 1);

    FlashRateGridConfig zeroCell;
    zeroCell.cellSizeDeg = 0.0;
    FlashRateGrid zero(zeroCell);
    zero.addFlash(1000.0, 35.1, -97.1);
    CHECK(zero.activeCellCount() == 0);

    FlashRateGridConfig nanCell;
    nanCell.cellSizeDeg = nan;
    FlashRateGrid bad(nanCell);
    bad.addFlash(1000.0, 35.1, -97.1);
    CHECK(bad.activeCellCount() == 0);
}

#if defined(CAPPEDWEATHER_EXPECT_NETCDF)

int createNetcdf(const std::string& path) {
    int ncid = -1;
    int status = nc_create(path.c_str(), NC_NETCDF4 | NC_CLOBBER, &ncid);
    if (status != NC_NOERR) {
        // A netCDF built without the HDF5 backend still supports classic files.
        status = nc_create(path.c_str(), NC_CLOBBER, &ncid);
    }
    if (status != NC_NOERR) {
        std::cerr << "netCDF create failed: " << nc_strerror(status) << '\n';
        ++failures;
        return -1;
    }
    return ncid;
}

bool ncOk(const int status, const char* what) {
    if (status == NC_NOERR) return true;
    std::cerr << what << ": " << nc_strerror(status) << '\n';
    ++failures;
    return false;
}

// Minimal GLM LCFA layout. `badExtentVar` names one whole-array variable whose
// declared dimension is 3 while number_of_flashes is 2: the exact P0-1 shape.
// `arrayAttr` puts a two-element scale_factor/add_offset attribute on
// flash_lat. `arrayProductTime` declares product_time as a 2-element variable.
bool writeGlmFile(const std::string& path, const char* badExtentVar, const char* arrayAttr,
                  const bool arrayProductTime) {
    const int ncid = createNetcdf(path);
    if (ncid < 0) return false;
    int flashDim = -1;
    int badDim = -1;
    if (!ncOk(nc_def_dim(ncid, "number_of_flashes", 2, &flashDim), "def number_of_flashes") ||
        !ncOk(nc_def_dim(ncid, "bad_extent", 3, &badDim), "def bad_extent")) {
        nc_close(ncid);
        return false;
    }

    const auto defineVariable = [&](const char* name, const nc_type type,
                                    const bool array) -> int {
        int varid = -1;
        if (!array) {
            if (nc_def_var(ncid, name, type, 0, nullptr, &varid) != NC_NOERR) return -1;
            return varid;
        }
        int dimid = flashDim;
        if (badExtentVar != nullptr && std::strcmp(name, badExtentVar) == 0) dimid = badDim;
        if (nc_def_var(ncid, name, type, 1, &dimid, &varid) != NC_NOERR) return -1;
        return varid;
    };

    int productTime = -1;
    if (!ncOk(nc_def_var(ncid, "product_time", NC_DOUBLE, arrayProductTime ? 1 : 0,
                         arrayProductTime ? &flashDim : nullptr, &productTime),
              "def product_time")) {
        nc_close(ncid);
        return false;
    }
    const int lat = defineVariable("flash_lat", NC_DOUBLE, true);
    const int lon = defineVariable("flash_lon", NC_DOUBLE, true);
    const int timeOffset = defineVariable("flash_time_offset_of_first_event", NC_DOUBLE, true);
    const int energy = defineVariable("flash_energy", NC_DOUBLE, true);
    const int area = defineVariable("flash_area", NC_DOUBLE, true);
    const int id = defineVariable("flash_id", NC_INT, true);
    if (lat < 0 || lon < 0 || timeOffset < 0 || energy < 0 || area < 0 || id < 0) {
        std::cerr << "netCDF variable definition failed\n";
        ++failures;
        nc_close(ncid);
        return false;
    }
    if (arrayAttr != nullptr) {
        const double values[2] = {1.0, 2.0};
        if (!ncOk(nc_put_att_double(ncid, lat, arrayAttr, NC_DOUBLE, 2, values),
                  "put array attribute")) {
            nc_close(ncid);
            return false;
        }
    }
    if (!ncOk(nc_enddef(ncid), "enddef")) {
        nc_close(ncid);
        return false;
    }

    if (arrayProductTime) {
        const double times[2] = {0.0, 1.0};
        nc_put_var_double(ncid, productTime, times);
    } else {
        const double time = 0.0;
        nc_put_var_double(ncid, productTime, &time);
    }
    const double latValues[3] = {35.0, 36.0, 37.0};
    const double lonValues[3] = {-97.0, -96.0, -95.0};
    const double offsetValues[3] = {10.0, 20.0, 30.0};
    const double energyValues[3] = {100.0, 200.0, 300.0};
    const double areaValues[3] = {1.0e6, 2.0e6, 3.0e6};
    nc_put_var_double(ncid, lat, latValues);
    nc_put_var_double(ncid, lon, lonValues);
    nc_put_var_double(ncid, timeOffset, offsetValues);
    nc_put_var_double(ncid, energy, energyValues);
    nc_put_var_double(ncid, area, areaValues);
    const int ids[3] = {1, 2, 3};
    nc_put_var_int(ncid, id, ids);
    return ncOk(nc_close(ncid), "close");
}

// P0-1: every whole-array read needs its declared extent to equal
// number_of_flashes. A larger variable must fail the read, not overrun the
// staging vector. flash_id is read by its own nc_get_var_int() path.
void testGlmExtentMismatchRejected() {
    if (!glmL2ReaderAvailable()) {
        std::cerr << "netCDF is linked but the GLM reader reports unavailable\n";
        ++failures;
        return;
    }
    for (const char* variable :
         {"flash_time_offset_of_first_event", "flash_lat", "flash_lon", "flash_energy",
          "flash_area", "flash_id"}) {
        TempFile file("glm-extent");
        CHECK(writeGlmFile(file.path, variable, nullptr, false));
        const auto result = readGlmL2Lcfa(file.path);
        CHECK(!result.has_value());
    }

    // product_time is a scalar. A 2-element variable must be read through
    // nc_get_var1_double and rejected when it is not scalar.
    TempFile file("glm-product-time");
    CHECK(writeGlmFile(file.path, nullptr, nullptr, true));
    CHECK(!readGlmL2Lcfa(file.path).has_value());
}

// P0-1: scale_factor/add_offset/_FillValue are scalar attributes in the GLM
// spec. An array attribute must fail closed instead of writing N doubles into
// one stack value.
void testGlmArrayAttributesRejected() {
    if (!glmL2ReaderAvailable()) return;
    for (const char* attribute : {"scale_factor", "add_offset"}) {
        TempFile file("glm-attr");
        CHECK(writeGlmFile(file.path, nullptr, attribute, false));
        CHECK(!readGlmL2Lcfa(file.path).has_value());
    }
}

// P0-4: NaN/Inf flash coordinates never become a LightningFlash and never
// reach FlashRateGrid::addFlash's floor() -> int cell key.
void testGlmNonFiniteFlashCoordinatesRejected() {
    if (!glmL2ReaderAvailable()) return;
    TempFile file("glm-nan");
    const int ncid = createNetcdf(file.path);
    CHECK(ncid >= 0);
    if (ncid < 0) return;
    int flashDim = -1;
    CHECK(ncOk(nc_def_dim(ncid, "number_of_flashes", 3, &flashDim), "def dim"));
    int productTime = -1;
    int lat = -1, lon = -1, timeOffset = -1, energy = -1, area = -1, id = -1;
    CHECK(ncOk(nc_def_var(ncid, "product_time", NC_DOUBLE, 0, nullptr, &productTime), "def pt"));
    CHECK(ncOk(nc_def_var(ncid, "flash_lat", NC_DOUBLE, 1, &flashDim, &lat), "def lat"));
    CHECK(ncOk(nc_def_var(ncid, "flash_lon", NC_DOUBLE, 1, &flashDim, &lon), "def lon"));
    CHECK(ncOk(nc_def_var(ncid, "flash_time_offset_of_first_event", NC_DOUBLE, 1, &flashDim,
                          &timeOffset),
              "def offset"));
    CHECK(ncOk(nc_def_var(ncid, "flash_energy", NC_DOUBLE, 1, &flashDim, &energy), "def energy"));
    CHECK(ncOk(nc_def_var(ncid, "flash_area", NC_DOUBLE, 1, &flashDim, &area), "def area"));
    CHECK(ncOk(nc_def_var(ncid, "flash_id", NC_INT, 1, &flashDim, &id), "def id"));
    CHECK(ncOk(nc_enddef(ncid), "enddef"));

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double productTimeValue = 5.0;
    nc_put_var_double(ncid, productTime, &productTimeValue);
    const double latValues[4] = {nan, 35.0, inf, 36.0};
    const double lonValues[4] = {-97.0, -97.0, -97.0, nan};
    const double offsetValues[4] = {10.0, 20.0, nan, 40.0};
    const double energyValues[4] = {nan, 123.0, 0.0, 0.0};
    const double areaValues[4] = {inf, 4.0e6, 0.0, 0.0};
    nc_put_var_double(ncid, lat, latValues);
    nc_put_var_double(ncid, lon, lonValues);
    nc_put_var_double(ncid, timeOffset, offsetValues);
    nc_put_var_double(ncid, energy, energyValues);
    nc_put_var_double(ncid, area, areaValues);
    const int ids[4] = {7, 8, 9, 10};
    nc_put_var_int(ncid, id, ids);
    CHECK(ncOk(nc_close(ncid), "close"));

    const auto flashes = readGlmL2Lcfa(file.path);
    CHECK(flashes.has_value());
    if (!flashes.has_value()) return;
    CHECK(flashes->size() == 1);
    if (flashes->empty()) return;
    const LightningFlash& flash = flashes->front();
    CHECK(flash.id == 8);
    CHECK(std::fabs(flash.latitudeDeg - 35.0) < 1e-9);
    CHECK(std::fabs(flash.longitudeDeg - (-97.0)) < 1e-9);
    CHECK(std::isfinite(flash.timeEpochSec));
    CHECK(std::isfinite(flash.energyJ));
    CHECK(std::isfinite(flash.areaKm2));
    CHECK(std::fabs(flash.energyJ - 123.0) < 1e-9);
    CHECK(std::fabs(flash.areaKm2 - 4.0) < 1e-9);
    for (const auto& each : *flashes) {
        CHECK(std::isfinite(each.latitudeDeg));
        CHECK(std::isfinite(each.longitudeDeg));
        CHECK(std::isfinite(each.timeEpochSec));
    }
}

void runNetcdfTests() {
    testGlmExtentMismatchRejected();
    testGlmArrayAttributesRejected();
    testGlmNonFiniteFlashCoordinatesRejected();
}

#else

void runNetcdfTests() {
    std::cout << "skip: GLM netCDF tests (build has no netCDF)\n";
}

#endif // CAPPEDWEATHER_EXPECT_NETCDF

#if defined(CAPPEDWEATHER_EXPECT_HDF5)

void h5ScalarDouble(const hid_t object, const char* name, const double value) {
    const hid_t space = H5Screate(H5S_SCALAR);
    const hid_t attr = H5Acreate2(object, name, H5T_NATIVE_DOUBLE, space, H5P_DEFAULT,
                                  H5P_DEFAULT);
    if (attr >= 0) {
        H5Awrite(attr, H5T_NATIVE_DOUBLE, &value);
        H5Aclose(attr);
    } else {
        ++failures;
    }
    H5Sclose(space);
}

void h5ScalarString(const hid_t object, const char* name, const char* value) {
    const hid_t type = H5Tcopy(H5T_C_S1);
    H5Tset_size(type, std::strlen(value) + 1);
    H5Tset_strpad(type, H5T_STR_NULLTERM);
    const hid_t space = H5Screate(H5S_SCALAR);
    const hid_t attr = H5Acreate2(object, name, type, space, H5P_DEFAULT, H5P_DEFAULT);
    if (attr >= 0) {
        H5Awrite(attr, type, value);
        H5Aclose(attr);
    } else {
        ++failures;
    }
    H5Sclose(space);
    H5Tclose(type);
}

// P0-2 shape: a fixed-length string attribute with two elements.
void h5FixedStringArray(const hid_t object, const char* name, const char* const values[2]) {
    constexpr std::size_t width = 8;
    const hid_t type = H5Tcopy(H5T_C_S1);
    H5Tset_size(type, width);
    H5Tset_strpad(type, H5T_STR_NULLTERM);
    const hsize_t dims[1] = {2};
    const hid_t space = H5Screate_simple(1, dims, nullptr);
    const hid_t attr = H5Acreate2(object, name, type, space, H5P_DEFAULT, H5P_DEFAULT);
    if (attr >= 0) {
        char buffer[2 * width] = {};
        for (std::size_t index = 0; index < 2; ++index) {
            std::memcpy(buffer + index * width, values[index],
                        std::min(width - 1, std::strlen(values[index])));
        }
        H5Awrite(attr, type, buffer);
        H5Aclose(attr);
    } else {
        ++failures;
    }
    H5Sclose(space);
    H5Tclose(type);
}

// P0-2 shape: a variable-length string attribute with two elements.
void h5VariableStringArray(const hid_t object, const char* name, const char* const values[2]) {
    const hid_t type = H5Tcopy(H5T_C_S1);
    H5Tset_size(type, H5T_VARIABLE);
    const hsize_t dims[1] = {2};
    const hid_t space = H5Screate_simple(1, dims, nullptr);
    const hid_t attr = H5Acreate2(object, name, type, space, H5P_DEFAULT, H5P_DEFAULT);
    if (attr >= 0) {
        H5Awrite(attr, type, values);
        H5Aclose(attr);
    } else {
        ++failures;
    }
    H5Sclose(space);
    H5Tclose(type);
}

hid_t h5Group(const hid_t parent, const char* name) {
    const hid_t group = H5Gcreate2(parent, name, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
    if (group < 0) ++failures;
    return group;
}

hid_t h5Dataset(const hid_t file, const int index, const double elevation, const double nbins,
                const double nrays, const double rstart, const double rscale) {
    char name[32];
    std::snprintf(name, sizeof(name), "dataset%d", index);
    const hid_t dataset = h5Group(file, name);
    if (dataset < 0) return dataset;
    const hid_t where = h5Group(dataset, "where");
    if (where < 0) return dataset;
    h5ScalarDouble(where, "elangle", elevation);
    h5ScalarDouble(where, "nbins", nbins);
    h5ScalarDouble(where, "nrays", nrays);
    h5ScalarDouble(where, "rstart", rstart);
    h5ScalarDouble(where, "rscale", rscale);
    H5Gclose(where);
    return dataset;
}

// quantityStyle: 0 scalar, 1 fixed 2-element array, 2 variable 2-element array.
void h5AddMoment(const hid_t dataset, const int rayCount, const char* quantity,
                 const int quantityStyle) {
    const hid_t data1 = h5Group(dataset, "data1");
    if (data1 < 0) return;
    const hid_t what = h5Group(data1, "what");
    if (what < 0) return;
    if (quantityStyle == 1) {
        const char* values[2] = {quantity, "XXXX"};
        h5FixedStringArray(what, "quantity", values);
    } else if (quantityStyle == 2) {
        const char* values[2] = {quantity, "XXXX"};
        h5VariableStringArray(what, "quantity", values);
    } else {
        h5ScalarString(what, "quantity", quantity);
    }
    h5ScalarDouble(what, "gain", 0.5);
    h5ScalarDouble(what, "offset", 0.0);
    h5ScalarDouble(what, "nodata", 255.0);
    h5ScalarDouble(what, "undetect", 0.0);
    H5Gclose(what);

    const hsize_t dims[2] = {static_cast<hsize_t>(rayCount), 4};
    const hid_t space = H5Screate_simple(2, dims, nullptr);
    const hid_t data = H5Dcreate2(data1, "data", H5T_NATIVE_UINT16, space, H5P_DEFAULT,
                                  H5P_DEFAULT, H5P_DEFAULT);
    if (data >= 0) {
        std::vector<std::uint16_t> values(static_cast<std::size_t>(rayCount) * 4, 0);
        for (std::size_t index = 0; index < values.size(); ++index) {
            values[index] = static_cast<std::uint16_t>(index % 4 == 0 ? 0 : index % 4 == 1 ? 1
                                                                                            : 2 + index % 4);
        }
        H5Dwrite(data, H5T_NATIVE_UINT16, H5S_ALL, H5S_ALL, H5P_DEFAULT, values.data());
        H5Dclose(data);
    } else {
        ++failures;
    }
    H5Sclose(space);
    H5Gclose(data1);
}

void h5NanAzimuthArrays(const hid_t dataset, const int rays) {
    const hid_t how = h5Group(dataset, "how");
    if (how < 0) return;
    const hsize_t dims[1] = {static_cast<hsize_t>(rays)};
    const hid_t space = H5Screate_simple(1, dims, nullptr);
    std::vector<double> values(static_cast<std::size_t>(rays),
                               std::numeric_limits<double>::quiet_NaN());
    for (const char* name : {"startazA", "stopazA"}) {
        const hid_t attr = H5Acreate2(how, name, H5T_NATIVE_DOUBLE, space, H5P_DEFAULT,
                                      H5P_DEFAULT);
        if (attr >= 0) {
            H5Awrite(attr, H5T_NATIVE_DOUBLE, values.data());
            H5Aclose(attr);
        } else {
            ++failures;
        }
    }
    H5Sclose(space);
    H5Gclose(how);
}

void h5ScalarNanStartAzimuth(const hid_t dataset) {
    const hid_t how = h5Group(dataset, "how");
    if (how < 0) return;
    h5ScalarDouble(how, "startazA", std::numeric_limits<double>::quiet_NaN());
    H5Gclose(how);
}

std::optional<DecodedChunk> readOdimFile(const TempFile& file, std::string* error) {
    const auto bytes = readFileBytes(file.path);
    if (bytes.empty()) {
        std::cerr << "HDF5 test file could not be read back\n";
        ++failures;
        return std::nullopt;
    }
    return readOdimPvol(bytes, "test", error);
}

// P0-2: a 2-element fixed-length or variable-length string attribute must be
// rejected before H5Aread. The first element is deliberately "DBZH": a reader
// that trusted the dataspace would accept the malformed dataset.
void testOdimArrayStringAttributes() {
    if (!odimReaderAvailable()) {
        std::cerr << "HDF5 is linked but the ODIM reader reports unavailable\n";
        ++failures;
        return;
    }
    for (const int style : {1, 2}) {
        TempFile file("odim-string-array");
        const hid_t h5 = H5Fcreate(file.path.c_str(), H5F_ACC_TRUNC, H5P_DEFAULT, H5P_DEFAULT);
        CHECK(h5 >= 0);
        if (h5 < 0) continue;
        const hid_t malformed = h5Dataset(h5, 1, 0.5, 4, 1, 0.0, 250.0);
        h5AddMoment(malformed, 1, "DBZH", style);
        H5Gclose(malformed);
        const hid_t valid = h5Dataset(h5, 2, 1.5, 4, 1, 0.0, 250.0);
        h5AddMoment(valid, 1, "DBZH", 0);
        H5Gclose(valid);
        H5Fclose(h5);

        std::string error;
        const auto chunk = readOdimFile(file, &error);
        CHECK(chunk.has_value());
        if (!chunk.has_value()) continue;
        CHECK(chunk->rejectedBlocks == 1);
        CHECK(chunk->rays.size() == 1);
        if (!chunk->rays.empty()) {
            CHECK(std::fabs(chunk->rays.front().elevationDegrees - 1.5F) < 0.01F);
        }
    }
}

// P0-3: NaN geometry values must reject the dataset before size_t/llround, and
// NaN azimuth arrays must be sanitized to finite rays (never sorted).
void testOdimNonFiniteGeometry() {
    if (!odimReaderAvailable()) return;
    TempFile file("odim-nan");
    const hid_t h5 = H5Fcreate(file.path.c_str(), H5F_ACC_TRUNC, H5P_DEFAULT, H5P_DEFAULT);
    CHECK(h5 >= 0);
    if (h5 < 0) return;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double invalid[5][5] = {
        {nan, 4.0, 1.0, 0.0, 250.0},
        {0.5, nan, 1.0, 0.0, 250.0},
        {0.5, 4.0, nan, 0.0, 250.0},
        {0.5, 4.0, 1.0, inf, 250.0},
        {0.5, 4.0, 1.0, 0.0, nan},
    };
    for (int index = 0; index < 5; ++index) {
        const hid_t dataset = h5Dataset(h5, index + 1, invalid[index][0], invalid[index][1],
                                        invalid[index][2], invalid[index][3],
                                        invalid[index][4]);
        h5AddMoment(dataset, 1, "DBZH", 0);
        H5Gclose(dataset);
    }
    // Valid geometry, but how/startazA + stopazA are 2-element NaN arrays.
    const hid_t nanAzimuth = h5Dataset(h5, 6, 0.5, 4, 2, 0.0, 250.0);
    h5NanAzimuthArrays(nanAzimuth, 2);
    h5AddMoment(nanAzimuth, 2, "DBZH", 0);
    H5Gclose(nanAzimuth);
    // Valid geometry, but scalar startazA is NaN: sanitized to uniform.
    const hid_t scalarNan = h5Dataset(h5, 7, 1.5, 4, 1, 0.0, 250.0);
    h5ScalarNanStartAzimuth(scalarNan);
    h5AddMoment(scalarNan, 1, "DBZH", 0);
    H5Gclose(scalarNan);
    H5Fclose(h5);

    std::string error;
    const auto chunk = readOdimFile(file, &error);
    CHECK(chunk.has_value());
    if (!chunk.has_value()) return;
    CHECK(chunk->rejectedBlocks == 5);
    CHECK(chunk->rays.size() == 3);
    bool sawHalfTurn = false;
    for (const auto& ray : chunk->rays) {
        CHECK(std::isfinite(ray.azimuthDegrees));
        CHECK(std::isfinite(ray.elevationDegrees));
        CHECK(ray.azimuthDegrees >= 0.0F);
        CHECK(ray.azimuthDegrees < 360.0F);
        if (std::fabs(ray.azimuthDegrees - 180.0F) < 0.01F) sawHalfTurn = true;
    }
    // Two rays from the NaN-array dataset are uniform 0/180, and the scalar-NaN
    // dataset falls back to 0: the reader sanitized instead of sorting NaN.
    CHECK(sawHalfTurn);
}

void runHdf5Tests() {
    testOdimArrayStringAttributes();
    testOdimNonFiniteGeometry();
}

#else

void runHdf5Tests() {
    std::cout << "skip: ODIM HDF5 tests (build has no HDF5)\n";
}

#endif // CAPPEDWEATHER_EXPECT_HDF5

} // namespace

int runAuditDecoderTests() {
    testFlashRateGridRejectsNonFiniteCoordinates();
    runNetcdfTests();
    runHdf5Tests();
    if (failures != 0) {
        std::cerr << "audit decoder lane: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "audit decoder lane passed\n";
    return 0;
}
