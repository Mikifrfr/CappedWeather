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
using radar_canvas_detail::productColor;

namespace {

bool echoGeometryMatches(const EchoGateGeometry& geometry,
                         const std::shared_ptr<const DecodedChunk>& chunk,
                         const std::shared_ptr<const ProcessedVelocity>& velocity,
                         const ProductKind product, const std::optional<int>& elevation,
                         const int zoom, const bool smooth, const bool belowVisible) {
    return geometry.chunk == chunk && geometry.velocity == velocity &&
           geometry.product == product && geometry.elevation == elevation &&
           geometry.zoom == zoom && geometry.smooth == smooth &&
           geometry.belowVisible == belowVisible;
}

// Direct scanline rasterizer for cached gate quads: no QPainterPath
// tessellation, no per-rebuild trig. Each quad is convex (azimuth/range
// cell), so a scanline hits exactly two edges; half-open edge tests keep
// shared edges single-covered, and the +1px right/bottom bleed closes the
// same 1px seams the old same-color outline trick handled. Runs in the
// worker thread on a Format_ARGB32 image (premultiplied at the end).
void rasterizeEchoGates(QImage& image, const std::vector<EchoGateGeometry::Gate>& gates,
                        const QPointF& centerWorld, const double dpr,
                        const std::array<QRgb, 64>& lut, const QRgb foldedRgb,
                        const QRgb belowRgb) {
    const int width = image.width();
    const int height = image.height();
    if (width <= 0 || height <= 0 || gates.empty()) return;
    const double originX = width * 0.5 - centerWorld.x() * dpr;
    const double originY = height * 0.5 - centerWorld.y() * dpr;
    for (const auto& gate : gates) {
        double px[4];
        double py[4];
        double xMin = std::numeric_limits<double>::infinity();
        double xMax = -std::numeric_limits<double>::infinity();
        double yMin = std::numeric_limits<double>::infinity();
        double yMax = -std::numeric_limits<double>::infinity();
        for (int corner = 0; corner < 4; ++corner) {
            px[corner] = static_cast<double>(gate.x[corner]) * dpr + originX;
            py[corner] = static_cast<double>(gate.y[corner]) * dpr + originY;
            xMin = std::min(xMin, px[corner]);
            xMax = std::max(xMax, px[corner]);
            yMin = std::min(yMin, py[corner]);
            yMax = std::max(yMax, py[corner]);
        }
        int y0 = std::max(0, static_cast<int>(std::floor(yMin)));
        int y1 = std::min(height - 1, static_cast<int>(std::ceil(yMax)) + 1);
        if (y0 > y1) continue;
        const int xLo = std::max(0, static_cast<int>(std::floor(xMin)));
        const int xHi = std::min(width - 1, static_cast<int>(std::ceil(xMax)) + 1);
        if (xLo > xHi) continue;
        const QRgb color = gate.kind == 0
                               ? lut[std::clamp(static_cast<int>(std::lround(
                                                     static_cast<double>(gate.value01) * 63.0)),
                                                 0, 63)]
                               : (gate.kind == 1 ? foldedRgb : belowRgb);
        for (int y = y0; y <= y1; ++y) {
            const double yc = static_cast<double>(y) + 0.5;
            double xa = std::numeric_limits<double>::infinity();
            double xb = -std::numeric_limits<double>::infinity();
            for (int edge = 0; edge < 4; ++edge) {
                const double ex0 = px[edge];
                const double ey0 = py[edge];
                const double ex1 = px[(edge + 1) & 3];
                const double ey1 = py[(edge + 1) & 3];
                if ((ey0 <= yc && yc < ey1) || (ey1 <= yc && yc < ey0)) {
                    const double xi = ex0 + (yc - ey0) / (ey1 - ey0) * (ex1 - ex0);
                    xa = std::min(xa, xi);
                    xb = std::max(xb, xi);
                }
            }
            if (xa > xb) continue;
            const int xs = std::max(xLo, static_cast<int>(std::floor(xa)));
            const int xe = std::min(xHi, static_cast<int>(std::ceil(xb)));
            QRgb* row = reinterpret_cast<QRgb*>(image.scanLine(y));
            for (int x = xs; x <= xe; ++x) row[x] = color;
        }
    }
}

}  // namespace

