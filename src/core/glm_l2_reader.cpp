#include "core/glm_l2_reader.hpp"
#include "core/hdf5_serial.hpp"

#include <cmath>
#include <cstdio>
#include <mutex>

#ifdef CAPPEDWEATHER_HAS_NETCDF
#include <netcdf.h>
#endif

namespace cappedweather {

namespace {

// days-from-civil (Howard Hinnant): days since 1970-01-01.
std::int64_t daysFromCivil(std::int64_t y, const unsigned m, const unsigned d) {
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

} // namespace

std::string glmLcfaPrefix(const int year, const int dayOfYear, const int hour) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "GLM-L2-LCFA/%04d/%03d/%02d/", year, dayOfYear, hour);
    return buffer;
}

std::optional<std::int64_t> parseGlmLcfaStartTime(const std::string& fileName) {
    if (fileName.find("GLM-L2-LCFA") == std::string::npos) {
        return std::nullopt;
    }
    // Scan tokens split by '_' for "s" + 14 digits: YYYY JJJ HH MM SS t(enths).
    std::size_t pos = 0;
    while (pos < fileName.size()) {
        const std::size_t next = fileName.find('_', pos);
        const std::string token = fileName.substr(pos, next == std::string::npos ? next : next - pos);
        if (token.size() == 15 && token[0] == 's' &&
            token.find_first_not_of("0123456789", 1) == std::string::npos) {
            // Digits-only checked above, so stoi cannot throw; guard anyway
            // against future format drift.
            try {
                const int year = std::stoi(token.substr(1, 4));
                const int doy = std::stoi(token.substr(5, 3));
                const int hour = std::stoi(token.substr(8, 2));
                const int minute = std::stoi(token.substr(10, 2));
                const int second = std::stoi(token.substr(12, 2));
                if (doy < 1 || doy > 366 || hour > 23 || minute > 59 || second > 60) {
                    return std::nullopt;
                }
                const std::int64_t days = daysFromCivil(year, 1, 1) + (doy - 1);
                return days * 86400 + hour * 3600 + minute * 60 + second;
            } catch (...) {
                return std::nullopt;
            }
        }
        if (next == std::string::npos) {
            break;
        }
        pos = next + 1;
    }
    return std::nullopt;
}

bool glmL2ReaderAvailable() {
#ifdef CAPPEDWEATHER_HAS_NETCDF
    return true;
#else
    return false;
#endif
}

