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

void RadarMapCanvas::setVolume3dMode(const bool enabled) {
    if (volume3d_ == enabled) return;
    volume3d_ = enabled;
    if (volume3d_) {
        // Start from a readable oblique view instead of wherever the last
        // session left the camera.
        volumeOrbitAzimuth_ = 180.0;
        volumeOrbitElevation_ = 40.0;
        volumeDistance_ = 420000.0;
        volumeTarget_[0] = 0.0;
        volumeTarget_[1] = 0.0;
        volumeTarget_[2] = 7000.0;
        // Toggling the view on is the operator asking again: retry a GPU that
        // failed earlier instead of leaving the panel on the CPU march for the
        // rest of the session. The failure stays sticky per frame (a dead device
        // is not retried on every orbit), not per deliberate toggle.
        volumeGpuFailed_ = false;
        volumeGpuError_.clear();
        rebuildVolumeRender();
    }
    update();
    emit volume3dModeToggled(volume3d_);
}

void RadarMapCanvas::setVolume3dBackend(const VolumeBackend backend) {
    if (volumeBackend_ == backend) return;
    volumeBackend_ = backend;
    // A deliberate re-selection is a retry: the sticky failure belongs to the
    // previous attempt, not to this one.
    volumeGpuFailed_ = false;
    volumeGpuError_.clear();
    // The frame on screen was drawn by the previous backend, so its label and
    // its cost stop describing this panel the moment the backend changes. Drop
    // them and let the next frame repaint; the panel says "Building" for the
    // few hundred ms that takes rather than showing a backend that is no longer
    // drawing it.
    volumeImage_ = QImage();
    volumeRenderMs_ = 0.0;
    volumeFrameGpu_ = false;
    volumeGpuBackend_.clear();
    if (volume3d_) rebuildVolumeRender();
    update();
}

namespace {

// The operator's escape hatch out of the GPU path, read once: the probe and the
// bench A/B the two backends by setting CAPPEDWEATHER_VOLUME_GPU=0 on the same
// binary. Not a UI action, so it does not get a shortcut-dialog line.
bool volumeGpuDisabledByEnv() {
    static const bool disabled = qEnvironmentVariableIsSet("CAPPEDWEATHER_VOLUME_GPU") &&
                                 qEnvironmentVariableIntValue("CAPPEDWEATHER_VOLUME_GPU") == 0;
    return disabled;
}

// Project an ENU point to panel pixels with a volume camera. False when the
// point is behind the eye. Inverse of the marcher's pixel-to-ray mapping.
bool projectVolumePoint(const VolumeCamera& camera, const double point[3], const int width,
                        const int height, QPointF* out) {
    const double dx = point[0] - camera.eye[0];
    const double dy = point[1] - camera.eye[1];
    const double dz = point[2] - camera.eye[2];
    const double xd = dx * camera.right[0] + dy * camera.right[1] + dz * camera.right[2];
    const double yd = dx * camera.up[0] + dy * camera.up[1] + dz * camera.up[2];
    const double zd = dx * camera.forward[0] + dy * camera.forward[1] + dz * camera.forward[2];
    if (zd <= 1.0) return false;
    const double aspect = static_cast<double>(width) / static_cast<double>(std::max(1, height));
    const double px = camera.focal * xd / zd;
    const double py = camera.focal * yd / zd;
    out->setX((px / aspect * 0.5 + 0.5) * width);
    out->setY((0.5 - py * 0.5) * height);
    return true;
}

// Panel pixel -> ground-plane ENU point: the exact inverse of the marcher's
// pixel-to-ray mapping (same aspect term, same focal), so a box dragged on
// screen lands where the pixel looks. A pixel above the horizon has no ground
// point; with `clampAboveHorizon` it is clamped to the coverage circle along
// its own heading, so a low orbit still boxes instead of refusing the gesture,
// and without it the mapping honestly reports that there is no ground there.
bool groundPointFromCamera(const double target[3], const double azimuthDeg,
                           const double elevationDeg, const double distanceMeters,
                           const QPointF& pixel, const int width, const int height,
                           const double coverageMeters, const bool clampAboveHorizon,
                           double* xMeters, double* yMeters) {
    if (width <= 0 || height <= 0) return false;
    const VolumeBrick frame;
    const VolumeCamera camera =
        volumeCameraFor(frame, azimuthDeg, elevationDeg, distanceMeters, target);
    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    const double px = ((pixel.x() + 0.5) / static_cast<double>(width) * 2.0 - 1.0) * aspect;
    const double py = 1.0 - (pixel.y() + 0.5) / static_cast<double>(height) * 2.0;
    double dir[3] = {
        camera.forward[0] * camera.focal + camera.right[0] * px + camera.up[0] * py,
        camera.forward[1] * camera.focal + camera.right[1] * px + camera.up[1] * py,
        camera.forward[2] * camera.focal + camera.right[2] * px + camera.up[2] * py,
    };
    const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(length > 1e-12)) return false;
    for (double& component : dir) component /= length;
    if (dir[2] < -1e-6) {
        const double t = -camera.eye[2] / dir[2];
        if (t > 1.0) {
            *xMeters = camera.eye[0] + dir[0] * t;
            *yMeters = camera.eye[1] + dir[1] * t;
            return true;
        }
    }
    if (!clampAboveHorizon) return false;
    const double heading = std::hypot(dir[0], dir[1]);
    if (!(heading > 1e-9)) return false; // straight down: no heading to follow
    const double dx = dir[0] / heading;
    const double dy = dir[1] / heading;
    const double along = camera.eye[0] * dx + camera.eye[1] * dy;
    const double eyeRadiusSq = camera.eye[0] * camera.eye[0] + camera.eye[1] * camera.eye[1];
    const double discriminant = along * along - eyeRadiusSq + coverageMeters * coverageMeters;
    const double travel = discriminant > 0.0 ? (-along + std::sqrt(discriminant)) : 0.0;
    *xMeters = camera.eye[0] + dx * travel;
    *yMeters = camera.eye[1] + dy * travel;
    return true;
}

