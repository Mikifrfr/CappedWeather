#include "app/radar_map_canvas_internal.hpp"

#include "app/radar_map_canvas.hpp"

#include <QHash>

#include <mutex>

namespace cappedweather::radar_canvas_detail {

namespace {

std::mutex requestTokenMutex;
QHash<const RadarMapCanvas*, std::shared_ptr<std::atomic<int>>> volumeRequestTokens;
QHash<const RadarMapCanvas*, std::shared_ptr<std::atomic<int>>> overlayRequestTokens;

std::shared_ptr<std::atomic<int>> acquireToken(
    QHash<const RadarMapCanvas*, std::shared_ptr<std::atomic<int>>>& registry,
    const RadarMapCanvas* canvas) {
    const std::scoped_lock lock(requestTokenMutex);
    auto& token = registry[canvas];
    if (!token) token = std::make_shared<std::atomic<int>>(0);
    return token;
}

void releaseToken(QHash<const RadarMapCanvas*, std::shared_ptr<std::atomic<int>>>& registry,
                  const RadarMapCanvas* canvas) {
    const std::scoped_lock lock(requestTokenMutex);
    const auto token = registry.take(canvas);
    if (token) token->fetch_add(1, std::memory_order_relaxed);
}

} // namespace

std::shared_ptr<std::atomic<int>> volumeRequestToken(const RadarMapCanvas* canvas) {
    return acquireToken(volumeRequestTokens, canvas);
}

void releaseVolumeRequestToken(const RadarMapCanvas* canvas) {
    releaseToken(volumeRequestTokens, canvas);
}

std::shared_ptr<std::atomic<int>> overlayRequestToken(const RadarMapCanvas* canvas) {
    return acquireToken(overlayRequestTokens, canvas);
}

void releaseOverlayRequestToken(const RadarMapCanvas* canvas) {
    releaseToken(overlayRequestTokens, canvas);
}

} // namespace cappedweather::radar_canvas_detail
