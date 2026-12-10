#include "app/main_window.hpp"

#include "app/nexrad_source.hpp"
#include "app/opera_source.hpp"
#include "app/glm_source.hpp"
#include "app/http_client.hpp"
#include "app/radar_map_canvas.hpp"
#include "app/radar_list_model.hpp"
#include "app/scan_age.hpp"
#include "app/session_store.hpp"
#include "app/session_prefetch.hpp"
#include "app/weather_overlay_source.hpp"
#include "app/spc_convective.hpp"
#include "app/nhc_cyclone.hpp"
#include "app/wpc_ero.hpp"
#include "app/hms_smoke.hpp"
#include "app/dat_paths.hpp"
#include "app/hrrr_source.hpp"
#include "app/goes_source.hpp"
#include "app/mosaic_source.hpp"
#include "app/palette_import.hpp"
#include "app/update_check.hpp"
#include "app/sounding_source.hpp"
#include "app/hodograph_widget.hpp"
#include "app/metar_source.hpp"
#include "app/placefile_source.hpp"
#include "app/archive_source.hpp"
#include "core/derived_products.hpp"
#include "core/vad.hpp"
#include "core/bright_band.hpp"
#include "core/bunkers.hpp"
#include "core/srh.hpp"
#include "app/case_pack.hpp"
#include "app/offline_pack.hpp"
#include "app/cross_section_widget.hpp"
#include "app/command_palette.hpp"
#include "app/timeline_strip.hpp"
#include "core/volume_spill.hpp"
#include "app/gif_writer.hpp"
#include "app/shortcut_help_dialog.hpp"
#include "core/level2_decoder.hpp"
#include "core/glm_l2_reader.hpp"
#include "core/product.hpp"

#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QCompleter>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QEventLoop>
#include <QFont>
#include <QFrame>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QHBoxLayout>
#include <QListWidget>
#include <QTabWidget>
#include <QFormLayout>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPalette>
#include <QPainter>
#include <QPixmap>
#include <QProgressBar>
#include <QProgressDialog>
#include <QTemporaryDir>
#include <QProcess>
#include <QBuffer>
#include <QResizeEvent>
#include <QPushButton>
#include <QPointer>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QScreen>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStandardPaths>
#if defined(CAPPEDWEATHER_HAS_MULTIMEDIA)
#include <QMediaCaptureSession>
#include <QMediaRecorder>
#include <QWindowCapture>
#endif
#include <QSlider>
#include <QStandardItemModel>
#include <QSpinBox>
#include <QStatusBar>
#include <QThread>
#include <QThreadPool>
#include <QTableWidget>
#include <QTabBar>
#include <QHeaderView>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QTextStream>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QtMath>

#include <cstddef>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <iterator>
#include <span>
#include <optional>
#include <vector>


#include "app/main_window_internal.hpp"