// Boxes are derived from a drag, so exact double equality would rebuild the
// brick on a floating-point no-op gesture. One metre is below a voxel anywhere.
bool sameVolume3dBox(const RadarMapCanvas::Volume3dBox& a,
                     const RadarMapCanvas::Volume3dBox& b) {
    return std::fabs(a.centerXMeters - b.centerXMeters) < 1.0 &&
           std::fabs(a.centerYMeters - b.centerYMeters) < 1.0 &&
           std::fabs(a.halfExtentMeters - b.halfExtentMeters) < 1.0;
}

// buildVolumeBrick() consumes packed gates, so the 3D velocity brick needs a
// private copy of the chunk with the processed (dealiased / storm-relative)
// values re-encoded through the ray's own scale/offset. NaN is a hole, not a
// value: both sentinel conventions treat 0/1 as "no measurement", and every
// real gate is clamped to the 16-bit span. The source chunk is never mutated.
std::shared_ptr<const DecodedChunk> processedVelocityChunk(
    const std::shared_ptr<const DecodedChunk>& chunk,
    const std::shared_ptr<const ProcessedVelocity>& processed) {
    if (!chunk || !processed || processed->size() != chunk->rays.size()) return chunk;
    auto copy = std::make_shared<DecodedChunk>(*chunk);
    const auto velocityIndex = static_cast<std::size_t>(ProductKind::Velocity);
    for (std::size_t rayIndex = 0; rayIndex < copy->rays.size(); ++rayIndex) {
        auto& ray = copy->rays[rayIndex];
        auto& encoded = ray.fields[velocityIndex];
        if (encoded.empty()) continue;
        const auto& values = (*processed)[rayIndex];
        if (values.size() != encoded.size()) continue;
        const float scale = ray.scaleByProduct[velocityIndex];
        const float offset = ray.offsetByProduct[velocityIndex];
        if (!std::isfinite(scale) || scale <= 0.0F || !std::isfinite(offset)) continue;
        for (std::size_t gate = 0; gate < encoded.size(); ++gate) {
            const float value = values[gate];
            if (!std::isfinite(value)) {
                encoded[gate] = 1;
                continue;
            }
            const double code =
                std::round(static_cast<double>(value) * scale + static_cast<double>(offset));
            encoded[gate] = static_cast<std::uint16_t>(std::clamp(code, 2.0, 65534.0));
        }
    }
    return copy;
}

} // namespace

void RadarMapCanvas::rebuildVolumeRender() {
    rebuildVolumeRender(false);
}