void RadarMapCanvas::rebuildOverlay() {
    if (overlayBuildPending_ || velocityBuildPending_ || width() <= 0 || height() <= 0) return;
    const auto* site = selectedSite();
    if (!site || !site->latitude || !site->longitude || !chunk_) {
        overlayZoom_ = zoom_;
        return;
    }
    overlayBuildPending_ = true;
    // Every (re)build request bumps the shared token, even the early-outs
    // below: a pan or zoom that lands while a worker is mid-volume aborts it
    // at the next checkpoint instead of burning a full stale raster. The
    // token, not the QObject, is the worker's lifetime boundary.
    const auto requestToken = radar_canvas_detail::overlayRequestToken(this);
    const auto requestId = requestToken->fetch_add(1, std::memory_order_relaxed) + 1;
    const auto generation = overlayGeneration_;
    const auto targetZoom = zoom_;
    const auto baseLatitude = *site->latitude;
    const auto baseLongitude = *site->longitude;
    const auto product = product_;
    const auto elevation = elevationFilter_;
    const auto belowThresholdVisible = belowThresholdVisible_;
    const auto palette = palette_;
    const auto customPalette = customPalette_;
    const auto opacity = radarOpacity_;
    const auto smoothDisplay = displaySmoothing_;
    const auto chunk = chunk_;
    const auto processedVelocity = processedVelocity_;
    const auto cachedGeometry = echoGeometry_;
    const auto viewportSize = size();
    const auto devicePixelRatio = devicePixelRatioF();
    const auto centerCoordinate = center_;
    const QPointer<RadarMapCanvas> guard(this);
    QThreadPool::globalInstance()->start([
        guard, requestId, requestToken, generation, targetZoom, baseLatitude, baseLongitude, product, elevation,
        belowThresholdVisible, palette, customPalette, opacity, smoothDisplay, chunk, processedVelocity,
        cachedGeometry, viewportSize, devicePixelRatio, centerCoordinate
    ] {
        constexpr int kOverlayMargin = 256;
        std::shared_ptr<const EchoGateGeometry> geometry = cachedGeometry;
        const bool geometryReusable =
            geometry &&
            echoGeometryMatches(*geometry, chunk, processedVelocity, product, elevation,
                                targetZoom, smoothDisplay, belowThresholdVisible);
        std::vector<EchoGateGeometry::Gate> builtGates;
        double maximumRangeMeters = 0.0;
        bool cacheable = geometryReusable;
        const auto& descriptor = productDescriptor(product);
        const auto worldPointAt = [targetZoom](const double latitude, const double longitude) {
            const auto world = static_cast<double>(RadarMapCanvas::kTileSize * (1 << targetZoom));
            const auto lat = qDegreesToRadians(std::clamp(latitude, -85.0511, 85.0511));
            const auto sinLat = std::sin(lat);
            return QPointF((longitude + 180.0) / 360.0 * world,
                           (0.5 - std::log((1.0 + sinLat) / (1.0 - sinLat)) / (4.0 * kPi)) * world);
        };
        if (!geometryReusable) {
        // Azimuth tiling from ACTUAL neighbor spacing, not just the resolution
        // code. Where ray spacing outgrows the coded resolution (super-res
        // dropout at far range, mixed sweeps), width-from-code leaves
        // ray-wide background corduroy. Tile by azimuth midpoints, clamped to
        // [0.5x, 2x] the coded half-width: regular data renders exactly as
        // before, mismatched zones fill, and real data gaps stay honestly
        // dark instead of being smeared shut.
        struct AzSpan {
            double lower = 0.0;
            double upper = 0.0;
            bool valid = false;
        };
        std::vector<AzSpan> azSpans(chunk->rays.size());
        {
            std::vector<std::pair<double, std::size_t>> order;
            order.reserve(chunk->rays.size());
            for (std::size_t rayIndex = 0; rayIndex < chunk->rays.size(); ++rayIndex) {
                const auto& ray = chunk->rays[rayIndex];
                if (elevation && ray.elevationNumber != *elevation) continue;
                if (!ray.has(product)) continue;
                auto az = std::fmod(static_cast<double>(ray.azimuthDegrees), 360.0);
                if (az < 0.0) az += 360.0;
                order.emplace_back(az, rayIndex);
            }
            std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
            const std::size_t count = order.size();
            for (std::size_t pos = 0; pos < count; ++pos) {
                const auto [centerAz, rayIndex] = order[pos];
                const auto& ray = chunk->rays[rayIndex];
                const double resHalf = std::clamp(
                    static_cast<double>(ray.azimuthResolutionDegrees) * 0.5, 0.1, 0.75);
                double halfLo = resHalf;
                double halfHi = resHalf;
                if (count > 1) {
                    double prevAz = order[(pos + count - 1) % count].first;
                    double nextAz = order[(pos + 1) % count].first;
                    double distPrev = centerAz - prevAz;
                    if (distPrev <= 0.0) distPrev += 360.0;
                    double distNext = nextAz - centerAz;
                    if (distNext <= 0.0) distNext += 360.0;
                    halfLo = std::clamp(distPrev * 0.5, resHalf * 0.5, resHalf * 2.0);
                    halfHi = std::clamp(distNext * 0.5, resHalf * 0.5, resHalf * 2.0);
                }
                const double factor = smoothDisplay ? 1.35 : 1.0;
                azSpans[rayIndex] = {centerAz - halfLo * factor, centerAz + halfHi * factor, true};
            }
        }
        for (std::size_t rayIndex = 0; rayIndex < chunk->rays.size(); ++rayIndex) {
            // Stale-work checkpoint: a pan/zoom since this worker started
            // makes its center obsolete, so drop it instead of rasterizing
            // a full volume nobody will ever see.
            if ((rayIndex & 63) == 0 &&
                requestId != requestToken->load(std::memory_order_relaxed)) {
                radar_canvas_detail::postToGui([guard, requestId, requestToken] {
                    // Only the newest request may clear the pending flag: a
                    // stale worker must not erase the new request's state.
                    if (!guard || requestId != requestToken->load(std::memory_order_relaxed)) return;
                    guard->overlayBuildPending_ = false;
                });
                return;
            }
            const auto& ray = chunk->rays[rayIndex];
            if (elevation && ray.elevationNumber != *elevation) continue;
            if (!ray.has(product)) continue;
            const auto productIndex = static_cast<std::size_t>(product);
            const auto& values = ray.fields.at(productIndex);
            const auto firstGateMeters = ray.firstGateByProduct.at(productIndex);
            const auto gateSpacingMeters = ray.gateSpacingByProduct.at(productIndex);
            if (gateSpacingMeters == 0) continue;
            maximumRangeMeters = std::max(
                maximumRangeMeters,
                static_cast<double>(firstGateMeters) +
                    std::max(0.0, static_cast<double>(values.size()) - 0.5) * gateSpacingMeters);
            const auto halfRange = static_cast<double>(gateSpacingMeters) * 0.5;
            for (std::size_t gate = 0; gate < values.size(); ++gate) {
                std::optional<double> value;
                if (product == ProductKind::Velocity && processedVelocity &&
                    rayIndex < processedVelocity->size() && gate < processedVelocity->at(rayIndex).size() &&
                    std::isfinite(processedVelocity->at(rayIndex)[gate])) {
                    value = processedVelocity->at(rayIndex)[gate];
                } else {
                    value = nativeValue(values[gate], ray.scaleByProduct.at(productIndex),
                                        ray.offsetByProduct.at(productIndex));
                }
                const auto belowThreshold = values[gate] == 0;
                const auto rangeFolded = values[gate] == 1;
                if (!value && !(belowThresholdVisible && (belowThreshold || rangeFolded))) continue;
                EchoGateGeometry::Gate quad;
                quad.value01 = value ? static_cast<float>(std::clamp(
                                           (*value - descriptor.minimum) /
                                               (descriptor.maximum - descriptor.minimum),
                                           0.0, 1.0))
                                     : 0.0F;
                quad.kind = static_cast<std::uint8_t>(value ? 0 : (rangeFolded ? 1 : 2));
                const auto rangeCenter = static_cast<double>(firstGateMeters) +
                                         static_cast<double>(gate) * gateSpacingMeters;
                const auto lowerRange = std::max(0.0, rangeCenter - halfRange);
                const auto upperRange = rangeCenter + halfRange;
                if (upperRange <= 0.0) continue;
                const AzSpan& span = azSpans[rayIndex];
                const double resHalf = std::clamp(
                    static_cast<double>(ray.azimuthResolutionDegrees) * 0.5, 0.1, 0.75);
                const double spanFactor = smoothDisplay ? 1.35 : 1.0;
                const auto lowerAzimuth =
                    span.valid ? span.lower
                               : static_cast<double>(ray.azimuthDegrees) - resHalf * spanFactor;
                const auto upperAzimuth =
                    span.valid ? span.upper
                               : static_cast<double>(ray.azimuthDegrees) + resHalf * spanFactor;
                const auto cornerAt = [&](const double range, const double azimuth) {
                    const auto beam = standardBeamGeometry(range, ray.elevationDegrees);
                    const auto geo = destinationPoint({baseLatitude, baseLongitude}, azimuth,
                                                      beam.surfaceDistanceMeters);
                    return worldPointAt(geo.latitude, geo.longitude);
                };
                const QPointF corners[4] = {
                    cornerAt(lowerRange, lowerAzimuth),
                    cornerAt(upperRange, lowerAzimuth),
                    cornerAt(upperRange, upperAzimuth),
                    cornerAt(lowerRange, upperAzimuth),
                };
                for (int corner = 0; corner < 4; ++corner) {
                    quad.x[corner] = static_cast<float>(corners[corner].x());
                    quad.y[corner] = static_cast<float>(corners[corner].y());
                }
                builtGates.push_back(quad);
            }
        }
        // Publish the fresh snapshot: the next pan-triggered rebuild reuses
        // these quads instead of redoing per-gate trig. Oversized all-tilt
        // volumes skip the cache (transient build only) to bound memory.
        constexpr std::size_t kMaxCachedQuads = 1200000;
        auto fresh = std::make_shared<EchoGateGeometry>();
        fresh->chunk = chunk;
        fresh->velocity = processedVelocity;
        fresh->product = product;
        fresh->elevation = elevation;
        fresh->zoom = targetZoom;
        fresh->smooth = smoothDisplay;
        fresh->belowVisible = belowThresholdVisible;
        fresh->maximumRangeMeters = maximumRangeMeters;
        fresh->gates = std::move(builtGates);
        cacheable = fresh->gates.size() <= kMaxCachedQuads;
        geometry = std::move(fresh);
        }  // end if (!geometryReusable)
        const auto overlayLogicalSize = viewportSize + QSize(kOverlayMargin * 2, kOverlayMargin * 2);
        const auto pixelSize = QSize(
            std::max(1, static_cast<int>(std::ceil(overlayLogicalSize.width() * devicePixelRatio))),
            std::max(1, static_cast<int>(std::ceil(overlayLogicalSize.height() * devicePixelRatio))));
        QImage overlayImage(pixelSize, QImage::Format_ARGB32);
        overlayImage.fill(Qt::transparent);
        const auto overlayCenterWorld = worldPointAt(centerCoordinate.y(), centerCoordinate.x());
        // 64-entry color LUT: the old code ran productColor() per gate.
        std::array<QRgb, 64> colorLut;
        for (int lutIndex = 0; lutIndex < 64; ++lutIndex) {
            colorLut[lutIndex] =
                productColor(product, static_cast<double>(lutIndex) / 63.0, palette, opacity,
                             customPalette)
                    .rgba();
        }
        rasterizeEchoGates(overlayImage, geometry->gates, overlayCenterWorld, devicePixelRatio,
                           colorLut, QColor(150, 150, 160, 95).rgba(), QColor(45, 70, 78, 55).rgba());
        overlayImage = overlayImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        overlayImage.setDevicePixelRatio(devicePixelRatio);
        radar_canvas_detail::postToGui([guard, generation, targetZoom,
                                          overlayImage = std::move(overlayImage),
                                          overlayLogicalSize, overlayCenterWorld,
                                          maximumRangeMeters, cacheable,
                                          geometry = std::move(geometry)]() mutable {
            if (!guard) return;
            guard->overlayBuildPending_ = false;
            if (generation == guard->overlayGeneration_ && targetZoom == guard->zoom_) {
                guard->overlayImage_ = std::move(overlayImage);
                guard->overlayImageLogicalSize_ = overlayLogicalSize;
                guard->overlayImageCenterWorld_ = overlayCenterWorld;
                guard->maximumRangeMeters_ = maximumRangeMeters > 0.0
                                                  ? maximumRangeMeters
                                                  : 230000.0;
                guard->overlayZoom_ = targetZoom;
                guard->overlayImageGeneration_ = generation;
                if (cacheable) guard->echoGeometry_ = std::move(geometry);
            }
            guard->update();
        });
    });
}

