#pragma once

// Private helpers shared by the main_window translation units. Only
// main_window*.cpp may include this header.

#include "app/main_window.hpp"
#include "app/radar_map_canvas.hpp"
#include "app/glm_source.hpp"
#include "core/derived_products.hpp"

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QSettings>
#include <QSizePolicy>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QVector>
#include <QWidget>

#include <algorithm>

namespace cappedweather {


inline GlmLiveConfig glmConfigFromSettings() {
    QSettings settings;
    GlmLiveConfig config;
    config.refreshSeconds = settings.value(QStringLiteral("lightning/refreshSeconds"), 20).toInt();
    config.initialBackfillMinutes = settings.value(QStringLiteral("lightning/backfillMinutes"), 18).toInt();
    config.maximumConcurrentDownloads = settings.value(QStringLiteral("lightning/parallelDownloads"), 4).toInt();
    config.cessationRetentionMinutes = settings.value(QStringLiteral("lightning/cessationMinutes"), 10).toInt();
    config.grid.cellSizeDeg = settings.value(QStringLiteral("lightning/cellSizeDeg"), 0.25).toDouble();
    config.grid.jump.minFlashRatePerMin = settings.value(QStringLiteral("lightning/minFlashRate"), 12.0).toDouble();
    config.grid.jump.jumpSigmaThreshold = settings.value(QStringLiteral("lightning/sigmaThreshold"), 2.0).toDouble();
    config.grid.jump.sigmaWindowSec = settings.value(QStringLiteral("lightning/sigmaWindowMinutes"), 10.0).toDouble() * 60.0;
    config.grid.jump.rateResolutionSec = settings.value(QStringLiteral("lightning/rateResolutionSeconds"), 60.0).toDouble();
    config.grid.jump.minSigmaSamples = settings.value(QStringLiteral("lightning/minSigmaSamples"), 5).toInt();
    return config;
}

inline bool placefileUrlContainsCredentials(const QUrl& url) {    if (!url.userName().isEmpty() || !url.password().isEmpty()) return true;
    const auto items = QUrlQuery(url).queryItems(QUrl::FullyDecoded);
    return std::any_of(items.cbegin(), items.cend(), [](const auto& item) {
        const auto key = item.first.toLower();
        return key.contains(QStringLiteral("token")) || key.contains(QStringLiteral("secret")) ||
            key.contains(QStringLiteral("password")) || key == QStringLiteral("key") ||
            key.contains(QStringLiteral("api_key")) || key.contains(QStringLiteral("apikey")) ||
            key.contains(QStringLiteral("auth"));
    });
}

// Session history/spill moved to session_store.{hpp,cpp}; see MainWindow::frameChunk delegates below.

// Chip dot colors mirror the offtrack sidebar mockup.
inline QColor productChipColor(const ProductKind kind) {
    switch (kind) {
        case ProductKind::Reflectivity:
            return QColor(QStringLiteral("#22c55e"));
        case ProductKind::Velocity:
            return QColor(QStringLiteral("#38bdf8"));
        case ProductKind::SpectrumWidth:
            return QColor(QStringLiteral("#a78bfa"));
        case ProductKind::DifferentialReflectivity:
            return QColor(QStringLiteral("#f472b6"));
        case ProductKind::CorrelationCoefficient:
            return QColor(QStringLiteral("#facc15"));
        case ProductKind::DifferentialPhase:
            return QColor(QStringLiteral("#fb923c"));
        case ProductKind::EchoTop:
            return QColor(QStringLiteral("#94a3b8"));
        case ProductKind::VerticallyIntegratedLiquid:
            return QColor(QStringLiteral("#2dd4bf"));
        case ProductKind::CompositeReflectivity:
            return QColor(QStringLiteral("#4ade80"));
        case ProductKind::Cappi:
            return QColor(QStringLiteral("#a3e635"));
        case ProductKind::SpecificDifferentialPhase:
            return QColor(QStringLiteral("#e879f9"));
    }
    return QColor(QStringLiteral("#8b94a5"));
}

inline QIcon productChipIcon(const ProductKind kind) {
    constexpr int extent = 14;
    QPixmap pixmap(extent, extent);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    if (kind == ProductKind::Velocity) {
        // Split red/blue for toward/away motion.
        painter.setBrush(QColor(QStringLiteral("#f87171")));
        painter.drawRoundedRect(0, 0, extent, extent, 3, 3);
        painter.setClipRect(extent / 2, 0, extent - extent / 2, extent);
        painter.setBrush(QColor(QStringLiteral("#38bdf8")));
        painter.drawRoundedRect(0, 0, extent, extent, 3, 3);
    } else {
        painter.setBrush(productChipColor(kind));
        painter.drawRoundedRect(0, 0, extent, extent, 3, 3);
    }
    return QIcon(pixmap);
}

// Greedy word wrap for hover text. Plain-text tooltips never wrap on their
// own, which renders as one screen-wide strip; rich-text wrapping is
// DPI-dependent, so break manually at word boundaries instead.
inline QString wrapTooltipText(const QString& text, const int columns = 88) {
    QString out;
    const auto paragraphs = text.split('\n');
    for (int p = 0; p < paragraphs.size(); ++p) {
        int count = 0;
        for (const auto& word : paragraphs.at(p).split(' ', Qt::SkipEmptyParts)) {
            if (count > 0 && count + word.size() + 1 > columns) {
                out += '\n';
                count = 0;
            } else if (count > 0) {
                out += ' ';
                count += 1;
            }
            out += word;
            count += word.size();
        }
        if (p + 1 < paragraphs.size()) out += '\n';
    }
    return out;
}

// One-line "what it is" per product, for tight spaces (palette detail).
inline QString productShortBlurb(const ProductKind kind) {
    switch (kind) {
        case ProductKind::Reflectivity:
            return QStringLiteral("Precipitation intensity and size");
        case ProductKind::Velocity:
            return QStringLiteral("Motion toward or away from the radar");
        case ProductKind::SpectrumWidth:
            return QStringLiteral("Velocity spread inside one gate");
        case ProductKind::DifferentialReflectivity:
            return QStringLiteral("Target shape: flat rain vs tumbling hail");
        case ProductKind::CorrelationCoefficient:
            return QStringLiteral("Target uniformity; low means a mix or debris");
        case ProductKind::DifferentialPhase:
            return QStringLiteral("Phase shift along the beam (heavy rain tracer)");
        case ProductKind::EchoTop:
            return QStringLiteral("Highest 18 dBZ altitude: updraft strength");
        case ProductKind::VerticallyIntegratedLiquid:
            return QStringLiteral("Column liquid: hail and downburst potential");
        case ProductKind::CompositeReflectivity:
            return QStringLiteral("Strongest echo in the column, all tilts");
        case ProductKind::Cappi:
            return QStringLiteral("Reflectivity at one constant altitude");
        case ProductKind::SpecificDifferentialPhase:
            return QStringLiteral("Rain rate from how fast phase grows downrange");
    }
    return {};
}

// Full hover explainer per product: what it measures, how to read it, and
// the thresholds that matter. Chips show only abbreviations, so this tooltip
// (plus the palette detail and the spelled-out label) is where the product
// gets explained.
inline QString productExplainer(const ProductKind kind) {
    switch (kind) {
        case ProductKind::Reflectivity:
            return QStringLiteral(
                "Returned power: precipitation intensity and size. Higher means heavier "
                "rain, hail, or debris. Rough scale: under 20 dBZ light, 35+ moderate, "
                "50+ severe, 60+ likely hail. A bright core inside weak echo can be debris.");
        case ProductKind::Velocity:
            return QStringLiteral(
                "Motion directly toward (cool colors) or away (warm) from the radar: "
                "only the radial component, never the full wind. Tight red/green "
                "couplets mark rotation. Values wrap past the Nyquist velocity, "
                "use Dealiased or storm-relative mode to unwrap.");
        case ProductKind::SpectrumWidth:
            return QStringLiteral(
                "Spread of velocities inside one gate. High values mean turbulence, "
                "strong shear, or debris: tornadic debris shows very high width "
                "collocated with low correlation coefficient.");
        case ProductKind::DifferentialReflectivity:
            return QStringLiteral(
                "Horizontal vs vertical return: big flat raindrops read high, tumbling "
                "hail and debris read near zero. Separates rain from hail and debris, "
                "and doubles as a calibration check in light rain.");
        case ProductKind::CorrelationCoefficient:
            return QStringLiteral(
                "How uniform the targets in a gate are, 0 to 1. Below about 0.9 means "
                "a mix: debris, melting hail, clutter, or biology. Low values inside "
                "high reflectivity are the classic debris-ball signature.");
        case ProductKind::DifferentialPhase:
            return QStringLiteral(
                "Accumulated phase shift along the beam. Only the downrange gradient "
                "matters: a steep rise tracks heavy rain. Absolute values carry no "
                "direct meaning.");
        case ProductKind::EchoTop:
            return QStringLiteral(
                "Highest altitude of the 18 dBZ echo: updraft strength at a glance. "
                "Above about 35 kft means a vigorous updraft. Derived from the volume, "
                "not measured directly.");
        case ProductKind::VerticallyIntegratedLiquid:
            return QStringLiteral(
                "Radar-estimated liquid in the column. High values flag hail and "
                "downburst potential, but hail contaminates the estimate (capped at "
                "56 dBZ). Derived from the volume, not measured directly.");
        case ProductKind::CompositeReflectivity:
            return QStringLiteral(
                "Strongest reflectivity found at any tilt over each point: storm "
                "structure and hail cores at a glance. Reads hotter than any "
                "single tilt by construction. Derived from the volume, not "
                "measured directly.");
        case ProductKind::Cappi:
            return QStringLiteral(
                "Reflectivity interpolated to one constant altitude (MSL, set "
                "below): compares storms without tilt geometry getting in the "
                "way. Below the lowest beam it shows the lowest tilt; above "
                "the scan top there is no data. Derived, not measured directly.");
        case ProductKind::SpecificDifferentialPhase:
            return QStringLiteral(
                "Specific differential phase: the downrange gradient of differential "
                "phase, in degrees per kilometre. Because it is a rate, it isolates rain "
                "water content from phase that is merely accumulated: 0.1-0.5 deg/km is "
                "drizzle to light rain, 1-3 moderate, 3-7 heavy rain, and negative values "
                "appear in hail and near the melting layer. It is a measured moment in "
                "OPERA ODIM volumes (KDP/UKDP); US NEXRAD Message 31 does not carry it, "
                "so the chip stays grey on US sites.");
    }
    return {};
}

// Chip hover text: full name plus the explainer. Chips show only the
// standard operational abbreviation (REF, VEL, ZDR, ...), which is what
// every operator already reads on a NWS display and which fits a
// two-column grid — so the tooltip is where the product gets explained.
inline QString productChipTooltip(const ProductKind kind) {
    const auto& descriptor = productDescriptor(kind);
    const QString head = QStringLiteral("%1 (%2) — %3")
                             .arg(QString::fromUtf8(descriptor.label.data()),
                                  QString::fromUtf8(descriptor.unit.data()),
                                  QString::fromUtf8(descriptor.shortName.data()));
    auto text = head + QStringLiteral("\n") + productExplainer(kind);
    if (kind == ProductKind::Cappi)
        text += QStringLiteral("\nAltitude selector appears below when CAPPI is active.");
    if (kind == ProductKind::CompositeReflectivity)
        text += QStringLiteral("\nColumn maximum over all tilts; reads hotter than any single tilt.");
    return wrapTooltipText(text);
}

// Reflectivity ramp swatch for the palette selector. Plain QWidget (no
// signals), so no Q_OBJECT/moc is needed: MainWindow drives it via
// setPalette() on combo change, custom import, and settings restore.
class PalettePreview : public QWidget {
public:
    explicit PalettePreview(QWidget* parent = nullptr)
        : QWidget(parent) {
        setFixedHeight(14);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setToolTip(QStringLiteral("Reflectivity ramp for the selected palette"));
        setAccessibleName(QStringLiteral("Palette preview"));
    }
    void setPalette(const RadarMapCanvas::PaletteKind kind,
                    QVector<RadarMapCanvas::PaletteStop> stops) {
        kind_ = kind;
        stops_ = std::move(stops);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        const auto& descriptor = productDescriptor(ProductKind::Reflectivity);
        const int w = width();
        for (int x = 0; x < w; ++x) {
            const double t = w <= 1 ? 0.0 : static_cast<double>(x) / (w - 1);
            const double value = descriptor.minimum + t * (descriptor.maximum - descriptor.minimum);
            painter.setPen(RadarMapCanvas::colorForValue(ProductKind::Reflectivity, value, kind_,
                                                         100, stops_));
            painter.drawLine(x, 0, x, height());
        }
        painter.setPen(QColor(0, 0, 0, 90));
        painter.drawRect(0, 0, w - 1, height() - 1);
    }

private:
    RadarMapCanvas::PaletteKind kind_ = RadarMapCanvas::PaletteKind::Capped;
    QVector<RadarMapCanvas::PaletteStop> stops_;
};


// Rainfall readout wording shared by the label block and the details dialog.

// "15 min" for a rainfall window readout. Sub-minute spans say "<1 min"
// instead of rounding down to a zero that would look like no coverage.
inline QString rainfallMinutesText(const double seconds) {
    if (!(seconds > 0.0)) return QStringLiteral("0 min");
    if (seconds < 60.0) return QStringLiteral("<1 min");
    return QStringLiteral("%1 min").arg(qRound(seconds / 60.0));
}

// Share of rain-bearing gates a flag touched: gates that carry depth plus the
// gates the guard excluded (which would otherwise have carried depth). Zero
// safe and capped at 100 — a flag on a gate with no depth is still counted.
inline QString rainfallFlagShareText(const std::size_t flagged, const RainfallSummary& summary) {
    const auto bearing = summary.depthGateCount + summary.clutterSuspectGateCount +
                         summary.nonMeteorologicalGateCount;
    if (bearing == 0) return QStringLiteral("—");
    const auto percent = std::min<std::size_t>(100, (flagged * 100 + bearing / 2) / bearing);
    return QStringLiteral("%1%").arg(percent);
}


} // namespace cappedweather