void RadarMapCanvas::rebuildVolumeRender(const bool fast) {
    if (!volume3d_ || width() <= 0 || height() <= 0) return;
    const auto requestToken = radar_canvas_detail::volumeRequestToken(this);
    const auto requestId = requestToken->fetch_add(1, std::memory_order_relaxed) + 1;
    // Keep the member mirror for GUI-thread readers; the worker compares the
    // shared token, never the QObject.
    volumeRequestId_.store(requestId, std::memory_order_relaxed);
    const auto chunk = chunk_;
    const auto product = product_;
    const auto palette = palette_;
    const auto customPalette = customPalette_;
    const auto opacity = radarOpacity_;
    const auto brick = brick_;
    const auto brickChunk = brickChunk_;
    const auto brickProduct = brickProduct_;
    const auto box = volumeBox_;
    const auto cachedBox = brickBox_;
    const QSize logicalSize = size();
    const auto orbitAzimuth = volumeOrbitAzimuth_;
    const auto orbitElevation = volumeOrbitElevation_;
    const auto orbitDistance = volumeDistance_;
    double orbitTarget[3] = {volumeTarget_[0], volumeTarget_[1], volumeTarget_[2]};
    // While orbiting, march at third resolution for responsiveness and
    // refine on release; idle renders use half resolution. Same policy on both
    // backends so GPU and CPU frames describe the same rays.
    const int divisor = fast ? 3 : 2;
    // Auto means "GPU unless it already failed or the operator turned it off";
    // a failed device stays failed so a panel never slideshows on 900 ms CPU
    // frames without saying so.
    const bool useGpu = volumeBackend_ == VolumeBackend::Gpu ||
                        (volumeBackend_ == VolumeBackend::Auto && !volumeGpuFailed_ &&
                         !volumeGpuDisabledByEnv());
    // 3D velocity must march the same processed gates as the 2D overlay, not
    // the raw folded codes. If processing is still in flight, supersede any
    // raw-brick request and wait for the completion callback to rebuild.
    const bool processed3dVelocity = product == ProductKind::Velocity &&
                                     velocityOptions_.mode != VelocityProcessingMode::Native;
    const auto processedVelocity = processed3dVelocity ? processedVelocity_ : nullptr;
    if (processed3dVelocity && !processedVelocity) {
        if (!velocityBuildPending_) refreshVelocityProcessing();
        return;
    }
    const QPointer<RadarMapCanvas> guard(this);
    QThreadPool::globalInstance()->start(
        [guard, requestId, requestToken, chunk, product, palette, customPalette, opacity, brick,
         brickChunk, brickProduct, box, cachedBox, logicalSize, orbitAzimuth, orbitElevation,
         orbitDistance, orbitTarget, divisor, useGpu, processed3dVelocity,
         processedVelocity] {
            const auto stale = [&] {
                return requestId != requestToken->load(std::memory_order_relaxed);
            };
            const auto publishEmpty = [&] {
                if (stale()) return;
                radar_canvas_detail::postToGui([guard, requestId, requestToken, chunk, product] {
                    if (!guard || requestId != requestToken->load(std::memory_order_relaxed))
                        return;
                    guard->brick_.reset();
                    guard->brickChunk_ = chunk;
                    guard->brickProduct_ = product;
                    guard->brickBox_ = Volume3dBox{};
                    guard->volumeImage_ = QImage();
                    guard->update();
                });
            };
            // Derived grids (Echo Tops, VIL) are 2D products: no volume to march.
            if (isDerivedProduct(product) || !chunk || chunk->rays.empty()) {
                publishEmpty();
                return;
            }
            std::shared_ptr<const VolumeBrick> brickNow = brick;
            double buildMs = 0.0;
            // Cache identity stays the source chunk; only the build input is
            // the processed-velocity copy, so orbiting reuses the brick.
            std::shared_ptr<const DecodedChunk> buildChunk = chunk;
            if (processed3dVelocity)
                buildChunk = processedVelocityChunk(chunk, processedVelocity);
            // The box is part of the cache key: a new box is a new brick, and
            // the same box must not rebuild on a no-op drag.
            if (!brickNow || brickChunk != chunk || brickProduct != product ||
                !sameVolume3dBox(cachedBox, box)) {
                VolumeBrickDims brickDims;
                brickDims.nz = 128;
                brickDims.halfExtentMeters = box.halfExtentMeters;
                brickDims.centerXMeters = box.centerXMeters;
                brickDims.centerYMeters = box.centerYMeters;
                QElapsedTimer buildTimer;
                buildTimer.start();
                VolumeBrick fresh = buildVolumeBrick(*buildChunk, product, brickDims);
                buildMs = static_cast<double>(buildTimer.elapsed());
                brickNow = std::make_shared<const VolumeBrick>(std::move(fresh));
            }
            if (stale()) return;
            // Transfer stops sampled from the live palette so 2D and 3D agree
            // on color. Alpha stays a fixed ramp here (the RHI LUT mirrors it)
            // scaled by the echo opacity. Shared with the RHI backend through
            // volumeTransferStops() so both marches use one ramp.
            const std::vector<RgbaStop> stops = volumeTransferStops(product, palette, customPalette);
            const int renderWidth = std::max(1, logicalSize.width() / divisor);
            const int renderHeight = std::max(1, logicalSize.height() / divisor);
            const double frameTarget[3] = {brickNow->centerXMeters, brickNow->centerYMeters,
                                           orbitTarget[2]};
            const VolumeCamera camera =
                volumeCameraFor(*brickNow, orbitAzimuth, orbitElevation, orbitDistance, frameTarget);
            // One publish path for both backends: same staleness gate, same
            // fields, so the chip, the orbit grid and the next frame never care
            // which march produced the image. `gpuBackend` is the API the device
            // reported ("Direct3D 11"), empty for a CPU frame; the chip names it.
            const auto publish = [&](QImage rendered, const double renderMs,
                                     const double buildMs, const bool gpu,
                                     const QString& gpuBackend) {
                if (stale()) return;
                radar_canvas_detail::postToGui([guard, requestId, requestToken, brickNow,
                                                 rendered = std::move(rendered), renderMs, buildMs,
                                                 logicalSize, orbitAzimuth, orbitElevation,
                                                 orbitDistance, orbitTarget, gpu, gpuBackend] {
                    if (!guard || requestId != requestToken->load(std::memory_order_relaxed))
                        return;
                    guard->brick_ = brickNow;
                    guard->brickChunk_ = guard->chunk_;
                    guard->brickProduct_ = guard->product_;
                    // The box this brick really covers, read back from the brick
                    // itself so the cache key can never disagree with the data.
                    guard->brickBox_ = Volume3dBox{brickNow->centerXMeters,
                                                   brickNow->centerYMeters,
                                                   brickNow->halfExtentMeters};
                    guard->volumeImage_ = rendered;
                    guard->volumeImageLogicalSize_ = logicalSize;
                    guard->volumeRenderMs_ = renderMs;
                    if (buildMs > 0.0) guard->volumeBuildMs_ = buildMs;
                    // The chip names the backend that produced *this* frame, and
                    // the ms beside it is this frame's. No optimistic label: a
                    // panel that fell back must never read "(Direct3D 11)".
                    guard->volumeFrameGpu_ = gpu;
                    guard->volumeGpuBackend_ = gpu ? gpuBackend : QString();
                    if (gpu) {
                        guard->volumeGpuFailed_ = false;
                        guard->volumeGpuError_.clear();
                    }
                    guard->volumeImageAzimuth_ = orbitAzimuth;
                    guard->volumeImageElevation_ = orbitElevation;
                    guard->volumeImageDistance_ = orbitDistance;
                    for (int axis = 0; axis < 3; ++axis)
                        guard->volumeImageTarget_[axis] = orbitTarget[axis];
                    guard->volumeTarget_[0] = brickNow->centerXMeters;
                    guard->volumeTarget_[1] = brickNow->centerYMeters;
                    guard->update();
                });
            };
            if (useGpu) {
                const VolumeGpuFrame frame = renderVolumeResident(
                    brickNow, camera, stops, opacity, QSize(renderWidth, renderHeight));
                if (frame.ok) {
                    publish(frame.image, frame.frameMs, buildMs, true, frame.backend);
                    return;
                }
                // One line, once: the panel is marching on the CPU because the
                // device would not run, not because nobody asked. Then fall
                // through, because this request still owes the panel a frame.
                radar_canvas_detail::postToGui([guard, requestId, requestToken,
                                                   message = frame.error] {
                    if (!guard || requestId != requestToken->load(std::memory_order_relaxed))
                        return;
                    if (guard->volumeGpuFailed_ && guard->volumeGpuError_ == message) return;
                    guard->volumeGpuFailed_ = true;
                    guard->volumeGpuError_ = message;
                    guard->volumeFrameGpu_ = false;
                    qWarning().noquote() << "3D: GPU raymarch failed, using the CPU march -" << message;
                    guard->update();
                });
            }
            QImage image(renderWidth, renderHeight, volumePreviewFormat);
            image.fill(Qt::transparent);
            const double spanX = 2.0 * brickNow->halfExtentMeters / brickNow->nx;
            const double spanY = 2.0 * brickNow->halfExtentMeters / brickNow->ny;
            const double spanZ = brickNow->topMeters / brickNow->nz;
            const double stepMeters = std::max({spanX, spanY, spanZ}) * 0.5;
            const double diagonalMeters =
                std::sqrt(8.0 * brickNow->halfExtentMeters * brickNow->halfExtentMeters +
                          brickNow->topMeters * brickNow->topMeters);
            const int maxSteps = static_cast<int>(diagonalMeters / stepMeters) + 2;
            const double aspect = static_cast<double>(renderWidth) / renderHeight;
            const float opacityScale = static_cast<float>(opacity) / 100.0F;
            constexpr float kAmbient = 0.46F;
            constexpr double kLight[3] = {-0.5, -0.5, 0.7071};
            constexpr float kDensityPerMeter = 1.2e-3F;
            QElapsedTimer timer;
            timer.start();
            for (int y = 0; y < renderHeight; ++y) {
                if ((y & 15) == 0 && stale()) return;
                auto* scan = reinterpret_cast<QRgb*>(image.scanLine(y));
                for (int x = 0; x < renderWidth; ++x) {
                    const double px = ((static_cast<double>(x) + 0.5) / renderWidth * 2.0 - 1.0) * aspect;
                    const double py = 1.0 - (static_cast<double>(y) + 0.5) / renderHeight * 2.0;
                    double dir[3] = {
                        camera.forward[0] * camera.focal + camera.right[0] * px + camera.up[0] * py,
                        camera.forward[1] * camera.focal + camera.right[1] * px + camera.up[1] * py,
                        camera.forward[2] * camera.focal + camera.right[2] * px + camera.up[2] * py,
                    };
                    const double dirLen = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
                    for (int axis = 0; axis < 3; ++axis) dir[axis] /= dirLen;
                    const auto hit = intersectVolumeBox(*brickNow, camera.eye, dir);
                    if (!hit.has_value() || hit->tExit <= 0.0) continue;
                    double t = std::max(hit->tEnter, 0.0);
                    float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
                    int steps = 0;
                    while (t < hit->tExit && a < 0.98F && steps < maxSteps) {
                        const double sx = camera.eye[0] + dir[0] * t;
                        const double sy = camera.eye[1] + dir[1] * t;
                        const double sz = camera.eye[2] + dir[2] * t;
                        const auto sample = sampleBrickTrilinear(*brickNow, sx, sy, sz);
                        if (sample.has_value()) {
                            const Rgba color = evaluateTransfer(stops, sample->value01);
                            const float sigma = color.a * sample->coverage * opacityScale;
                            // Beer-Lambert along the step, not a per-sample alpha:
                            // a fixed alpha saturates within two samples and the
                            // ray becomes a fog shell instead of an integrated
                            // volume, which is what makes shading unreadable.
                            const float gate =
                                1.0F - std::exp(-sigma * kDensityPerMeter *
                                                static_cast<float>(stepMeters));
                            if (gate > 0.002F) {
                                float shade = kAmbient;
                                if (const auto normal = brickSurfaceNormal(*brickNow, sx, sy, sz)) {
                                    const double lit = normal->x * kLight[0] +
                                                       normal->y * kLight[1] +
                                                       normal->z * kLight[2];
                                    shade += (1.0F - kAmbient) *
                                             static_cast<float>(std::max(0.0, lit));
                                }
                                r += (1.0F - a) * color.r * shade * gate;
                                g += (1.0F - a) * color.g * shade * gate;
                                b += (1.0F - a) * color.b * shade * gate;
                                a += (1.0F - a) * gate;
                            }
                        }
                        t += stepMeters;
                        ++steps;
                    }
                    if (a <= 0.0F) continue;
                    scan[x] = volumePreviewPixel(r, g, b, a);
                }
            }
            const double renderMs = static_cast<double>(timer.elapsed());
            // CPU frame: no RHI API to name, so the chip's backend field is the
            // panel's own literal "CPU".
            publish(std::move(image), renderMs, buildMs, false, QString());
        });
}