void RadarMapCanvas::paintRadarOverlay(QPainter& painter) {
    const auto* site = selectedSite();
    if (!site || !site->latitude || !site->longitude) {
        return;
    }

    if (!overlayCacheCoversView()) rebuildOverlay();
    if (!chunk_) return;
    painter.save();
    if (!overlayImage_.isNull()) {
        const auto world = static_cast<double>(kTileSize * (1 << zoom_));
        const auto currentCenter = mapCenterWorld();
        const auto zoomScale = std::ldexp(1.0, zoom_ - overlayZoom_);
        const auto cachedCenterAtCurrentZoom = overlayImageCenterWorld_ * zoomScale;
        auto dx = cachedCenterAtCurrentZoom.x() - currentCenter.x();
        if (dx > world / 2.0) dx -= world;
        if (dx < -world / 2.0) dx += world;
        const auto dy = cachedCenterAtCurrentZoom.y() - currentCenter.y();
        const QSizeF scaledSize(overlayImageLogicalSize_.width() * zoomScale,
                                overlayImageLogicalSize_.height() * zoomScale);
        const QPointF topLeft(
            std::round(width() / 2.0 - scaledSize.width() / 2.0 + dx),
            std::round(height() / 2.0 - scaledSize.height() / 2.0 + dy));
        painter.drawImage(QRectF(topLeft, scaledSize), overlayImage_);
    }
    painter.restore();

    painter.save();
    painter.setPen(QPen(QColor(255, 255, 255, 150), 1));
    painter.setBrush(Qt::NoBrush);
    const auto center = screenPoint(*site->latitude, *site->longitude);
    const auto maximumRangeMeters = maximumRangeMeters_;
    painter.setFont(hudFont(7));
    // Fixed ring set: the operational distance rings plus the radar's own
    // maximum range. Built as a small array instead of a heap-allocated vector
    // that was sorted and de-duplicated on every single paint.
    std::array<double, 4> ringRanges{25000.0, 50000.0, 100000.0, maximumRangeMeters};
    std::sort(ringRanges.begin(), ringRanges.end());
    double previousRing = -1.0;
    for (const auto rangeMeters : ringRanges) {
        if (rangeMeters > maximumRangeMeters + 1000.0) continue;
        // Skip near-duplicate rings (e.g. a 230 km radar whose max is 235 km).
        if (previousRing >= 0.0 && rangeMeters - previousRing < 1000.0) continue;
        previousRing = rangeMeters;
        const auto edgeCoordinate = destinationPoint({*site->latitude, *site->longitude}, 90.0, rangeMeters);
        const auto edge = screenPoint(edgeCoordinate.latitude, edgeCoordinate.longitude);
        const auto radius = std::abs(edge.x() - center.x());
        if (radius < 12.0 || radius > std::max(width(), height()) * 1.5) continue;
        painter.drawEllipse(center, radius, radius);
        // Range labels sit directly on the echo, so a 55-65 dBZ orange core
        // swallowed them completely. Draw a dark halo first, then the glyph.
        const auto label = QStringLiteral("%1 km").arg(rangeMeters / 1000.0, 0, 'f', 0);
        const auto labelWidth = painter.fontMetrics().horizontalAdvance(label) + 6.0;
        const QRectF labelRect(edge.x() - labelWidth / 2.0, edge.y() - 7.0, labelWidth, 13.0);
        if (!QRectF(rect()).intersects(labelRect)) continue;
        painter.setPen(QPen(QColor(0, 0, 0, 200), 2.5));
        for (const QPointF& offset : {QPointF(1.0, 0.0), QPointF(-1.0, 0.0), QPointF(0.0, 1.0),
                                      QPointF(0.0, -1.0)}) {
            painter.drawText(labelRect.translated(offset), Qt::AlignCenter, label);
        }
        painter.setPen(QPen(QColor(255, 255, 255, 175), 1));
        painter.drawText(labelRect, Qt::AlignCenter, label);
    }

    painter.restore();
}