namespace cappedweather {

void MainWindow::showFrame(const int index) {
    const auto session = activeSession();
    if (!session || index < 0 || index >= static_cast<int>(session->history.size())) return;
    session->frameIndex = index;
    const QSignalBlocker blocker(frameSlider_);
    frameSlider_->setValue(session->frameIndex);
    const auto& frame = session->history.at(static_cast<std::size_t>(session->frameIndex));
    for (auto* panel : maps_) {
        const auto panelSession = sessionFor(panel->radarId(), false);
        if (!panelSession || panelSession->history.empty()) continue;
        auto selected = panelSession->frameIndex >= 0 ? panelSession->frameIndex
                                                       : static_cast<int>(panelSession->history.size()) - 1;
        if (panel != map_) {
            qint64 bestDifference = std::numeric_limits<qint64>::max();
            for (int candidate = 0; candidate < static_cast<int>(panelSession->history.size()); ++candidate) {
                const auto difference = std::abs(panelSession->history.at(static_cast<std::size_t>(candidate))
                                                     .dataTime.secsTo(frame.dataTime));
                if (difference < bestDifference) {
                    bestDifference = difference;
                    selected = candidate;
                }
            }
        }
        panelSession->frameIndex = selected;
        const auto& panelFrame = panelSession->history.at(static_cast<std::size_t>(selected));
        // Only a resident frame paints. A spilled frame keeps the panel's
        // current pixels while the async spill prefetcher faults it in; the
        // GUI thread never reads a volume from disk inside playback.
        const auto panelChunk = panelFrame.chunk;
        if (!panelChunk) {
            prefetchSessionSpills(panelSession);
            continue;
        }
        // Per-panel availability: in mixed US+EU layouts each panel has its own
        // radar, so a product valid on one panel (e.g. ZDR on NEXRAD) can be
        // missing on another (OPERA single-pol). Fall back per panel instead of
        // leaving it blank; the global chips stay active-panel-scoped.
        const auto panelHas = [&panelChunk](ProductKind kind) {
            return std::any_of(panelChunk->rays.cbegin(), panelChunk->rays.cend(),
                               [kind](const DecodedRay& ray) { return ray.has(kind); });
        };
        if (!panelHas(panel->product())) {
            ProductKind fallback = ProductKind::Reflectivity;
            if (!panelHas(fallback)) {
                bool found = false;
                for (const auto& descriptor : productDescriptors()) {
                    if (panelHas(descriptor.kind)) {
                        fallback = descriptor.kind;
                        found = true;
                        break;
                    }
                }
                if (!found) fallback = panel->product();  // empty volume: keep, don't churn
            }
            if (fallback != panel->product()) {
                panel->setProduct(fallback);
                if (panel == map_ && productCombo_) {
                    const QSignalBlocker comboBlocker(productCombo_);
                    const auto comboIndex = productCombo_->findData(static_cast<int>(fallback));
                    if (comboIndex >= 0) productCombo_->setCurrentIndex(comboIndex);
                }
            }
        }
        panel->setDecodedChunk(panelChunk, panelFrame.dataTime);
        panel->setVolumeQuality(std::max(0, panelFrame.chunkCount - panelFrame.failedChunks),
                                panelFrame.chunkCount, panelFrame.failedChunks,
                                panelChunk->rejectedMessages, panelChunk->rejectedBlocks);
    }
    // Lazy CAPPI refresh: spilled frames faulted back in may carry a field
    // derived at a previous altitude. Re-derive in the background instead
    // of showing a silently wrong height; the swap refreshes the display.
    for (auto* panel : maps_) {
        const auto panelSession = sessionFor(panel->radarId(), false);
        if (!panelSession || panelSession->frameIndex < 0 ||
            panelSession->frameIndex >= static_cast<int>(panelSession->history.size()))
            continue;
        const auto& shown = panelSession->history.at(static_cast<std::size_t>(panelSession->frameIndex));
        if (!shown.chunk) continue;
        const bool hasCappi = std::any_of(
            shown.chunk->rays.cbegin(), shown.chunk->rays.cend(),
            [](const DecodedRay& ray) { return ray.has(ProductKind::Cappi); });
        if (!hasCappi) continue;
        if (!std::isnan(shown.cappiHeightM) && shown.cappiHeightM == cappiHeightM_) continue;
        double radarElevationMeters = 0.0;
        if (model_) {
            const auto radarRow = model_->rowForRadar(panel->radarId());
            if (radarRow >= 0) radarElevationMeters = model_->siteAt(radarRow).antennaElevationMeters;
        }
        launchFrameRederive(panel->radarId(), shown.volumeId, shown.chunk, radarElevationMeters,
                             cappiHeightM_);
    }
    updateProductAvailability();
    rebuildTiltCombo();
    const auto isLatest = session->frameIndex == static_cast<int>(session->history.size()) - 1;
    // SCAN age block (replaces the LIVE dot): snapshot the shown volume so
    // the 30 s health tick can recount the age without disk I/O. The VCP token
    // comes from the pattern the decoder parsed out of RVOL blocks; a volume
    // without a vouchable pattern leaves it 0 and renders no token. The age
    // counts whole minutes from the honest UTC scan time.
    // Count from the resident chunk when there is one; a spilled frame still
    // carries its scan time and metadata, so never fault it just for the age
    // block during animation.
    scanAgeState_ = ScanAgeState::fromFrame(frame, frame.chunk.get());
    refreshScanAgeLabel();
    frameSlider_->setToolTip(QStringLiteral("Frame %1 of %2\n%3\n%4\n%5")
                                 .arg(session->frameIndex + 1).arg(session->history.size())
                                 .arg(frame.dataTime.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss t")))
                                 .arg(frame.failedChunks == 0 ? QStringLiteral("Complete volume")
                                                              : QStringLiteral("Partial: %1 chunks unavailable")
                                                                    .arg(frame.failedChunks))
                                 .arg(session->followLatest && isLatest
                                          ? QStringLiteral("Following the newest volume (L)")
                                          : QStringLiteral("Not following — press L for the newest volume")));
    {
        const QSignalBlocker followBlocker(followLatestButton_);
        followLatestButton_->setChecked(session->followLatest && isLatest);
    }
    updatePlaybackControls();
    refreshLayerBadges();
    updatePanelAttribution();
    refreshCrossSection();
    // The scan pop-out re-runs processVelocity + VAD over the whole volume.
    // While animation is running it would repeat that work every tick, and a
    // hidden dialog has no consumer for it.
    if (scanDialog_ && scanDialog_->isVisible() && !animationTimer_->isActive())
        refreshScanDialog();
    scheduleRainfallEstimate();
    scheduleSpillPrefetch();
}

void MainWindow::updateProductAvailability() {
    auto* itemModel = qobject_cast<QStandardItemModel*>(productCombo_->model());
    if (!itemModel) return;
    const auto session = activeSession();
    const auto hasFrame = session && session->frameIndex >= 0 &&
                          session->frameIndex < static_cast<int>(session->history.size());
    // Availability comes from the frame's cached product mask, computed when the
    // volume was installed. It used to call frameChunk(), which synchronously
    // faults a spilled volume back from disk and then spills another frame to
    // make room — once per animated frame, so playback thrashed the disk just to
    // decide which chips to enable. The mask is derived from the same decoded
    // rays and survives spilling, so it answers the same question with no I/O.
    std::uint16_t mask = 0;
    bool known = false;
    if (hasFrame) {
        auto& frame = session->history[static_cast<std::size_t>(session->frameIndex)];
        if (!frame.productsKnown) {
            // Frame installed before the mask existed, or installed empty: derive
            // it once from a chunk that is already resident. Never fault from disk
            // here — an unknown mask keeps every product enabled, which is the
            // pre-existing behaviour for a frame we cannot inspect.
            if (const auto& chunk = frame.chunk) {
                frame.availableProducts = availableProductMask(*chunk);
                frame.productsKnown = true;
            }
        }
        mask = frame.availableProducts;
        known = frame.productsKnown;
    }
    int firstAvailable = -1;
    for (int row = 0; row < productCombo_->count(); ++row) {
        const auto product = static_cast<ProductKind>(productCombo_->itemData(row).toInt());
        const auto available = !known || (mask & (1U << static_cast<unsigned>(product))) != 0;
        if (auto* item = itemModel->item(row)) item->setEnabled(available);
        if (available && firstAvailable < 0) firstAvailable = row;
    }
    if (hasFrame && firstAvailable >= 0) {
        const auto currentItem = itemModel->item(productCombo_->currentIndex());
        if (!currentItem || !currentItem->isEnabled()) productCombo_->setCurrentIndex(firstAvailable);
    }
    // The chips are the primary product UI (two-column grid); they mirror the
    // combo model but only refresh on currentIndexChanged. Without this,
    // switching to a volume with different moment coverage leaves the chips
    // stale when the index itself doesn't change (e.g. stays on REF): OPERA
    // ODIM carries KDP/UKDP, a NEXRAD Message 31 volume has no KDP source, so
    // only that chip must grey out across the switch.
    syncProductChips();
}

void MainWindow::advanceFrame() {
    const auto session = activeSession();
    if (!session || session->history.size() < 2) {
        stopAnimation();
        return;
    }
    session->followLatest = false;
    showFrame((session->frameIndex + 1) % static_cast<int>(session->history.size()));
}

void MainWindow::updatePlaybackControls() {
    const auto session = activeSession();
    const auto hasFrames = session && !session->history.empty();
    const auto canAnimate = session && session->history.size() > 1;
    frameSlider_->setRange(0, session ? std::max(0, static_cast<int>(session->history.size()) - 1) : 0);
    previousButton_->setEnabled(hasFrames && session->frameIndex > 0);
    nextButton_->setEnabled(hasFrames && session->frameIndex + 1 < static_cast<int>(session->history.size()));
    playButton_->setEnabled(hasFrames);
    frameSlider_->setEnabled(hasFrames);
    speedCombo_->setEnabled(canAnimate);
    followLatestButton_->setEnabled(hasFrames);
    if (!hasFrames) {
        frameLabel_->setText(cappedweather::scanAgeEmptyStateText());
        frameLabel_->setStyleSheet(QString{});
        frameLabel_->setToolTip(cappedweather::scanAgeEmptyStateTooltip());
        scanAgeState_ = {};
    } else if (!canAnimate && session && !session->historyRequested) {
        frameSlider_->setToolTip(QStringLiteral("Click to load historical volumes"));
    }
    refreshTimelineStrip();
}

void MainWindow::stopAnimation() {
    animationTimer_->stop();
    if (scanDialog_ && scanDialog_->isVisible()) refreshScanDialog();
    if (playButton_->isChecked()) playButton_->setChecked(false);
    playButton_->setText(QStringLiteral("Play"));
}

// TODO: future extraction point — move QSettings persistence here into a
// SessionStore (load/save session, bookmarks, UI state) without moving code yet.
void MainWindow::restoreSettings() {
    QSettings settings;
    maximumHistoryFrames_ = std::clamp(settings.value(QStringLiteral("timeline/maximumFrames"), 12).toInt(),
                                       2, 32);
    historyVolumeCount_ = std::clamp(settings.value(QStringLiteral("timeline/historyVolumes"), 8).toInt(),
                                    2, 16);
    chaseMode_ = settings.value(QStringLiteral("chase/enabled"), false).toBool();
    chaseLatitude_ = std::clamp(settings.value(QStringLiteral("chase/latitude"), 35.0).toDouble(), -90.0, 90.0);
    chaseLongitude_ = std::clamp(settings.value(QStringLiteral("chase/longitude"), -97.0).toDouble(), -180.0, 180.0);
    synchronizePanels_ = settings.value(QStringLiteral("panels/synchronizeNavigation"), true).toBool();
    theme_ = appThemeFromInt(settings.value(QStringLiteral("ui/theme"), 1).toInt());
    applyTheme(theme_);
    applyFontScale(settings.value(QStringLiteral("ui/fontScale"), 1.0).toDouble());
    if (alertCenter_) {
        AlertConfig alertConfig = alertCenter_->config();
        alertConfig.enabled = settings.value(QStringLiteral("alerts/enabled"), alertConfig.enabled).toBool();
        alertConfig.soundEnabled = settings.value(QStringLiteral("alerts/sound"), alertConfig.soundEnabled).toBool();
        alertConfig.systemNotificationEnabled = settings.value(QStringLiteral("alerts/notification"), alertConfig.systemNotificationEnabled).toBool();
        alertConfig.geographicFilterEnabled = settings.value(QStringLiteral("alerts/geoFilter"), alertConfig.geographicFilterEnabled).toBool();
        alertConfig.geographicFilterRadiusKm = std::clamp(
            settings.value(QStringLiteral("alerts/geoRadiusKm"), alertConfig.geographicFilterRadiusKm).toDouble(),
            10.0, 1500.0);
        alertConfig.eventFilterEnabled = settings.value(QStringLiteral("alerts/eventFilterEnabled"), alertConfig.eventFilterEnabled).toBool();
        alertConfig.eventFilter = settings.value(QStringLiteral("alerts/eventFilter"), alertConfig.eventFilter).toStringList();
        alertConfig.lightningSigmaThreshold = std::clamp(
            settings.value(QStringLiteral("alerts/lightningSigma"), alertConfig.lightningSigmaThreshold).toDouble(),
            1.0, 10.0);
        alertConfig.repeatSuppressionMinutes = std::clamp(
            settings.value(QStringLiteral("alerts/repeatSuppressionMinutes"), alertConfig.repeatSuppressionMinutes).toInt(),
            1, 240);
        alertConfig.minSeverity = std::clamp(
            settings.value(QStringLiteral("alerts/minSeverity"), alertConfig.minSeverity).toInt(),
            0, 3);
        alertConfig.circulationAlertsEnabled =
            settings.value(QStringLiteral("alerts/circulations"), alertConfig.circulationAlertsEnabled)
                .toBool();
        alertConfig.maxWarningAgeMinutes = std::clamp(
            settings.value(QStringLiteral("alerts/maxWarningAgeMinutes"),
                           alertConfig.maxWarningAgeMinutes)
                .toInt(),
            0, 1440);
        alertConfig.customSoundPath = settings.value(QStringLiteral("alerts/customSoundPath"), alertConfig.customSoundPath).toString();
        alertCenter_->setConfig(alertConfig);
        alertCenter_->setChaseMode(chaseMode_, chaseLatitude_, chaseLongitude_);
        // The sidebar owns geo filtering now: seed its widgets from the
        // stored alert config so a previous dialog setting carries over.
        {
            const QSignalBlocker geoBlocker(proximityFilterCheck_);
            const QSignalBlocker radiusBlocker(proximityFilterRadius_);
            proximityFilterCheck_->setChecked(alertConfig.geographicFilterEnabled);
            proximityFilterRadius_->setValue(alertConfig.geographicFilterRadiusKm);
            proximityFilterRadius_->setEnabled(alertConfig.geographicFilterEnabled);
        }
    }
    for (int panel = 0; panel < maps_.size(); ++panel) {
        const auto defaultProduct = static_cast<int>(maps_.at(panel)->product());
        const auto product = std::clamp(settings.value(QStringLiteral("panels/product%1").arg(panel),
                                                        defaultProduct).toInt(), 0,
                                  static_cast<int>(kProductCount) - 1);
        maps_.at(panel)->setProduct(static_cast<ProductKind>(product));
        const auto savedTilt = settings.value(QStringLiteral("panels/tilt%1").arg(panel), -1).toInt();
        maps_.at(panel)->setElevationFilter(savedTilt > 0 ? std::optional<int>(savedTilt) : std::nullopt);
        maps_.at(panel)->setVelocityProcessing({
            static_cast<VelocityProcessingMode>(std::clamp(
                settings.value(QStringLiteral("panels/velocityMode%1").arg(panel), 0).toInt(), 0, 2)),
            std::clamp(settings.value(QStringLiteral("panels/nyquist%1").arg(panel), 25.0).toDouble(), 1.0, 80.0),
            std::clamp(settings.value(QStringLiteral("panels/stormDirection%1").arg(panel), 0.0).toDouble(), 0.0, 359.9),
            std::clamp(settings.value(QStringLiteral("panels/stormSpeed%1").arg(panel), 0.0).toDouble(), 0.0, 80.0),
        });
    }
    const auto sharedRadar = settings.value(
        QStringLiteral("lastRadar"), settings.value(QStringLiteral("panels/radar0"))).toString();
    for (auto& panelRadarId : panelRadarIds_) panelRadarId = sharedRadar;

    QVector<RadarMapCanvas::PaletteStop> customStops;
    for (const auto& encoded : settings.value(QStringLiteral("view/customPalette")).toStringList()) {
        const auto fields = encoded.split(QLatin1Char(','));
        bool ok = false;
        const auto value = fields.value(0).toDouble(&ok);
        const QColor color(fields.value(1));
        if (ok && color.isValid()) customStops.push_back({value, color});
    }
    for (auto* panel : maps_) panel->setCustomPalette(customStops);
    productCombo_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("view/product"), 0).toInt(),
                                              0, productCombo_->count() - 1));
    // The relation is a view setting like the product: a user who picked R(KDP)
    // must not find Z-R silently back after a restart. An absent or unknown key
    // reads as Z-R rather than as whichever relation the number happens to hit.
    if (rainfallRelationCombo_) {
        const auto storedRelation =
            settings.value(QStringLiteral("rainfall/relation"), 0).toInt();
        auto storedIndex = rainfallRelationCombo_->findData(storedRelation);
        if (storedIndex < 0) storedIndex = 0;
        rainfallRelation_ = static_cast<RainfallRelation>(
            rainfallRelationCombo_->itemData(storedIndex).toInt());
        const QSignalBlocker blocker(rainfallRelationCombo_);
        rainfallRelationCombo_->setCurrentIndex(storedIndex);
    }
    // Snap a foreign height (older builds, hand edits) to the nearest preset.
    {
        const double saved = settings.value(QStringLiteral("view/cappiHeightM"), 3000.0).toDouble();
        double best = 3000.0;
        double bestDistance = std::abs(saved - best);
        for (const double preset : {2000.0, 3000.0, 4000.0, 5000.0, 7000.0}) {
            const double distance = std::abs(preset - saved);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = preset;
            }
        }
        cappiHeightM_ = best;
    }
    paletteCombo_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("view/palette"), 1).toInt(),
                                              0, paletteCombo_->count() - 1));
    refreshPalettePreview();
    radarOpacitySlider_->setValue(std::clamp(settings.value(QStringLiteral("view/radarOpacity"), 80).toInt(),
                                             radarOpacitySlider_->minimum(), radarOpacitySlider_->maximum()));
    warningOpacitySlider_->setValue(std::clamp(settings.value(QStringLiteral("view/warningOpacity"), 90).toInt(),
                                               warningOpacitySlider_->minimum(),
                                               warningOpacitySlider_->maximum()));
    warningsOnTopCheck_->setChecked(settings.value(QStringLiteral("view/warningsOnTop"), true).toBool());
    for (auto* panel : maps_) {
        panel->setWarningOpacity(warningOpacitySlider_->value());
        panel->setWarningsOnTop(warningsOnTopCheck_->isChecked());
    }
    warningFilterCombo_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("overlays/warningFilter"), 0).toInt(),
                                                    0, warningFilterCombo_->count() - 1));
    warningsCheck_->setChecked(settings.value(QStringLiteral("overlays/warnings"), true).toBool());
    reportsCheck_->setChecked(settings.value(QStringLiteral("overlays/reports"), true).toBool());
    tornadoCheck_->setChecked(settings.value(QStringLiteral("overlays/tornado"), true).toBool());
    hailCheck_->setChecked(settings.value(QStringLiteral("overlays/hail"), true).toBool());
    windCheck_->setChecked(settings.value(QStringLiteral("overlays/wind"), true).toBool());
    belowThresholdCheck_->setChecked(settings.value(QStringLiteral("view/belowThreshold"), false).toBool());
    trailCheck_->setChecked(settings.value(QStringLiteral("overlays/trail"), true).toBool());
    smoothingCheck_->setChecked(settings.value(QStringLiteral("view/smoothing"), false).toBool());
    shearCheck_->setChecked(settings.value(QStringLiteral("overlays/shear"), true).toBool());
    tvsCheck_->setChecked(settings.value(QStringLiteral("overlays/tvs"), true).toBool());
    hailCoreCheck_->setChecked(settings.value(QStringLiteral("overlays/hailCores"), true).toBool());
    zdrColumnCheck_->setChecked(settings.value(QStringLiteral("overlays/zdrColumns"), true).toBool());
    tbssCheck_->setChecked(settings.value(QStringLiteral("overlays/tbss"), true).toBool());
    tdsCheck_->setChecked(settings.value(QStringLiteral("overlays/tds"), true).toBool());
    for (auto* panel : maps_) {
        panel->setStormTrailVisible(trailCheck_->isChecked());
        panel->setDisplaySmoothing(smoothingCheck_->isChecked());
        panel->setShearVisible(shearCheck_->isChecked());
        panel->setTvsVisible(tvsCheck_->isChecked());
        panel->setHailVisible(hailCoreCheck_->isChecked());
        panel->setZdrVisible(zdrColumnCheck_->isChecked());
        panel->setTbssVisible(tbssCheck_->isChecked());
        panel->setTdsVisible(tdsCheck_->isChecked());
        panel->setSpcOutlookVisible(spcOutlookCheck_->isChecked());
        panel->setSpcFireVisible(spcFireCheck_->isChecked());
        panel->setNhcVisible(nhcCheck_->isChecked());
        panel->setWpcVisible(wpcCheck_->isChecked());
        panel->setHmsVisible(hmsCheck_->isChecked());
        panel->setDatVisible(datCheck_->isChecked());
        panel->setHrrrVisible(hrrrCheck_->isChecked());
        panel->setGoesVisible(goesCheck_->isChecked());
        panel->setMosaicVisible(mosaicCheck_->isChecked());
        panel->setMcdVisible(mcdCheck_->isChecked());
        panel->setMetarVisible(metarCheck_->isChecked());
    }
    if (lightningCheck_->isEnabled())
        lightningCheck_->setChecked(settings.value(QStringLiteral("overlays/lightning"), true).toBool());
    if (lightningFusionCheck_->isEnabled())
        lightningFusionCheck_->setChecked(settings.value(QStringLiteral("overlays/lightningFusion"), true).toBool());
    placefilesCheck_->setChecked(settings.value(QStringLiteral("overlays/placefiles"), true).toBool());
    spcOutlookCheck_->setChecked(settings.value(QStringLiteral("overlays/spcOutlook"), true).toBool());
    spcFireCheck_->setChecked(settings.value(QStringLiteral("overlays/spcFire"), true).toBool());
    nhcCheck_->setChecked(settings.value(QStringLiteral("overlays/nhc"), true).toBool());
    wpcCheck_->setChecked(settings.value(QStringLiteral("overlays/wpcEro"), false).toBool());
    hmsCheck_->setChecked(settings.value(QStringLiteral("overlays/hmsSmoke"), true).toBool());
    datCheck_->setChecked(settings.value(QStringLiteral("overlays/datPaths"), true).toBool());
    hrrrCheck_->setChecked(settings.value(QStringLiteral("overlays/hrrr"), false).toBool());
    {
        // Lead hours persist; unknown stored values fall back to analysis.
        const int lead = settings.value(QStringLiteral("overlays/hrrrLeadHours"), 0).toInt();
        const int leadIndex = hrrrLeadCombo_->findData(lead);
        hrrrLeadCombo_->setCurrentIndex(std::max(0, leadIndex));
        if (hrrrSource_) hrrrSource_->setLeadHours(hrrrLeadCombo_->currentData().toInt());
    }
    goesCheck_->setChecked(settings.value(QStringLiteral("overlays/goes"), false).toBool());
    mosaicCheck_->setChecked(settings.value(QStringLiteral("overlays/mosaic"), false).toBool());
    {
        const int channel = settings.value(QStringLiteral("overlays/goesChannel"), 13).toInt();
        const int index = goesChannelCombo_->findData(goesChannelSupported(channel) ? channel : 13);
        goesChannelCombo_->setCurrentIndex(std::max(0, index));
        if (goesSource_) goesSource_->setChannel(goesChannelCombo_->currentData().toInt());
    }
    mcdCheck_->setChecked(settings.value(QStringLiteral("overlays/mcd"), true).toBool());
    metarCheck_->setChecked(settings.value(QStringLiteral("overlays/metar"), true).toBool());
    // Map legacy 3-item speed index (0=1x, 1=2x, 2=4x) onto the new 6-item
    // speed combo. After the P1 round 2 expansion, 1x is at index 1, 2x at 2,
    // 4x at 3, and we added 0.5x, 8x, 16x at 0, 4, 5.
    const auto rawSpeed = settings.value(QStringLiteral("timeline/speed"), 2).toInt();
    int migratedSpeed = rawSpeed;
    if (rawSpeed >= 0 && rawSpeed <= 2) migratedSpeed = rawSpeed + 1;
    speedCombo_->setCurrentIndex(std::clamp(migratedSpeed, 0, speedCombo_->count() - 1));
    panelLayoutCombo_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("panels/layout"), 0).toInt(),
                                                  0, panelLayoutCombo_->count() - 1));
    scopeCombo_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("ui/layerScope"), 0).toInt(),
                                            0, scopeCombo_->count() - 1));
    if (sidebarTabs_)
        sidebarTabs_->setCurrentIndex(std::clamp(settings.value(QStringLiteral("ui/sidebarTab"), 0).toInt(),
                                                 0, sidebarTabs_->count() - 1));
    refreshAlertDockFromCenter();
    syncProductChips();
    rebuildTiltGrid();
    refreshScopeVisibility();
    activateMap(maps_.front());
}