bool RadarMapCanvas::Volume3dBox::fullRange() const {
    return std::fabs(centerXMeters) < 1.0 && std::fabs(centerYMeters) < 1.0 &&
           std::fabs(halfExtentMeters - kVolume3dFullRangeHalfMeters) < 1.0;
}

RadarMapCanvas::Volume3dBox RadarMapCanvas::clampVolume3dBox(Volume3dBox box,
                                                             const double coverageMeters) {
    const double coverage = std::max(coverageMeters, kVolume3dMinimumBoxMeters);
    if (!std::isfinite(box.centerXMeters) || !std::isfinite(box.centerYMeters) ||
        !std::isfinite(box.halfExtentMeters)) {
        // A broken drag falls back to the box that is never empty rather than
        // handing NaN extents to the builder.
        return Volume3dBox{};
    }
    // A square box fits the coverage circle only below half = R / sqrt(2); the
    // minimum is the floor, so a two-pixel drag still builds a real grid.
    const double minimumHalf = 0.5 * kVolume3dMinimumBoxMeters;
    const double maximumHalf = coverage / std::sqrt(2.0);
    box.halfExtentMeters = std::clamp(box.halfExtentMeters, minimumHalf, maximumHalf);
    // Pull the centre in along its own bearing so the far corner stays inside
    // coverage. Snapping the centre onto the site would silently move the box
    // the user dragged; this keeps the direction and only shortens the reach.
    const double centreRadius = std::hypot(box.centerXMeters, box.centerYMeters);
    const double maximumCentreRadius =
        std::max(0.0, coverage - box.halfExtentMeters * std::sqrt(2.0));
    if (centreRadius > maximumCentreRadius) {
        const double scale = centreRadius > 0.0 ? maximumCentreRadius / centreRadius : 0.0;
        box.centerXMeters *= scale;
        box.centerYMeters *= scale;
    }
    return box;
}