void RadarMapCanvas::ensureWeatherPaths() const {
    if (warningPathsZoom_ == zoom_ && warningPathsGeneration_ == weatherGeneration_) return;
    warningPaths_.clear();
    stormReportWorldPoints_.clear();
    stormReportWorldPoints_.reserve(stormReports_.size());
    for (const auto& report : stormReports_)
        stormReportWorldPoints_.push_back(worldPoint(report.coordinate.y(), report.coordinate.x()));
    const auto radiusMeters = proximityRadiusKm_ * 1000.0;
    for (int warningIndex = 0; warningIndex < warnings_.size(); ++warningIndex) {
        const auto& warning = warnings_.at(warningIndex);
        if (!warningFilter_.isEmpty() &&
            !warning.event.contains(warningFilter_, Qt::CaseInsensitive) &&
            !warning.severity.contains(warningFilter_, Qt::CaseInsensitive)) continue;
        if (proximityAnchor_.has_value()) {
            const auto anchor = *proximityAnchor_;
            bool inRange = false;
            for (const auto& polygon : warning.polygons) {
                for (const auto& point : polygon.exterior) {
                    if (haversineMeters(anchor.y(), anchor.x(), point.y(), point.x()) <= radiusMeters) {
                        inRange = true;
                        break;
                    }
                }
                if (inRange) break;
            }
            if (!inRange) continue;
        }
        const auto color = warning.alertColor.isValid()
                               ? warning.alertColor
                               : nwsAlertStyle(warning.event).color;
        for (const auto& geographicPolygon : warning.polygons) {
            QPainterPath path;
            path.setFillRule(Qt::OddEvenFill);
            QPolygonF exterior;
            exterior.reserve(geographicPolygon.exterior.size());
            for (const auto& coordinate : geographicPolygon.exterior)
                exterior.push_back(worldPoint(coordinate.y(), coordinate.x()));
            path.addPolygon(exterior);
            for (const auto& geographicHole : geographicPolygon.holes) {
                QPolygonF hole;
                hole.reserve(geographicHole.size());
                for (const auto& coordinate : geographicHole)
                    hole.push_back(worldPoint(coordinate.y(), coordinate.x()));
                path.addPolygon(hole);
            }
            const auto bounds = path.boundingRect();
            warningPaths_.push_back({warningIndex, color, std::move(path), bounds});
        }
    }
    warningPathsZoom_ = zoom_;
    warningPathsGeneration_ = weatherGeneration_;
}