#ifdef CAPPEDWEATHER_HAS_NETCDF
namespace {

// Attribute reads must be scalar: nc_get_att_double() writes the attribute's
// full declared extent, so an array attribute would overwrite the output.
enum class AttrStatus { Missing, Ok, Malformed };

AttrStatus readScalarAttrDouble(const int ncid, const int varid, const char* name, double& out) {
    nc_type type = NC_NAT;
    std::size_t length = 0;
    if (nc_inq_att(ncid, varid, name, &type, &length) != NC_NOERR) {
        return AttrStatus::Missing;
    }
    if (length != 1 || (type != NC_BYTE && type != NC_UBYTE && type != NC_SHORT &&
                        type != NC_USHORT && type != NC_INT && type != NC_UINT &&
                        type != NC_INT64 && type != NC_UINT64 && type != NC_FLOAT &&
                        type != NC_DOUBLE)) {
        return AttrStatus::Malformed;
    }
    if (nc_get_att_double(ncid, varid, name, &out) != NC_NOERR) {
        return AttrStatus::Malformed;
    }
    return AttrStatus::Ok;
}

// Whole-array reads write the variable's declared extent. Require exactly the
// requested element count so a malformed file cannot overrun the staging buffer.
bool oneDimensionalExtent(const int ncid, const int varid, const std::size_t expected) {
    int ndims = -1;
    if (nc_inq_varndims(ncid, varid, &ndims) != NC_NOERR || ndims != 1) {
        return false;
    }
    int dimid = -1;
    std::size_t length = 0;
    if (nc_inq_vardimid(ncid, varid, &dimid) != NC_NOERR ||
        nc_inq_dimlen(ncid, dimid, &length) != NC_NOERR) {
        return false;
    }
    return length == expected;
}

// Scalar variable read through nc_get_var1_double(): never trusts the variable
// extent for a single-value output.
bool readScalarVarDouble(const int ncid, const int varid, double& out) {
    int ndims = -1;
    if (nc_inq_varndims(ncid, varid, &ndims) != NC_NOERR || ndims > 1) {
        return false;
    }
    if (ndims == 1) {
        int dimid = -1;
        std::size_t length = 0;
        if (nc_inq_vardimid(ncid, varid, &dimid) != NC_NOERR ||
            nc_inq_dimlen(ncid, dimid, &length) != NC_NOERR || length != 1) {
            return false;
        }
    }
    const std::size_t index[1] = {0};
    return nc_get_var1_double(ncid, varid, index, &out) == NC_NOERR;
}

// GLM LCFA stores unsigned integer fields in signed netCDF types and marks
// them with _Unsigned. netCDF-C does not reinterpret the values for a double
// read, so negative raw codes need the signed-width bias added before scaling.
bool hasUnsignedAttribute(const int ncid, const int varid) {
    nc_type type = NC_NAT;
    std::size_t length = 0;
    if (nc_inq_att(ncid, varid, "_Unsigned", &type, &length) != NC_NOERR) {
        return false;
    }
    if (type != NC_CHAR || length == 0 || length > 8) {
        return false;
    }
    char text[8] = {};
    if (nc_get_att_text(ncid, varid, "_Unsigned", text) != NC_NOERR) {
        return false;
    }
    std::string value(text, length);
    const auto terminator = value.find('\0');
    if (terminator != std::string::npos) value.resize(terminator);
    return value == "true";
}

// Reads a 1-D variable as double, applying scale_factor/add_offset attributes.
// Returns false when the variable is missing or its declared shape is unsafe.
bool readVarScaled(const int ncid, const char* name, const std::size_t count,
                   std::vector<double>& out, double& fillValue) {
    int varid = -1;
    if (nc_inq_varid(ncid, name, &varid) != NC_NOERR) {
        return false;
    }
    if (!oneDimensionalExtent(ncid, varid, count)) {
        return false;
    }
    nc_type varType = NC_NAT;
    if (nc_inq_vartype(ncid, varid, &varType) != NC_NOERR) {
        return false;
    }
    out.assign(count, 0.0);
    if (nc_get_var_double(ncid, varid, out.data()) != NC_NOERR) {
        return false;
    }
    double scale = 1.0;
    switch (readScalarAttrDouble(ncid, varid, "scale_factor", scale)) {
    case AttrStatus::Malformed: return false;
    case AttrStatus::Missing: scale = 1.0; break;
    case AttrStatus::Ok: break;
    }
    double offset = 0.0;
    switch (readScalarAttrDouble(ncid, varid, "add_offset", offset)) {
    case AttrStatus::Malformed: return false;
    case AttrStatus::Missing: offset = 0.0; break;
    case AttrStatus::Ok: break;
    }
    double fill = 0.0;
    fillValue = 0.0;
    bool hasFill = false;
    switch (readScalarAttrDouble(ncid, varid, "_FillValue", fill)) {
    case AttrStatus::Malformed: return false;
    case AttrStatus::Missing: break;
    case AttrStatus::Ok:
        fillValue = fill;
        hasFill = true;
        break;
    }
    if (!std::isfinite(scale) || !std::isfinite(offset)) {
        return false;
    }
    double unsignedOffset = 0.0;
    if (hasUnsignedAttribute(ncid, varid)) {
        if (varType == NC_SHORT) {
            unsignedOffset = 65536.0;
        } else if (varType == NC_INT) {
            unsignedOffset = 4294967296.0;
        }
    }
    const double rawFill = hasFill ? fillValue : 0.0;
    for (double& v : out) {
        const double raw = v;
        const double unsignedRaw = raw < 0.0 ? raw + unsignedOffset : raw;
        // Exact compare is intentional: _FillValue sentinels are small integers
        // exactly representable as doubles, not computed floats.
        if (hasFill && (raw == rawFill || unsignedRaw == rawFill)) {
            v = fillValue; // keep raw sentinel for the caller to filter
            continue;
        }
        v = unsignedRaw * scale + offset;
    }
    return true;
}

} // namespace
#endif