double RadarMapCanvas::volume3dCoverageMeters() const {
    // The radar's own coverage: the ground range of the farthest decoded gate.
    // Never the echo extent - automatic ROI selection failed three times by
    // guessing where the weather was, so this ceiling is what the data reaches,
    // not what happens to light up.
    double coverage = 0.0;
    if (chunk_) {
        const auto productIndex = static_cast<std::size_t>(product_);
        for (const DecodedRay& ray : chunk_->rays) {
            if (!ray.has(product_)) continue;
            const auto& field = ray.fields.at(productIndex);
            if (field.empty()) continue;
            const double slant = gateCenterSlantRange(ray.firstGateByProduct.at(productIndex),
                                                      ray.gateSpacingByProduct.at(productIndex),
                                                      field.size() - 1);
            const EnuPoint point = gateEnu(ray.azimuthDegrees, slant, ray.elevationDegrees);
            coverage = std::max(coverage, std::hypot(point.x, point.y));
        }
    }
    if (!(coverage > 0.0)) coverage = maximumRangeMeters_;
    return std::clamp(coverage, kVolume3dMinimumBoxMeters, 500000.0);
}

bool RadarMapCanvas::volume3dProjectPoint(const double xMeters, const double yMeters,
                                          const double zMeters, QPointF* out) const {
    double target[3] = {volumeImageTarget_[0], volumeImageTarget_[1], volumeImageTarget_[2]};
    const VolumeBrick frame;
    const VolumeCamera camera = volumeCameraFor(frame, volumeImageAzimuth_, volumeImageElevation_,
                                                volumeImageDistance_, target);
    const double point[3] = {xMeters, yMeters, zMeters};
    return projectVolumePoint(camera, point, width(), height(), out);
}

bool RadarMapCanvas::volume3dGroundPointAt(const QPoint& pixel, double* xMeters,
                                           double* yMeters) const {
    double target[3] = {volumeImageTarget_[0], volumeImageTarget_[1], volumeImageTarget_[2]};
    return groundPointFromCamera(target, volumeImageAzimuth_, volumeImageElevation_,
                                 volumeImageDistance_, QPointF(pixel), width(), height(),
                                 volume3dCoverageMeters(), false, xMeters, yMeters);
}

void RadarMapCanvas::fitVolumeCameraToBox() {
    volumeTarget_[0] = volumeBox_.centerXMeters;
    volumeTarget_[1] = volumeBox_.centerYMeters;
    volumeTarget_[2] = 7000.0;
    // 2.8x the half extent is the full-range default (420 km for the 150 km
    // box), so a storm box is framed the way the radar view always was. The
    // floor keeps an 8 km box from putting the eye inside the volume.
    volumeDistance_ = std::clamp(2.8 * volumeBox_.halfExtentMeters, 60000.0, 1200000.0);
}