void RadarMapCanvas::paintWeatherOverlays(QPainter& painter) {
    if (!weatherOverlayCacheCoversView()) rebuildWeatherOverlay();
    if (weatherOverlayImage_.isNull() || weatherOverlayImageLogicalSize_.isEmpty() ||
        weatherOverlayZoom_ < kMinZoom) return;

    painter.save();
    const auto world = static_cast<double>(kTileSize * (1 << zoom_));
    const auto currentCenter = mapCenterWorld();
    const auto zoomScale = std::ldexp(1.0, zoom_ - weatherOverlayZoom_);
    const auto cachedCenterAtCurrentZoom = weatherOverlayImageCenterWorld_ * zoomScale;
    auto dx = cachedCenterAtCurrentZoom.x() - currentCenter.x();
    if (dx > world / 2.0) dx -= world;
    if (dx < -world / 2.0) dx += world;
    const auto dy = cachedCenterAtCurrentZoom.y() - currentCenter.y();
    const QSizeF scaledSize(weatherOverlayImageLogicalSize_.width() * zoomScale,
                            weatherOverlayImageLogicalSize_.height() * zoomScale);
    const QPointF topLeft(
        std::round(width() / 2.0 - scaledSize.width() / 2.0 + dx),
        std::round(height() / 2.0 - scaledSize.height() / 2.0 + dy));
    painter.drawImage(QRectF(topLeft, scaledSize), weatherOverlayImage_);
    painter.restore();
}

