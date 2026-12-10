#include "app/radar_map_canvas.hpp"
#include "app/radar_map_canvas_internal.hpp"

#include "app/http_client.hpp"
#include "app/volume_camera.hpp"
#include "app/volume_canvas.hpp"
#include "core/radar_geometry.hpp"
#include "core/scan_diagnostics.hpp"

#include <QNetworkReply>
#include <QNetworkRequest>
#include <QNetworkDiskCache>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QCache>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDebug>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QPointer>
#include <QLineF>
#include <QMenu>
#include <QPainter>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QGestureEvent>
#include <QPinchGesture>
#include <QNativeGestureEvent>
#include <QTimer>
#include <QElapsedTimer>
#include <cstdio>
#include <QThreadPool>
#include <QToolTip>
#include <QStandardPaths>
#include <QSettings>
#include <QTimeZone>
#include <QSet>
#include <QShowEvent>
#include <QResizeEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <future>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <mutex>

#include "app/radar_map_canvas_internal.hpp"

namespace cappedweather {
using radar_canvas_detail::hudFont;

namespace {
QCache<QString, QImage>& hrrrRasterCache() {
    static auto* cache = [] {
        auto* result = new QCache<QString, QImage>;
        result->setMaxCost(4);
        return result;
    }();
    return *cache;
}

QCache<QString, QImage>& goesRasterCache() {
    static auto* cache = [] {
        auto* result = new QCache<QString, QImage>;
        result->setMaxCost(4);
        return result;
    }();
    return *cache;
}

QString paletteCacheIdentity(const RadarMapCanvas::PaletteKind palette,
                             const QVector<RadarMapCanvas::PaletteStop>& custom) {
    QString identity = QString::number(static_cast<int>(palette));
    for (const auto& stop : custom) {
        identity += QLatin1Char('|') + QString::number(stop.value, 'g', 9) +
                    QLatin1Char(',') + QString::number(stop.color.rgba());
    }
    return identity;
}

QString rasterCacheKey(const QString& prefix, const QString& identity, const QPointF& center,
                       const int zoom, const QSize& size) {
    return QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
        .arg(prefix, identity)
        .arg(qRound64(center.x() * 1e7))
        .arg(qRound64(center.y() * 1e7))
        .arg(zoom)
        .arg(size.width())
        .arg(size.height());
}
}  // namespace

void RadarMapCanvas::paintHrrr(QPainter& painter) {
    // NOTE: no overlayAt branch for HRRR on purpose. The model field covers
    // the whole view wherever it holds echo, so a click card would steal
    // every echo probe underneath it. Valid time reads on the legend chip
    // and the layer badge instead; probing stays on live gates.
    if (!hrrrVisible_ || !hrrrFrame_.has_value()) return;
    // Model context under live echo: operational reflectivity colors at
    // reduced alpha, viewport-culled per cell. Row orientation is never
    // assumed: every cell inverts through the frame projection.
    const HrrrFrame& frame = *hrrrFrame_;
    if (frame.nx == 0 || frame.ny == 0 ||
        frame.reflectivityDbz.size() != frame.nx * frame.ny)
        return;
    // Opt-in paint profile (CAPPEDWEATHER_PAINT_PROFILE=1): wall time plus
    // painted cells on stderr. Off by default: zero overhead.
    QElapsedTimer profileClock;
    std::size_t profileCells = 0;
    const bool profiling = qEnvironmentVariableIsSet("CAPPEDWEATHER_PAINT_PROFILE");
    if (profiling) profileClock.start();
    const auto rasterSize = size();
    if (rasterSize.isEmpty()) return;
    const auto key = rasterCacheKey(
        QStringLiteral("hrrr"),
        QStringLiteral("%1/%2/%3/%4/%5/%6/%7|%8")
            .arg(frame.validEpochSeconds)
            .arg(frame.nx)
            .arg(frame.ny)
            .arg(qRound64(frame.x0Km * 1e6))
            .arg(qRound64(frame.y0Km * 1e6))
            .arg(qRound64(frame.dxKm * 1e6))
            .arg(qRound64(frame.dyKm * 1e6))
            .arg(paletteCacheIdentity(palette_, customPalette_)),
        center_, zoom_, rasterSize);
    if (const auto* cached = hrrrRasterCache().object(key)) {
        painter.drawImage(0, 0, *cached);
        return;
    }
    // Rasterize the whole field once per frame/camera/palette instead of
    // walking the grid with fillRect on every paint and pan pixel.
    QImage raster(rasterSize, QImage::Format_ARGB32_Premultiplied);
    raster.fill(Qt::transparent);
    QPainter rasterPainter(&raster);
    rasterPainter.setRenderHint(QPainter::Antialiasing, false);
    const QRectF viewport(rect().adjusted(-40, -40, 40, 40));
    const double cell = zoom_ >= 6 ? 4.0 : 2.5;
    for (std::size_t iy = 0; iy < frame.ny; ++iy) {
        for (std::size_t ix = 0; ix < frame.nx; ++ix) {
            const float dbz = frame.reflectivityDbz[iy * frame.nx + ix];
            if (!std::isfinite(dbz) || dbz < 5.0F) continue;
            const double xMeters = (frame.x0Km + ix * frame.dxKm) * 1000.0;
            const double yMeters = (frame.y0Km + iy * frame.dyKm) * 1000.0;
            const auto lonLat = lambertInverse(frame.projection, xMeters, yMeters);
            if (!std::isfinite(lonLat.longitudeDeg) || !std::isfinite(lonLat.latitudeDeg))
                continue;
            const auto point =
                screenPoint(lonLat.latitudeDeg, lonLat.longitudeDeg);
            if (!viewport.contains(point)) continue;
            rasterPainter.fillRect(
                QRectF(point.x() - cell / 2.0, point.y() - cell / 2.0, cell, cell),
                colorForValue(ProductKind::Reflectivity, dbz, palette_, 45, customPalette_));
            ++profileCells;
        }
    }
    rasterPainter.end();
    hrrrRasterCache().insert(key, new QImage(raster), 1);
    painter.drawImage(0, 0, raster);
    if (profiling) {
        std::fprintf(stderr, "paintHrrr: %lld ms, %zu cells\n",
                     static_cast<long long>(profileClock.elapsed()),
                     static_cast<std::size_t>(profileCells));
    }
}

void RadarMapCanvas::paintGoes(QPainter& painter) {
    if (!goesVisible_ || !goesFrame_.has_value()) return;
    // Observed IR context under live echo: grayscale by cloud-top coldness,
    // warm ground skipped so the map never washes out. Same raster idiom
    // and no-click rule as HRRR.
    const GoesFrame& frame = *goesFrame_;
    if (frame.nx == 0 || frame.ny == 0 ||
        frame.brightnessCelsius.size() != frame.nx * frame.ny)
        return;
    QElapsedTimer profileClock;
    std::size_t profileCells = 0;
    const bool profiling = qEnvironmentVariableIsSet("CAPPEDWEATHER_PAINT_PROFILE");
    if (profiling) profileClock.start();
    // Shared grid (see requestGoesGeo): null while the off-thread build
    // is in flight, which is the honest waiting state. The legend chip
    // already reads the new frame time; raster pops in on delivery.
    const std::shared_ptr<const GoesGeoData> geo = goesGeo_;
    if (!geo) return;
    if (geo->lonDeg.size() != frame.nx * frame.ny ||
        geo->latDeg.size() != frame.nx * frame.ny)
        return;
    const int imgW = width();
    const int imgH = height();
    if (imgW <= 0 || imgH <= 0) return;
    const auto key = rasterCacheKey(
        QStringLiteral("goes"),
        QStringLiteral("%1/%2/%3/%4/%5/%6/%7/%8/%9/%10/%11")
            .arg(frame.validEpochSeconds)
            .arg(frame.channel)
            .arg(frame.nx)
            .arg(frame.ny)
            .arg(qRound64(frame.x0Radians * 1e12))
            .arg(qRound64(frame.y0Radians * 1e12))
            .arg(qRound64(frame.dxRadians * 1e12))
            .arg(qRound64(frame.dyRadians * 1e12))
            .arg(goesExhaustiveForTest_ ? 1 : 0)
            .arg(static_cast<qulonglong>(reinterpret_cast<quintptr>(geo.get())))
            .arg(static_cast<qulonglong>(
                reinterpret_cast<quintptr>(frame.brightnessCelsius.data()))),
        center_, zoom_, QSize(imgW, imgH));
    if (const auto* cached = goesRasterCache().object(key)) {
        painter.drawImage(0, 0, *cached);
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    // Screen-space raster: one direct-pixel pass plus a single drawImage,
    // instead of a QPainter fillRect per cell. Same sampled cells, same
    // gray ramp and alpha; dense overlaps resolve last-wins instead of
    // double-blending, which reads marginally lighter and is the more
    // honest composite. The finished raster is cached by frame, camera and
    // panel size so pan repaints do not rebuild the whole image.
    QImage image(imgW, imgH, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    const double worldSize = static_cast<double>(kTileSize * (1 << zoom_));
    const QPointF centerWorld = mapCenterWorld();
    const double halfW = imgW / 2.0;
    const double halfH = imgH / 2.0;
    // Block matches the old rect size (2.5 px zoomed out, 4 px close).
    // Zoom 5 uses 3 px blocks so stride-3 sampling stays continuous.
    const int block = zoom_ >= 6 ? 4 : (zoom_ == 5 ? 3 : 2);
    // Zoom stride: zoomed-out cells share screen pixels, so sample coarsely
    // instead of all ~3.75M. At zoom 4+ the source oversamples the screen
    // even at stride 4, so coverage is preserved.
    const std::size_t stride = zoom_ >= 6 ? 1 : (zoom_ == 5 ? 3 : (zoom_ == 4 ? 4 : 6));
    // Viewport-limited subwindow: forward-project viewport edge samples to
    // fixed-grid radians and iterate only that index range. The mapping is
    // smooth over small on-disc areas, so edge samples bound the interior
    // (plus a 2-cell margin). Mixed success means the disc only partly
    // covers the view, so fall back to the full scan rather than risk
    // clipping real coverage. No success means nothing visible: skip.
    std::size_t ixBegin = 0, ixEnd = frame.nx - 1;
    std::size_t iyBegin = 0, iyEnd = frame.ny - 1;
    // The oracle switch skips this whole block: same lattice, colors and
    // raster path below, but the full grid, so any divergence is a real
    // viewport-optimization bug, never a sampling artifact.
    if (!goesExhaustiveForTest_) {
        const GeoBounds bounds = visibleLonLatBounds();
        if (bounds.valid) {
            double xMin = std::numeric_limits<double>::infinity();
            double xMax = -std::numeric_limits<double>::infinity();
            double yMin = std::numeric_limits<double>::infinity();
            double yMax = -std::numeric_limits<double>::infinity();
            std::size_t ok = 0;
            constexpr int kEdge = 5;
            for (int e = 0; e < kEdge; ++e) {
                const double f = static_cast<double>(e) / (kEdge - 1);
                const double lons[4] = {
                    bounds.west + f * (bounds.east - bounds.west),
                    bounds.west + f * (bounds.east - bounds.west),
                    bounds.west, bounds.east,
                };
                const double lats[4] = {
                    bounds.north, bounds.south,
                    bounds.south + f * (bounds.north - bounds.south),
                    bounds.south + f * (bounds.north - bounds.south),
                };
                for (int s = 0; s < 4; ++s) {
                    const auto angles = goesFixedForward(frame.grid, lons[s], lats[s]);
                    if (!std::isfinite(angles.xRadians) || !std::isfinite(angles.yRadians))
                        continue;
                    ++ok;
                    xMin = std::min(xMin, angles.xRadians);
                    xMax = std::max(xMax, angles.xRadians);
                    yMin = std::min(yMin, angles.yRadians);
                    yMax = std::max(yMax, angles.yRadians);
                }
            }
            if (ok == 0) {
                if (profiling) {
                    std::fprintf(stderr, "paintGoes: %lld ms, 0 cells (off-disc)\n",
                                 static_cast<long long>(profileClock.elapsed()));
                }
                painter.restore();
                return;
            }
            if (ok == 4 * kEdge) {
                const double marginX = 2.0 * std::abs(frame.dxRadians);
                const double marginY = 2.0 * std::abs(frame.dyRadians);
                const double ax0 = (xMin - marginX - frame.x0Radians) / frame.dxRadians;
                const double ax1 = (xMax + marginX - frame.x0Radians) / frame.dxRadians;
                const double ay0 = (yMin - marginY - frame.y0Radians) / frame.dyRadians;
                const double ay1 = (yMax + marginY - frame.y0Radians) / frame.dyRadians;
                ixBegin = static_cast<std::size_t>(std::clamp(
                    std::floor(std::min(ax0, ax1)), 0.0,
                    static_cast<double>(frame.nx - 1)));
                ixEnd = static_cast<std::size_t>(std::clamp(
                    std::ceil(std::max(ax0, ax1)), 0.0,
                    static_cast<double>(frame.nx - 1)));
                iyBegin = static_cast<std::size_t>(std::clamp(
                    std::floor(std::min(ay0, ay1)), 0.0,
                    static_cast<double>(frame.ny - 1)));
                iyEnd = static_cast<std::size_t>(std::clamp(
                    std::ceil(std::max(ay0, ay1)), 0.0,
                    static_cast<double>(frame.ny - 1)));
                // Stride-align the starts down so the sampled lattice is
                // identical to a full scan: same cells, same picture.
                ixBegin = (ixBegin / stride) * stride;
                iyBegin = (iyBegin / stride) * stride;
            }
        }
    }
    for (std::size_t iy = iyBegin; iy <= iyEnd; iy += stride) {
        for (std::size_t ix = ixBegin; ix <= ixEnd; ix += stride) {
            const std::size_t i = iy * frame.nx + ix;
            const float bt = frame.brightnessCelsius[i];
            if (!std::isfinite(bt) || bt > 10.0F) continue;
            const float lon = geo->lonDeg[i];
            const float lat = geo->latDeg[i];
            if (!std::isfinite(lon) || !std::isfinite(lat)) continue;
            // Inline worldPoint + screenPointFromWorld: one sin/log pair,
            // no QPointF temporaries, integer screen pixels for the raster.
            const double latRad = qDegreesToRadians(
                std::clamp(static_cast<double>(lat), -85.0511, 85.0511));
            const double sinLat = std::sin(latRad);
            const double wx =
                (static_cast<double>(lon) + 180.0) / 360.0 * worldSize;
            const double wy =
                (0.5 - std::log((1.0 + sinLat) / (1.0 - sinLat)) / (4.0 * kPi)) * worldSize;
            double dx = wx - centerWorld.x();
            if (dx > worldSize / 2.0) dx -= worldSize;
            if (dx < -worldSize / 2.0) dx += worldSize;
            const int px = static_cast<int>(halfW + dx);
            const int py = static_cast<int>(halfH + wy - centerWorld.y());
            if (px < -block || py < -block || px >= imgW + block || py >= imgH + block)
                continue;
            // Cold white to warm dark over -90..+10 C, same ramp as before.
            const int gray = std::clamp(
                static_cast<int>(255.0F * (10.0F - bt) / 100.0F), 0, 255);
            const QRgb pixel = qRgba(gray, gray, gray, 110);
            for (int by = 0; by < block; ++by) {
                const int yy = py + by;
                if (yy < 0 || yy >= imgH) continue;
                QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(yy));
                for (int bx = 0; bx < block; ++bx) {
                    const int xx = px + bx;
                    if (xx < 0 || xx >= imgW) continue;
                    line[xx] = pixel;
                }
            }
            ++profileCells;
        }
    }
    painter.drawImage(0, 0, image);
    goesRasterCache().insert(key, new QImage(image), 1);
    if (profiling) {
        std::fprintf(stderr, "paintGoes: %lld ms, %zu cells\n",
                     static_cast<long long>(profileClock.elapsed()),
                     static_cast<std::size_t>(profileCells));
    }
    painter.restore();
}

void RadarMapCanvas::paintMosaic(QPainter& painter) {
    if (!mosaicVisible_ || !mosaicFrame_.has_value()) return;
    // National context under live echo: native IEM colors at reduced alpha,
    // viewport-culled per cell. Near-black stays out (NODATA plus sub-zero
    // echo share the black ramp entry), so the map never washes out.
    const MosaicFrame& frame = *mosaicFrame_;
    const QImage& image = frame.image;
    if (image.isNull() || frame.grid.nx == 0 || frame.grid.ny == 0 ||
        static_cast<std::size_t>(image.width()) != frame.grid.nx ||
        static_cast<std::size_t>(image.height()) != frame.grid.ny)
        return;
    QElapsedTimer profileClock;
    std::size_t profileCells = 0;
    const bool profiling = qEnvironmentVariableIsSet("CAPPEDWEATHER_PAINT_PROFILE");
    if (profiling) profileClock.start();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    const QRectF viewport(rect().adjusted(-40, -40, 40, 40));
    const double cell = zoom_ >= 6 ? 4.0 : 2.5;
    for (std::size_t iy = 0; iy < frame.grid.ny; ++iy) {
        for (std::size_t ix = 0; ix < frame.grid.nx; ++ix) {
            const QRgb pixel = image.pixel(static_cast<int>(ix), static_cast<int>(iy));
            if (std::max({qRed(pixel), qGreen(pixel), qBlue(pixel)}) < 12) continue;
            double lon = 0.0, lat = 0.0;
            mosaicCellLonLat(frame.grid, ix, iy, lon, lat);
            if (!std::isfinite(lon) || !std::isfinite(lat)) continue;
            const auto point = screenPoint(lat, lon);
            if (!viewport.contains(point)) continue;
            QColor color(pixel);
            color.setAlpha(100);
            painter.fillRect(QRectF(point.x() - cell / 2.0, point.y() - cell / 2.0, cell, cell),
                             color);
            ++profileCells;
        }
    }
    if (profiling) {
        std::fprintf(stderr, "paintMosaic: %lld ms, %zu cells\n",
                     static_cast<long long>(profileClock.elapsed()),
                     static_cast<std::size_t>(profileCells));
    }
    painter.restore();
}


} // namespace cappedweather