RadarMapCanvas::Volume3dBox RadarMapCanvas::volumeBoxFromDrag(const QPoint& start,
                                                              const QPoint& end,
                                                              bool* mapped) const {
    *mapped = false;
    const double coverage = volume3dCoverageMeters();
    double target[3] = {volumeImageTarget_[0], volumeImageTarget_[1], volumeImageTarget_[2]};
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    if (!groundPointFromCamera(target, volumeImageAzimuth_, volumeImageElevation_,
                               volumeImageDistance_, QPointF(start), width(), height(), coverage,
                               true, &x0, &y0) ||
        !groundPointFromCamera(target, volumeImageAzimuth_, volumeImageElevation_,
                               volumeImageDistance_, QPointF(end), width(), height(), coverage,
                               true, &x1, &y1)) {
        return Volume3dBox{};
    }
    *mapped = true;
    Volume3dBox box;
    box.centerXMeters = 0.5 * (x0 + x1);
    box.centerYMeters = 0.5 * (y0 + y1);
    // The brick has one half extent for x and y, so the box that can be built
    // around a rectangle is the square that covers it. The drag paints that
    // square while the mouse moves, so the box on screen is the box built.
    box.halfExtentMeters = 0.5 * std::max(std::fabs(x1 - x0), std::fabs(y1 - y0));
    return clampVolume3dBox(box, coverage);
}

void RadarMapCanvas::setVolume3dBox(const Volume3dBox& box) {
    const Volume3dBox clamped = clampVolume3dBox(box, volume3dCoverageMeters());
    if (sameVolume3dBox(clamped, volumeBox_) && sameVolume3dBox(clamped, brickBox_)) return;
    volumeBox_ = clamped;
    fitVolumeCameraToBox();
    rebuildVolumeRender();
    update();
}

void RadarMapCanvas::resetVolume3dBox() {
    volumeBox_ = Volume3dBox{}; // full range: the default that is never empty
    volumeOrbitAzimuth_ = 180.0;
    volumeOrbitElevation_ = 40.0;
    volumeDistance_ = 420000.0;
    volumeTarget_[0] = 0.0;
    volumeTarget_[1] = 0.0;
    volumeTarget_[2] = 7000.0;
    rebuildVolumeRender();
    update();
}

bool RadarMapCanvas::applyVolume3dBoxDrag(const QPoint& start, const QPoint& end) {
    bool mapped = false;
    const Volume3dBox box = volumeBoxFromDrag(start, end, &mapped);
    if (!mapped) return false;
    setVolume3dBox(box);
    return true;
}

QString RadarMapCanvas::volume3dChipLabel(const Volume3dChipState& state) {
    // Shape: "3D  KTLX REF  4 ms  (Direct3D 11)" for a GPU frame and
    // "3D  KTLX REF  1048 ms  (CPU)" for a CPU one - the operator can tell which
    // raymarcher drew the picture without asking. Before any frame has measured
    // a cost the chip says so instead of pairing a backend with a number it did
    // not produce.
    const QString radarName = state.radarName.isEmpty() ? QStringLiteral("...") : state.radarName;
    if (state.renderMs <= 0.0) {
        return QStringLiteral("3D  %1 %2  rendering (%3)")
            .arg(radarName)
            .arg(state.productShortName)
            .arg(state.pendingGpu ? QStringLiteral("GPU") : QStringLiteral("CPU"));
    }
    // Never name an API the frame did not come from: the backend string is only
    // read when the GPU drew it, and the CPU branch is the literal "CPU".
    const QString backendName =
        state.frameGpu ? (state.gpuBackend.isEmpty() ? QStringLiteral("GPU") : state.gpuBackend)
                       : QStringLiteral("CPU");
    const int milliseconds = static_cast<int>(state.renderMs);
    return QStringLiteral("3D  %1 %2  %3 ms  (%4)")
        .arg(radarName)
        .arg(state.productShortName)
        .arg(milliseconds)
        .arg(backendName);
}