void RadarMapCanvas::paintSpcOutlook(QPainter& painter) {
    if (!spcOutlookVisible_ || spcOutlooks_.isEmpty()) return;
    // Background context under warnings: official SPC fills at low alpha
    // with the official outline. Day 2 draws first so Day 1 wins overlaps.
    painter.save();    painter.setRenderHint(QPainter::Antialiasing, true);
    QVector<const SpcOutlookFeature*> ordered;
    for (const auto& feature : spcOutlooks_) ordered.push_back(&feature);
    std::sort(ordered.begin(), ordered.end(), [](const SpcOutlookFeature* a, const SpcOutlookFeature* b) {
        // Day 2 draws first so Day 1 wins overlaps; within a day higher
        // severity paints last.
        if (a->day != b->day) return a->day > b->day;
        return a->dn < b->dn;
    });
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto* feature : ordered) {
        QColor fill(feature->fill.isEmpty() ? QStringLiteral("#94a3b8") : feature->fill);
        QColor stroke(feature->stroke.isEmpty() ? QStringLiteral("#475569") : feature->stroke);
        fill.setAlpha(34);
        painter.setBrush(fill);
        painter.setPen(QPen(stroke, 1.5));
        for (const auto& ring : feature->rings) {
            QPolygonF polygon;
            polygon.reserve(ring.exterior.size());
            for (const auto& lonLat : ring.exterior)
                polygon.push_back(screenPoint(lonLat.y(), lonLat.x()));
            if (!viewport.intersects(polygon.boundingRect())) continue;
            painter.drawPolygon(polygon, Qt::OddEvenFill);
            if (zoom_ >= 6 && !feature->label2.isEmpty()) {
                double cx = 0.0, cy = 0.0;
                for (const auto& point : polygon) {
                    cx += point.x();
                    cy += point.y();
                }
                cx /= std::max(1.0, static_cast<double>(polygon.size()));
                cy /= std::max(1.0, static_cast<double>(polygon.size()));
                painter.setPen(stroke);
                painter.setFont(hudFont(7, QFont::DemiBold));
                painter.drawText(QRectF(cx - 90, cy - 10, 180, 20),
                                 Qt::AlignCenter,
                                 QStringLiteral("Day %1 %2").arg(feature->day).arg(feature->label2));
            }
        }
    }
    painter.restore();
}

void RadarMapCanvas::paintSpcFireOutlook(QPainter& painter) {
    if (!spcFireVisible_ || spcFireOutlooks_.isEmpty()) return;
    // Same background slot as the categorical outlook: official SPC fire
    // fills at low alpha. Day 2 first so Day 1 wins; Critical over Elevated.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QVector<const SpcOutlookFeature*> ordered;
    for (const auto& feature : spcFireOutlooks_) ordered.push_back(&feature);
    std::sort(ordered.begin(), ordered.end(), [](const SpcOutlookFeature* a, const SpcOutlookFeature* b) {
        if (a->day != b->day) return a->day > b->day;
        return a->dn < b->dn;
    });
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto* feature : ordered) {
        QColor fill(feature->fill.isEmpty() ? QStringLiteral("#fdba74") : feature->fill);
        QColor stroke(feature->stroke.isEmpty() ? QStringLiteral("#c2410c") : feature->stroke);
        fill.setAlpha(34);
        painter.setBrush(fill);
        painter.setPen(QPen(stroke, 1.5));
        for (const auto& ring : feature->rings) {
            QPolygonF polygon;
            polygon.reserve(ring.exterior.size());
            for (const auto& lonLat : ring.exterior)
                polygon.push_back(screenPoint(lonLat.y(), lonLat.x()));
            if (!viewport.intersects(polygon.boundingRect())) continue;
            painter.drawPolygon(polygon, Qt::OddEvenFill);
            if (zoom_ >= 6 && !feature->label2.isEmpty()) {
                double cx = 0.0, cy = 0.0;
                for (const auto& point : polygon) {
                    cx += point.x();
                    cy += point.y();
                }
                cx /= std::max(1.0, static_cast<double>(polygon.size()));
                cy /= std::max(1.0, static_cast<double>(polygon.size()));
                painter.setPen(stroke);
                painter.setFont(hudFont(7, QFont::DemiBold));
                const auto kind =
                    feature->fireKind.isEmpty() ? QString{} : QStringLiteral(" %1").arg(feature->fireKind);
                painter.drawText(QRectF(cx - 90, cy - 10, 180, 20), Qt::AlignCenter,
                                 QStringLiteral("Fire D%1%2 %3")
                                     .arg(feature->day)
                                     .arg(kind, feature->label2));
            }
        }
    }
    painter.restore();
}