std::optional<std::vector<LightningFlash>> readGlmL2Lcfa(const std::string& path) {
#ifdef CAPPEDWEATHER_HAS_NETCDF
    // Shared process-wide lock: netCDF-4 rides on the same non-threadsafe
    // HDF5 as the ODIM reader, which decodes on a different pool.
    const Hdf5SerialLock hdf5Lock;
    (void)hdf5Lock;
    int ncid = -1;
    if (nc_open(path.c_str(), NC_NOWRITE, &ncid) != NC_NOERR) {
        return std::nullopt;
    }

    std::optional<std::vector<LightningFlash>> result;
    std::size_t flashCount = 0;
    double productTime = 0.0;
    int productTimeId = -1;
    int flashDim = -1;
    int flashIdVar = -1;

    const bool dimsOk =
        nc_inq_dimid(ncid, "number_of_flashes", &flashDim) == NC_NOERR &&
        nc_inq_dimlen(ncid, flashDim, &flashCount) == NC_NOERR &&
        nc_inq_varid(ncid, "product_time", &productTimeId) == NC_NOERR &&
        readScalarVarDouble(ncid, productTimeId, productTime) &&
        nc_inq_varid(ncid, "flash_id", &flashIdVar) == NC_NOERR;

    if (dimsOk && flashCount == 0) {
        nc_close(ncid);
        return std::vector<LightningFlash>{};
    }
    // A 20-second LCFA granule carries hundreds of flashes. Refuse a declared
    // extent far beyond any real granule instead of trying to allocate it: a
    // malformed dimension must fail closed, not exhaust memory.
    constexpr std::size_t kMaxFlashes = 1000000;
    if (dimsOk && flashCount > kMaxFlashes) {
        nc_close(ncid);
        return std::nullopt;
    }
    if (dimsOk && !std::isfinite(productTime)) {
        nc_close(ncid);
        return std::nullopt;
    }

    if (dimsOk) {
        std::vector<double> timeOffset, lat, lon, energy, area;
        double fillT = 0.0, fillLat = 0.0, fillLon = 0.0, fillE = 0.0, fillA = 0.0;
        const bool varsOk =
            readVarScaled(ncid, "flash_time_offset_of_first_event", flashCount, timeOffset, fillT) &&
            readVarScaled(ncid, "flash_lat", flashCount, lat, fillLat) &&
            readVarScaled(ncid, "flash_lon", flashCount, lon, fillLon) &&
            readVarScaled(ncid, "flash_energy", flashCount, energy, fillE) &&
            readVarScaled(ncid, "flash_area", flashCount, area, fillA);
        if (varsOk) {
            std::vector<LightningFlash> flashes;
            flashes.reserve(flashCount);
            std::vector<int> ids(flashCount, 0);
            if (!oneDimensionalExtent(ncid, flashIdVar, flashCount) ||
                nc_get_var_int(ncid, flashIdVar, ids.data()) != NC_NOERR) {
                nc_close(ncid);
                return std::nullopt;
            }
            for (std::size_t i = 0; i < flashCount; ++i) {
                // Fill checks use exact compares by design; finite/range checks
                // are separate because NaN never equals a sentinel.
                if (lat[i] == fillLat || lon[i] == fillLon || timeOffset[i] == fillT) {
                    continue; // sentinel / missing geometry
                }
                if (!std::isfinite(lat[i]) || lat[i] < -90.0 || lat[i] > 90.0 ||
                    !std::isfinite(lon[i]) || lon[i] < -180.0 || lon[i] > 180.0 ||
                    !std::isfinite(timeOffset[i]) || std::abs(timeOffset[i]) > 86400.0) {
                    continue; // corrupt coordinate / time offset
                }
                const double timeEpochSec =
                    static_cast<double>(kGoesEpochUnixSec) + productTime + timeOffset[i];
                if (!std::isfinite(timeEpochSec)) {
                    continue;
                }
                LightningFlash flash;
                flash.id = ids[i];
                flash.timeEpochSec = timeEpochSec;
                flash.latitudeDeg = lat[i];
                flash.longitudeDeg = lon[i];
                flash.energyJ =
                    (energy[i] == fillE || !std::isfinite(energy[i])) ? 0.0 : energy[i];
                flash.areaKm2 =
                    (area[i] == fillA || !std::isfinite(area[i])) ? 0.0 : area[i] * 1.0e-6;
                flashes.push_back(flash);
            }
            result = std::move(flashes);
        }
    }

    nc_close(ncid);
    return result;
#else
    (void)path;
    return std::nullopt;
#endif
}

} // namespace cappedweather
