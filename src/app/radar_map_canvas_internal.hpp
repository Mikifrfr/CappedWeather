#pragma once

// Private helpers shared by the radar_map_canvas translation units.
//
// This header is not part of the app's public surface: only
// radar_map_canvas*.cpp may include it. It exists so the render-request
// registries and the GUI-delivery helper have one definition across the
// split TUs instead of internal-linkage copies.

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QColor>
#include <QFont>
#include <QVector>

#include <atomic>
#include <memory>
#include <utility>

#include "app/radar_map_canvas.hpp"

namespace cappedweather {

// Shared HUD constant; the split paint translation units use it unqualified.
inline constexpr double kPi = 3.14159265358979323846;

namespace radar_canvas_detail {

// Per-panel request token registries. A worker must never dereference the
// QObject: QPointer is not thread-safe, and converting it to QObject* on a
// worker races with panel destruction. The shared atomic is the off-thread
// lifetime boundary: every new request bumps it, and destruction bumps it
// before erasing, so in-flight work sees a stale id and stops.
std::shared_ptr<std::atomic<int>> volumeRequestToken(const RadarMapCanvas* canvas);
void releaseVolumeRequestToken(const RadarMapCanvas* canvas);
std::shared_ptr<std::atomic<int>> overlayRequestToken(const RadarMapCanvas* canvas);
void releaseOverlayRequestToken(const RadarMapCanvas* canvas);

// Shared painting helpers defined in radar_map_canvas.cpp. They stay there so
// the HUD font scale remains one process-wide value; the split paint TUs call
// these wrappers instead of duplicating the anonymous-namespace helpers.
QFont hudFont(int pointSize, QFont::Weight weight = QFont::Normal);
QColor productColor(ProductKind product, double normalized,
                    RadarMapCanvas::PaletteKind palette, int opacityPercent,
                    const QVector<RadarMapCanvas::PaletteStop>& custom = {});

// Deliver a callback on the GUI thread without using the canvas as the
// invoke context. The captured QPointer is read only inside this queued
// functor, which always runs on the GUI thread; if QCoreApplication is gone
// there is nobody left to deliver to and the callback is dropped.
template <typename Fn>
void postToGui(Fn&& fn) {
    QObject* context = QCoreApplication::instance();
    if (!context) return;
    QMetaObject::invokeMethod(context, std::forward<Fn>(fn), Qt::QueuedConnection);
}

} // namespace radar_canvas_detail
} // namespace cappedweather