void RadarMapCanvas::paintNhcOverlays(QPainter& painter) {
    if (!nhcVisible_ || nhcStorms_.isEmpty()) return;
    // Cyclone context above warnings: translucent cone + white track line.
    // Cones are large; the viewport check keeps off-screen storms cheap.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto& storm : nhcStorms_) {
        if (storm.cone.size() >= 4) {
            QPolygonF polygon;
            polygon.reserve(storm.cone.size());
            for (const auto& lonLat : storm.cone) polygon.push_back(screenPoint(lonLat.y(), lonLat.x()));
            if (viewport.intersects(polygon.boundingRect())) {
                QColor fill(255, 123, 0);
                fill.setAlpha(30);
                painter.setBrush(fill);
                painter.setPen(QPen(QColor(255, 123, 0), 1.5));
                painter.drawPolygon(polygon, Qt::OddEvenFill);
                if (zoom_ >= 5 && !storm.name.isEmpty()) {
                    const auto bounds = polygon.boundingRect();
                    painter.setPen(QColor(255, 200, 150));
                    painter.setFont(hudFont(7, QFont::DemiBold));
                    painter.drawText(QRectF(bounds.left(), bounds.top() - 18, 240, 16),
                                     Qt::AlignLeft | Qt::AlignVCenter, storm.name);
                }
            }
        }
        if (storm.track.size() >= 2) {
            QPolygonF line;
            for (const auto& lonLat : storm.track) line.push_back(screenPoint(lonLat.y(), lonLat.x()));
            if (viewport.intersects(line.boundingRect())) {
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(QColor(245, 245, 245), 1.5));
                painter.drawPolyline(line);
            }
        }
    }
    painter.restore();
}

void RadarMapCanvas::paintWpcOutlook(QPainter& painter) {
    if (!wpcVisible_ || wpcOutlooks_.isEmpty()) return;
    // Same background slot as the SPC outlooks: official WPC fills at low
    // alpha. Day 1 paints last so it wins overlaps; MDT over SLGT over MRGL.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QVector<const SpcOutlookFeature*> ordered;
    for (const auto& feature : wpcOutlooks_) ordered.push_back(&feature);
    std::sort(ordered.begin(), ordered.end(), [](const SpcOutlookFeature* a, const SpcOutlookFeature* b) {
        if (a->day != b->day) return a->day > b->day;
        return a->dn < b->dn;
    });
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto* feature : ordered) {
        QColor fill(feature->fill.isEmpty() ? QStringLiteral("#38A800") : feature->fill);
        QColor stroke(feature->stroke.isEmpty() ? QStringLiteral("#00734C") : feature->stroke);
        fill.setAlpha(34);
        painter.setBrush(fill);
        painter.setPen(QPen(stroke, 1.5));
        for (const auto& ring : feature->rings) {
            QPolygonF polygon;
            polygon.reserve(ring.exterior.size());
            for (const auto& lonLat : ring.exterior)
                polygon.push_back(screenPoint(lonLat.y(), lonLat.x()));
            if (!viewport.intersects(polygon.boundingRect())) continue;
            painter.drawPolygon(polygon, Qt::OddEvenFill);
            if (zoom_ >= 6 && !feature->label2.isEmpty()) {
                double cx = 0.0, cy = 0.0;
                for (const auto& point : polygon) {
                    cx += point.x();
                    cy += point.y();
                }
                cx /= std::max(1.0, static_cast<double>(polygon.size()));
                cy /= std::max(1.0, static_cast<double>(polygon.size()));
                painter.setPen(stroke);
                painter.setFont(hudFont(7, QFont::DemiBold));
                painter.drawText(QRectF(cx - 90, cy - 10, 180, 20), Qt::AlignCenter,
                                 QStringLiteral("ERO D%1 %2").arg(feature->day).arg(feature->label2));
            }
        }
    }
    painter.restore();
}