void RadarMapCanvas::paintVolume3d(QPainter& painter) {
    painter.fillRect(rect(), QColor(8, 13, 16));
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    if (!volumeImage_.isNull()) {
        QSize fitted = volumeImage_.size();
        fitted.scale(size(), Qt::KeepAspectRatio);
        const QRect target((width() - fitted.width()) / 2, (height() - fitted.height()) / 2,
                           fitted.width(), fitted.height());
        painter.drawImage(target, volumeImage_);
    } else {
        painter.setPen(QColor(200, 215, 220));
        painter.setFont(hudFont(10));
        QString message = tr("Building 3D volume...");
        if (!chunk_ || chunk_->rays.empty())
            message = tr("No volume loaded");
        else if (isDerivedProduct(product_))
            message = tr("3D needs a base product (REF, VEL, ...)");
        painter.drawText(rect(), Qt::AlignCenter, message);
    }
    if (brick_ && !volumeImage_.isNull()) paintVolumeGrid(painter);
    const auto& descriptor = productDescriptor(product_);
    const QString shortName =
        QString::fromUtf8(descriptor.shortName.data(),
                          static_cast<int>(descriptor.shortName.size()));
    painter.setFont(hudFont(8, QFont::DemiBold));
    painter.setPen(QColor(232, 238, 240));
    painter.setBrush(QColor(8, 15, 19, 205));
    // The chip names the backend that produced the frame on screen, and the ms
    // beside it is that frame's cost. `volumeGpuBackend_` is the API the device
    // reported ("Direct3D 11"), so a panel drawing through the CPU never reads a
    // GPU name and vice versa - the two are written together by publish().
    Volume3dChipState chipState;
    chipState.radarName = selectedRadar_.isEmpty() ? QStringLiteral("...") : selectedRadar_;
    chipState.productShortName = shortName;
    chipState.renderMs = volumeRenderMs_;
    chipState.frameGpu = volumeFrameGpu_;
    chipState.gpuBackend = volumeGpuBackend_;
    chipState.pendingGpu = volumeBackend_ != VolumeBackend::Cpu && !volumeGpuFailed_ &&
                           !volumeGpuDisabledByEnv();
    QString label = volume3dChipLabel(chipState);
    if (brick_ && !brickBox_.fullRange()) {
        // The box is the user's choice, so say which one is on screen: a 40 km
        // box and the full range are not the same picture.
        label += QStringLiteral("  - %1 km box").arg(brickBox_.widthMeters() / 1000.0, 0, 'f', 0);
    }
    if (brick_ && brick_->interpolatedVoxels > 0) {
        // Filled voxels are reconstructed, not observed. Say so, with the share,
        // the same way an incomplete volume is flagged rather than hidden.
        const std::size_t occupied = brick_->measuredVoxels + brick_->interpolatedVoxels;
        const int filledPercent = occupied > 0
                                      ? static_cast<int>(std::lround(
                                            100.0 * static_cast<double>(brick_->interpolatedVoxels) /
                                            static_cast<double>(occupied)))
                                      : 0;
        label += QStringLiteral("  - %1 %2 interpolated (%3% reconstructed)")
                     .arg(brick_->interpolatedTilts)
                     .arg(brick_->interpolatedTilts == 1 ? QStringLiteral("tilt")
                                                        : QStringLiteral("tilts"))
                     .arg(filledPercent);
    }
    if (brick_ && brick_->measuredVoxels + brick_->interpolatedVoxels == 0) {
        // An empty box is not a quiet storm. Say it in words.
        label += QStringLiteral("  - no gates in box");
    }
    // Size the chip to its own text so the disclosure is never elided away on
    // a wide panel; elide only when the panel itself is too narrow.
    const double chipWidth =
        std::min(static_cast<double>(width()) - 24.0,
                 static_cast<double>(painter.fontMetrics().horizontalAdvance(label)) + 18.0);
    const QRectF chip(12.0, 10.0, std::max(140.0, chipWidth), 22.0);
    painter.drawRoundedRect(chip, 4, 4);
    painter.drawText(chip.adjusted(8.0, 0.0, -8.0, 0.0), Qt::AlignLeft | Qt::AlignVCenter,
                     painter.fontMetrics().elidedText(label, Qt::ElideRight,
                                                      static_cast<int>(chip.width()) - 16));
    if (!volumeGpuError_.isEmpty()) {
        // One line under the chip: the panel is marching on the CPU and this is
        // why. Text, no icon, elided rather than wrapped.
        const QRectF note(12.0, 34.0, qMin(560.0, static_cast<double>(width()) - 24.0), 18.0);
        painter.setBrush(QColor(26, 14, 10, 215));
        painter.setPen(QColor(240, 190, 150));
        painter.drawRoundedRect(note, 4, 4);
        painter.setFont(hudFont(8));
        painter.drawText(note.adjusted(8.0, 0.0, -8.0, 0.0), Qt::AlignLeft | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(
                             tr("CPU fallback: %1").arg(volumeGpuError_), Qt::ElideRight,
                             static_cast<int>(note.width()) - 16));
    }
    painter.setFont(hudFont(8));
    painter.setPen(QColor(160, 175, 182));
    painter.drawText(QRectF(12.0, height() - 30.0, width() - 24.0, 20.0),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     tr("Left-drag orbits - middle-drag moves - wheel zooms - Alt+drag boxes - "
                        "right-click exits 3D"));
}