void MainWindow::saveSettings() const {
    if (!settingsRestoreComplete_) return;
    QSettings settings;
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/dockState"), saveState(1));
    if (controlDock_ && controlDock_->isVisible())
        settings.setValue(QStringLiteral("window/controlDockWidth"), controlDock_->width());
    settings.setValue(QStringLiteral("view/product"), productCombo_->currentIndex());
    settings.setValue(QStringLiteral("rainfall/relation"), static_cast<int>(rainfallRelation_));
    settings.setValue(QStringLiteral("view/cappiHeightM"), cappiHeightM_);
    settings.setValue(QStringLiteral("view/palette"), paletteCombo_->currentIndex());
    QStringList customStops;
    for (const auto& stop : map_->customPalette())
        customStops.push_back(QStringLiteral("%1,%2").arg(stop.value, 0, 'g', 12).arg(stop.color.name(QColor::HexArgb)));
    settings.setValue(QStringLiteral("view/customPalette"), customStops);
    settings.setValue(QStringLiteral("view/radarOpacity"), radarOpacitySlider_->value());
    settings.setValue(QStringLiteral("view/warningOpacity"), warningOpacitySlider_->value());
    settings.setValue(QStringLiteral("view/warningsOnTop"), warningsOnTopCheck_->isChecked());
    settings.setValue(QStringLiteral("view/belowThreshold"), belowThresholdCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/trail"), trailCheck_->isChecked());
    settings.setValue(QStringLiteral("view/smoothing"), smoothingCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/shear"), shearCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/tvs"), tvsCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/hailCores"), hailCoreCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/zdrColumns"), zdrColumnCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/tbss"), tbssCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/tds"), tdsCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/warnings"), warningsCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/reports"), reportsCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/tornado"), tornadoCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/hail"), hailCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/wind"), windCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/warningFilter"), warningFilterCombo_->currentIndex());
    settings.setValue(QStringLiteral("overlays/lightning"), lightningCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/lightningFusion"), lightningFusionCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/placefiles"), placefilesCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/spcOutlook"), spcOutlookCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/spcFire"), spcFireCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/nhc"), nhcCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/wpcEro"), wpcCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/hmsSmoke"), hmsCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/datPaths"), datCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/hrrr"), hrrrCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/hrrrLeadHours"), hrrrLeadCombo_->currentData().toInt());
    settings.setValue(QStringLiteral("overlays/goes"), goesCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/mosaic"), mosaicCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/goesChannel"), goesChannelCombo_->currentData().toInt());
    settings.setValue(QStringLiteral("overlays/mcd"), mcdCheck_->isChecked());
    settings.setValue(QStringLiteral("overlays/metar"), metarCheck_->isChecked());
    settings.setValue(QStringLiteral("timeline/speed"), speedCombo_->currentIndex());
    settings.setValue(QStringLiteral("timeline/maximumFrames"), maximumHistoryFrames_);
    settings.setValue(QStringLiteral("timeline/historyVolumes"), historyVolumeCount_);
    settings.setValue(QStringLiteral("chase/enabled"), chaseMode_);
    settings.setValue(QStringLiteral("chase/latitude"), chaseLatitude_);
    settings.setValue(QStringLiteral("chase/longitude"), chaseLongitude_);
    settings.setValue(QStringLiteral("panels/layout"), panelLayoutCombo_->currentIndex());
        settings.setValue(QStringLiteral("panels/synchronizeNavigation"), synchronizePanels_);
        settings.setValue(QStringLiteral("ui/theme"), static_cast<int>(theme_));
        settings.setValue(QStringLiteral("ui/fontScale"), fontScale_);
    for (int panel = 0; panel < maps_.size(); ++panel) {
        settings.setValue(QStringLiteral("panels/product%1").arg(panel),
                          static_cast<int>(maps_.at(panel)->product()));
        settings.setValue(QStringLiteral("panels/tilt%1").arg(panel),
                          maps_.at(panel)->elevationFilter().value_or(-1));
        const auto velocity = maps_.at(panel)->velocityProcessing();
        settings.setValue(QStringLiteral("panels/velocityMode%1").arg(panel), static_cast<int>(velocity.mode));
        settings.setValue(QStringLiteral("panels/nyquist%1").arg(panel), velocity.nyquistVelocityMetersPerSecond);
        settings.setValue(QStringLiteral("panels/stormDirection%1").arg(panel), velocity.stormMotionDirectionDegrees);
        settings.setValue(QStringLiteral("panels/stormSpeed%1").arg(panel), velocity.stormMotionSpeedMetersPerSecond);
        settings.setValue(QStringLiteral("panels/radar%1").arg(panel), maps_.at(panel)->radarId());
    }
    if (alertCenter_) {
        const auto alertConfig = alertCenter_->config();
        settings.setValue(QStringLiteral("alerts/enabled"), alertConfig.enabled);
        settings.setValue(QStringLiteral("alerts/sound"), alertConfig.soundEnabled);
        settings.setValue(QStringLiteral("alerts/notification"), alertConfig.systemNotificationEnabled);
        settings.setValue(QStringLiteral("alerts/geoFilter"), alertConfig.geographicFilterEnabled);
        settings.setValue(QStringLiteral("alerts/geoRadiusKm"), alertConfig.geographicFilterRadiusKm);
        settings.setValue(QStringLiteral("alerts/eventFilterEnabled"), alertConfig.eventFilterEnabled);
        settings.setValue(QStringLiteral("alerts/eventFilter"), alertConfig.eventFilter);
        settings.setValue(QStringLiteral("alerts/lightningSigma"), alertConfig.lightningSigmaThreshold);
        settings.setValue(QStringLiteral("alerts/repeatSuppressionMinutes"), alertConfig.repeatSuppressionMinutes);
        settings.setValue(QStringLiteral("alerts/minSeverity"), alertConfig.minSeverity);
        settings.setValue(QStringLiteral("alerts/circulations"), alertConfig.circulationAlertsEnabled);
        settings.setValue(QStringLiteral("alerts/maxWarningAgeMinutes"), alertConfig.maxWarningAgeMinutes);
        settings.setValue(QStringLiteral("alerts/customSoundPath"), alertConfig.customSoundPath);
    }
}

} // namespace cappedweather