void RadarMapCanvas::paintHmsSmoke(QPainter& painter) {
    if (!hmsVisible_ || hmsPlumes_.isEmpty()) return;
    // Smoke shading above warnings: official HMS hues (green/yellow/red)
    // at low alpha, density in the label. Never hides what is underneath.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto& plume : hmsPlumes_) {
        if (plume.ring.size() < 4) continue;
        QPolygonF polygon;
        polygon.reserve(plume.ring.size());
        for (const auto& lonLat : plume.ring) polygon.push_back(screenPoint(lonLat.y(), lonLat.x()));
        if (!viewport.intersects(polygon.boundingRect())) continue;
        const QColor base = plume.density == HmsSmokeDensity::Heavy     ? QColor(255, 0, 0)
                            : plume.density == HmsSmokeDensity::Medium ? QColor(255, 255, 0)
                                                                       : QColor(0, 255, 0);
        QColor fill = base;
        fill.setAlpha(40);
        painter.setBrush(fill);
        painter.setPen(QPen(base, 1.0));
        painter.drawPolygon(polygon, Qt::OddEvenFill);
        if (zoom_ >= 6) {
            const auto bounds = polygon.boundingRect();
            painter.setPen(base);
            painter.setFont(hudFont(7, QFont::DemiBold));
            painter.drawText(QRectF(bounds.left(), bounds.top() - 18, 200, 16),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             QStringLiteral("SMOKE %1").arg(hmsSmokeDensityLabel(plume.density)));
        }
    }
    painter.restore();
}

std::optional<HmsFirePoint> RadarMapCanvas::hmsFireNear(const QPointF& point) const {
    if (!hmsVisible_ || hmsFires_.isEmpty()) return std::nullopt;
    const HmsFirePoint* best = nullptr;
    double bestDistance = 12.0;
    for (const auto& fire : hmsFires_) {
        const auto firePoint = screenPoint(fire.latitudeDeg, fire.longitudeDeg);
        const double distance = QLineF(firePoint, point).length();
        if (distance < bestDistance) {
            bestDistance = distance;
            best = &fire;
        }
    }
    if (!best) return std::nullopt;
    return *best;
}

void RadarMapCanvas::paintHmsFires(QPainter& painter) {
    if (!hmsVisible_ || hmsFires_.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF viewport(rect().adjusted(-40, -40, 40, 40));
    // Declutter like METAR dots: one marker per cell below zoom 7, so a
    // big complex reads as embers instead of an orange blob.
    QSet<QString> occupiedCells;
    const bool declutter = zoom_ < 7;
    painter.setFont(hudFont(7, QFont::DemiBold));
    for (const auto& fire : hmsFires_) {
        const auto point = screenPoint(fire.latitudeDeg, fire.longitudeDeg);
        if (!viewport.contains(point)) continue;
        if (declutter) {
            const auto cell = QStringLiteral("%1/%2")
                                  .arg(static_cast<int>(point.x()) / 14)
                                  .arg(static_cast<int>(point.y()) / 14);
            if (occupiedCells.contains(cell)) continue;
            occupiedCells.insert(cell);
        }
        painter.setPen(QPen(QColor(10, 14, 17), 1.5));
        painter.setBrush(QColor(255, 140, 0));
        painter.drawEllipse(point, 3.0, 3.0);
    }
    painter.restore();
}

void RadarMapCanvas::paintDatPaths(QPainter& painter) {
    if (!datVisible_ || datPaths_.isEmpty()) return;
    // Survey centerlines above warnings: EF-colored polylines with a start
    // dot. Post-event ground truth, never a forecast.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF viewport(rect().adjusted(-80, -80, 80, 80));
    for (const auto& path : datPaths_) {
        if (path.line.size() < 2) continue;
        QPolygonF line;
        line.reserve(path.line.size());
        for (const auto& lonLat : path.line) line.push_back(screenPoint(lonLat.y(), lonLat.x()));
        if (!viewport.intersects(line.boundingRect())) continue;
        QString stroke;
        QString fill;
        datPathColors(path.efScale, stroke, fill);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(stroke), 2.0));
        painter.drawPolyline(line);
        painter.setPen(QPen(QColor(10, 14, 17), 1.5));
        painter.setBrush(QColor(stroke));
        painter.drawEllipse(line.front(), 3.5, 3.5);
        if (zoom_ >= 6 && !path.efScale.isEmpty()) {
            painter.setPen(QColor(stroke));
            painter.setFont(hudFont(7, QFont::DemiBold));
            painter.drawText(QRectF(line.front().x() + 8.0, line.front().y() - 18, 120, 16),
                             Qt::AlignLeft | Qt::AlignVCenter, path.efScale.toUpper());
        }
    }
    painter.restore();
}


} // namespace cappedweather