void RadarMapCanvas::paintVolumeGrid(QPainter& painter) {
    // Ground orientation: grid, range rings, site marker, north label, all
    // projected with the image's own camera so grid and echo move as one.
    // Everything is clipped to the brick's footprint: with a dragged box the
    // frame covers 40 km, and a grid drawn out to 150 km would claim ground the
    // picture does not show.
    double target[3] = {volumeImageTarget_[0], volumeImageTarget_[1], volumeImageTarget_[2]};
    const VolumeCamera camera = volumeCameraFor(*brick_, volumeImageAzimuth_, volumeImageElevation_,
                                                volumeImageDistance_, target);
    const int w = width();
    const int h = height();
    const auto project = [&](double x, double y, double z, QPointF* out) {
        const double point[3] = {x, y, z};
        return projectVolumePoint(camera, point, w, h, out);
    };
    const Volume3dBox box{brick_->centerXMeters, brick_->centerYMeters,
                          brick_->halfExtentMeters};
    const double west = box.centerXMeters - box.halfExtentMeters;
    const double east = box.centerXMeters + box.halfExtentMeters;
    const double south = box.centerYMeters - box.halfExtentMeters;
    const double north = box.centerYMeters + box.halfExtentMeters;
    const auto inside = [&](double x, double y) {
        return x >= west - 1.0 && x <= east + 1.0 && y >= south - 1.0 && y <= north + 1.0;
    };
    const auto segment = [&](double x0, double y0, double x1, double y1) {
        if (!inside(x0, y0) || !inside(x1, y1)) return;
        QPointF a, b;
        if (project(x0, y0, 0.0, &a) && project(x1, y1, 0.0, &b)) painter.drawLine(a, b);
    };
    painter.setPen(QPen(QColor(92, 112, 122, 150), 1.0));
    // One grid step per sixth of the box: 50 km over the full range (the grid
    // this view always had) down to 10 km around a storm, never finer.
    const double gridStep = std::max(10000.0, box.widthMeters() / 6.0);
    for (double line = std::ceil(west / gridStep) * gridStep; line <= east; line += gridStep)
        segment(line, south, line, north);
    for (double line = std::ceil(south / gridStep) * gridStep; line <= north; line += gridStep)
        segment(west, line, east, line);
    // Range rings around the site: only the arcs that fall inside the box.
    painter.setPen(QPen(QColor(150, 175, 188, 170), 1.0));
    for (const double radius : {50000.0, 100000.0, 150000.0, 200000.0, 250000.0}) {
        QPointF previous;
        bool havePrevious = false;
        for (int step = 0; step <= 144; ++step) {
            const double angle = static_cast<double>(step) / 144.0 * 2.0 * kPi;
            const double x = radius * std::sin(angle);
            const double y = radius * std::cos(angle);
            if (!inside(x, y)) {
                havePrevious = false;
                continue;
            }
            QPointF point;
            if (!project(x, y, 0.0, &point)) {
                havePrevious = false;
                continue;
            }
            if (havePrevious) painter.drawLine(previous, point);
            previous = point;
            havePrevious = true;
        }
    }
    // The brick's own box as a wireframe: ground rectangle, top rectangle, four
    // risers. This is the volume on screen; during a drag the dashed one is the
    // box that will be built on release, so nothing is guessed at.
    const auto drawWire = [&](const Volume3dBox& wire, const QColor& color,
                              const Qt::PenStyle style) {
        const double xs[2] = {wire.centerXMeters - wire.halfExtentMeters,
                              wire.centerXMeters + wire.halfExtentMeters};
        const double ys[2] = {wire.centerYMeters - wire.halfExtentMeters,
                              wire.centerYMeters + wire.halfExtentMeters};
        painter.setPen(QPen(color, 1.3, style));
        const auto rectangle = [&](const double z) {
            for (int i = 0; i < 2; ++i) {
                QPointF a, b, c, d;
                if (project(xs[0], ys[i], z, &a) && project(xs[1], ys[i], z, &b))
                    painter.drawLine(a, b);
                if (project(xs[i], ys[0], z, &c) && project(xs[i], ys[1], z, &d))
                    painter.drawLine(c, d);
            }
        };
        rectangle(0.0);
        rectangle(brick_->topMeters);
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                QPointF base, apex;
                if (project(xs[ix], ys[iy], 0.0, &base) &&
                    project(xs[ix], ys[iy], brick_->topMeters, &apex))
                    painter.drawLine(base, apex);
            }
        }
    };
    drawWire(box, QColor(255, 214, 140, 150), Qt::SolidLine);
    if (volumeBoxDragActive_ && volumeBoxDragPreviewValid_)
        drawWire(volumeBoxDragPreview_, QColor(255, 240, 200, 235), Qt::DashLine);
    // Site marker + height axis.
    QPointF site;
    if (project(0.0, 0.0, 0.0, &site)) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255, 214, 140));
        painter.drawEllipse(site, 5.0, 5.0);
        painter.setPen(QColor(255, 214, 140));
        painter.setFont(hudFont(8, QFont::DemiBold));
        painter.drawText(QRectF(site.x() + 9.0, site.y() - 18.0, 120.0, 18.0),
                         Qt::AlignLeft | Qt::AlignVCenter, selectedRadar_);
        // Height axis out of the site: the one vertical cue in a pancake
        // volume (300 km wide, 20 km tall).
        QPointF axisTopPoint;
        const double axisTop[3] = {0.0, 0.0, brick_->topMeters};
        if (projectVolumePoint(camera, axisTop, w, h, &axisTopPoint)) {
            painter.setPen(QPen(QColor(255, 214, 140, 170), 1.0));
            painter.drawLine(site, axisTopPoint);
            painter.setPen(QColor(255, 214, 140, 200));
            painter.setFont(hudFont(7, QFont::DemiBold));
            painter.drawText(QRectF(axisTopPoint.x() + 6.0, axisTopPoint.y() - 16.0, 80.0, 16.0),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             QStringLiteral("%1 km").arg(brick_->topMeters / 1000.0, 0, 'f', 0));
        }
    }
    // North label rides the box's own north edge, not a fixed 168 km.
    QPointF northLabel;
    if (project(box.centerXMeters, north + 8000.0, 0.0, &northLabel)) {
        painter.setPen(QColor(200, 215, 220));
        painter.setFont(hudFont(10, QFont::DemiBold));
        painter.drawText(QRectF(northLabel.x() - 20.0, northLabel.y() - 12.0, 40.0, 24.0),
                         Qt::AlignCenter, QStringLiteral("N"));
    }
}


} // namespace cappedweather
