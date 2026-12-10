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

void MainWindow::selectNearestChaseRadar() {
    if (!chaseMode_ || model_->rowCount() == 0) return;
    auto bestRow = -1;
    auto bestDistance = std::numeric_limits<double>::max();
    const auto latitudeRadians = qDegreesToRadians(chaseLatitude_);
    for (int row = 0; row < model_->rowCount(); ++row) {
        const auto& site = model_->siteAt(row);
        if (!site.latitude || !site.longitude) continue;
        const auto dLatitude = qDegreesToRadians(*site.latitude - chaseLatitude_);
        const auto dLongitude = qDegreesToRadians(*site.longitude - chaseLongitude_);
        const auto siteLatitude = qDegreesToRadians(*site.latitude);
        const auto a = std::sin(dLatitude / 2.0) * std::sin(dLatitude / 2.0) +
                       std::cos(latitudeRadians) * std::cos(siteLatitude) *
                           std::sin(dLongitude / 2.0) * std::sin(dLongitude / 2.0);
        const auto angularDistance = 2.0 * std::atan2(std::sqrt(a), std::sqrt(std::max(0.0, 1.0 - a)));
        if (angularDistance < bestDistance) {
            bestDistance = angularDistance;
            bestRow = row;
        }
    }
    if (bestRow >= 0) radarSelected(model_->index(bestRow, 0));
}

void MainWindow::repositionProductTabs() {
    if (!productTabBar_ || !mapGrid_ || !mapColumn_ || !mapGridHost_ || !mapHost_ ||
        maps_.size() < 4 || !map_) {
        return;
    }
    // 1x1 and temporary maximize keep the historic top-of-column bar, so the
    // single-panel layout is pixel-identical to before.
    if (panelMaximized_ || panelLayoutIndex_ == 0) {
        if (mapColumn_->indexOf(productTabBar_) < 0) {
            mapGrid_->removeWidget(productTabBar_);
            productTabBar_->setParent(mapHost_);
            mapColumn_->insertWidget(0, productTabBar_);
        } else if (mapColumn_->itemAt(0) == nullptr ||
                   mapColumn_->itemAt(0)->widget() != productTabBar_) {
            mapColumn_->removeWidget(productTabBar_);
            mapColumn_->insertWidget(0, productTabBar_);
        }
        productTabBar_->show();
        return;
    }
    // Multi-panel: the single bar lives in a zero-stretch tab row directly
    // above the active cell. Empty tab rows collapse, so inactive rows/cols
    // keep full height with no gap.
    const int active = std::clamp(panelIndex(map_), 0, 3);
    int tabRow = 0;
    int tabColumn = 0;
    if (panelLayoutIndex_ == 1) {
        tabRow = 0;
        tabColumn = std::min(active, 1);
    } else if (panelLayoutIndex_ == 2) {
        tabRow = (active == 0) ? 0 : 2;
        tabColumn = 0;
    } else {
        tabRow = (active < 2) ? 0 : 2;
        tabColumn = active % 2;
    }
    if (mapGrid_->indexOf(productTabBar_) < 0 ||
        productTabBar_->parentWidget() != mapGridHost_) {
        mapColumn_->removeWidget(productTabBar_);
        productTabBar_->setParent(mapGridHost_);
    } else {
        mapGrid_->removeWidget(productTabBar_);
    }
    mapGrid_->addWidget(productTabBar_, tabRow, tabColumn);
    productTabBar_->show();
}

void MainWindow::setPanelLayout(const int layoutIndex) {
    if (!mapGrid_ || maps_.size() < 4) return;
    if (panelMaximized_) {
        // A layout change exits temporary maximize; the preset combo owns truth.
        panelMaximized_ = false;
        if (maximizePanelButton_) {
            const QSignalBlocker blocker(maximizePanelButton_);
            maximizePanelButton_->setChecked(false);
        }
    }
    layoutBeforeMaximize_ = layoutIndex;
    panelLayoutIndex_ = layoutIndex;
    if (productTabBar_) mapGrid_->removeWidget(productTabBar_);
    for (auto* panel : maps_) {
        mapGrid_->removeWidget(panel);
        panel->hide();
    }
    const auto add = [this](const int panel, const int row, const int column,
                            const int rowSpan = 1, const int columnSpan = 1) {
        mapGrid_->addWidget(maps_.at(panel), row, column, rowSpan, columnSpan);
        maps_.at(panel)->show();
    };
    if (layoutIndex == 1) {
        // 1x2: fixed tab row 0, panels row 1. The bar moves columns with focus.
        add(0, 1, 0);
        add(1, 1, 1);
    } else if (layoutIndex == 2) {
        // 2x1: tab slots row 0 (panel 1) and row 2 (panel 2); panels fixed at
        // rows 1 and 3 so focus only moves the bar, never the canvases.
        add(0, 1, 0);
        add(1, 3, 0);
    } else if (layoutIndex == 3) {
        // 2x2: tab rows 0/2 over panel rows 1/3. Bar tracks active row+column.
        add(0, 1, 0);
        add(1, 1, 1);
        add(2, 3, 0);
        add(3, 3, 1);
    } else {
        add(0, 0, 0, 2, 2);
    }
    if (layoutIndex == 0) {
        mapGrid_->setRowStretch(0, 1);
        mapGrid_->setRowStretch(1, 1);
        mapGrid_->setColumnStretch(0, 1);
        mapGrid_->setColumnStretch(1, 0);
    } else if (layoutIndex == 1) {
        mapGrid_->setRowStretch(0, 0);
        mapGrid_->setRowStretch(1, 1);
        mapGrid_->setRowStretch(2, 0);
        mapGrid_->setRowStretch(3, 0);
        mapGrid_->setColumnStretch(0, 1);
        mapGrid_->setColumnStretch(1, 1);
    } else if (layoutIndex == 2) {
        mapGrid_->setRowStretch(0, 0);
        mapGrid_->setRowStretch(1, 1);
        mapGrid_->setRowStretch(2, 0);
        mapGrid_->setRowStretch(3, 1);
        mapGrid_->setColumnStretch(0, 1);
        mapGrid_->setColumnStretch(1, 0);
    } else {
        mapGrid_->setRowStretch(0, 0);
        mapGrid_->setRowStretch(1, 1);
        mapGrid_->setRowStretch(2, 0);
        mapGrid_->setRowStretch(3, 1);
        mapGrid_->setColumnStretch(0, 1);
        mapGrid_->setColumnStretch(1, 1);
    }
    repositionProductTabs();
    if (panelLayoutCombo_ && map_->isHidden()) activateMap(maps_.front());
    if (panelLayoutCombo_) saveSettings();
}

void MainWindow::togglePanelMaximized() {
    if (!mapGrid_ || maps_.isEmpty() || !map_) return;
    const auto activeIndex = std::max(0, panelIndex(map_));
    if (!panelMaximized_) {
        maximizedPanelIndex_ = activeIndex;
        if (panelLayoutCombo_) layoutBeforeMaximize_ = panelLayoutCombo_->currentIndex();
        panelMaximized_ = true;
        for (auto* panel : maps_) {
            mapGrid_->removeWidget(panel);
            panel->hide();
        }
        mapGrid_->addWidget(maps_.at(maximizedPanelIndex_), 0, 0, 2, 2);
        maps_.at(maximizedPanelIndex_)->show();
        mapGrid_->setRowStretch(0, 1);
        mapGrid_->setRowStretch(1, 1);
        mapGrid_->setColumnStretch(0, 1);
        mapGrid_->setColumnStretch(1, 0);
        // Maximized reads as 1x1: the bar returns to the top of the column.
        repositionProductTabs();
        statusBar()->showMessage(
            QStringLiteral("Panel %1 maximized — toggle off to restore %2")
                .arg(maximizedPanelIndex_ + 1)
                .arg(panelLayoutCombo_ ? panelLayoutCombo_->currentText() : QStringLiteral("layout")),
            4000);
    } else {
        panelMaximized_ = false;
        if (maximizePanelButton_) {
            const QSignalBlocker blocker(maximizePanelButton_);
            maximizePanelButton_->setChecked(false);
        }
        // Restore via the normal layout path (which also re-saves settings).
        const auto restore = layoutBeforeMaximize_;
        if (panelLayoutCombo_) {
            const QSignalBlocker blocker(panelLayoutCombo_);
            panelLayoutCombo_->setCurrentIndex(restore);
        }
        // Manually re-apply since we blocked the combo signal.
        panelMaximized_ = false; // setPanelLayout clears it again; keep consistent
        // Temporarily pretend we are not maximized so setPanelLayout takes the normal path.
        setPanelLayout(restore);
        if (maximizePanelButton_) {
            const QSignalBlocker blocker(maximizePanelButton_);
            maximizePanelButton_->setChecked(false);
        }
        activateMap(maps_.at(maximizedPanelIndex_));
    }
}

void MainWindow::updateOfflineBanner() {
    if (!offlineBanner_) return;
    const bool show = consecutiveFailures_ > 0;
    offlineBanner_->setVisible(show);
    if (show) {
        const auto* parent = offlineBanner_->parentWidget();
        if (parent) {
            const auto bannerWidth = std::min(520, parent->width() - 40);
            offlineBanner_->setGeometry(
                (parent->width() - bannerWidth) / 2, 10,
                bannerWidth, offlineBanner_->sizeHint().height() + 8);
            offlineBanner_->raise();
        }
        if (emptyStateHint_) emptyStateHint_->hide();
    }
}

void MainWindow::applyDataSaverPreset() {
    QSettings settings;
    settings.setValue(QStringLiteral("network/parallelChunks"), 2);
    settings.setValue(QStringLiteral("timeline/historyVolumes"), 4);
    settings.setValue(QStringLiteral("network/overlayRefreshSeconds"), 120);
    historyVolumeCount_ = 4;
    overlayRefreshTimer_->start(120 * 1000);
    statusBar()->showMessage(
        QStringLiteral("Data-saver on: 2 parallel chunks, 4-frame history, overlays every 2 min"), 6000);
}

void MainWindow::activateMap(RadarMapCanvas* map) {
    if (!map || map_ == map && map->property("activePanel").toBool()) return;
    // Preserve the outgoing tool state so switching panels doesn't silently
    // cancel a measure / cross-section gesture. The tool transfers to the new
    // active panel instead of vanishing.
    const bool hadMeasure = map_ && measureButton_ && measureButton_->isChecked();
    const bool hadCrossSection = map_ && crossSectionButton_ && crossSectionButton_->isChecked();
    if (map_) {
        map_->setMeasureMode(false);
        map_->setCrossSectionMode(false);
    }
    map_ = map;
    for (auto* panel : maps_) {
        panel->setActivePanel(panel == map_);
        panel->setProperty("activePanel", panel == map_);
        if (panel != map_) {
            panel->setMeasureMode(false);
            panel->setCrossSectionMode(false);
        }
    }
    if (hadMeasure) map_->setMeasureMode(true);
    if (hadCrossSection && !isDerivedProduct(map_->product())) map_->setCrossSectionMode(true);
    {
        const QSignalBlocker blocker(productCombo_);
        const auto index = productCombo_->findData(static_cast<int>(map_->product()));
        if (index >= 0) productCombo_->setCurrentIndex(index);
    }
    const auto velocity = map_->velocityProcessing();
    {
        const QSignalBlocker modeBlocker(velocityModeCombo_);
        const QSignalBlocker nyquistBlocker(nyquistSpin_);
        const QSignalBlocker directionBlocker(stormDirectionSpin_);
        const QSignalBlocker speedBlocker(stormSpeedSpin_);
        velocityModeCombo_->setCurrentIndex(static_cast<int>(velocity.mode));
        nyquistSpin_->setValue(velocity.nyquistVelocityMetersPerSecond);
        stormDirectionSpin_->setValue(velocity.stormMotionDirectionDegrees);
        stormSpeedSpin_->setValue(velocity.stormMotionSpeedMetersPerSecond);
    }
    const QSignalBlocker measureBlocker(measureButton_);
    const QSignalBlocker crossSectionBlocker(crossSectionButton_);
    measureButton_->setChecked(hadMeasure);
    crossSectionButton_->setChecked(hadCrossSection && !isDerivedProduct(map_->product()));
    updateCrossSectionAvailability();
    selectedRadarId_ = map_->radarId();
    rebuildStationPicker();
    updateStationSummary();
    updateProductAvailability();
    rebuildTiltCombo();
    updateVelocityControls();
    refreshCappiBox();
    updatePlaybackControls();
    const auto session = activeSession();
    if (session && !session->history.empty()) {
        if (session->frameIndex < 0) session->frameIndex = static_cast<int>(session->history.size()) - 1;
        showFrame(session->frameIndex);
    }
    refreshActivePanelOverlayUi();
    // Focus-follow: the tab bar moves directly above the newly active cell.
    // Tab/combo edits still target map_ only, and digit-key shortcuts share
    // the combo setter path, so they stay global to the active panel.
    repositionProductTabs();
}

void MainWindow::refreshActivePanelOverlayUi() {
    if (!activePanelWarnings_) return; // not yet built
    const auto index = map_ ? panelIndex(map_) : -1;
    if (index < 0) {
        activePanelOverlayLabel_->setText(QStringLiteral("(no active panel)"));
        for (auto* c : {activePanelWarnings_, activePanelReports_, activePanelLightning_, activePanelFusion_}) {
            const QSignalBlocker blocker(c);
            c->setChecked(false);
            c->setEnabled(false);
        }
        useGlobalButton_->setEnabled(false);
        return;
    }
    auto* panel = maps_.at(index);
    activePanelOverlayLabel_->setText(QStringLiteral("Panel %1 (radar %2)").arg(index + 1).arg(panel->radarId()));
    const auto overrides = panel->overlayOverrides();
    auto warningsValue = overrides ? overrides->warnings : warningsCheck_->isChecked();
    auto reportsValue = overrides ? overrides->stormReports : reportsCheck_->isChecked();
    auto lightningValue = overrides ? overrides->lightning : lightningCheck_->isChecked();
    auto fusionValue = overrides ? overrides->lightningFusion : lightningFusionCheck_->isChecked();
    for (auto* c : {activePanelWarnings_, activePanelReports_, activePanelLightning_, activePanelFusion_}) {
        const QSignalBlocker blocker(c);
        c->setEnabled(true);
    }
    activePanelWarnings_->setChecked(warningsValue);
    activePanelReports_->setChecked(reportsValue);
    activePanelLightning_->setChecked(lightningValue);
    activePanelFusion_->setChecked(fusionValue);
    useGlobalButton_->setEnabled(overrides.has_value());
    refreshLayerBadges();
}

void MainWindow::syncProductChips() {
    if (productChips_.isEmpty() || !productCombo_) return;
    auto* itemModel = qobject_cast<QStandardItemModel*>(productCombo_->model());
    const auto current = productCombo_->currentIndex();
    for (int i = 0; i < productChips_.size(); ++i) {
        QSignalBlocker blocker(productChips_.at(i));
        productChips_.at(i)->setChecked(i == current);
        const auto* item = itemModel ? itemModel->item(i) : nullptr;
        const bool enabled = !item || item->isEnabled();
        productChips_.at(i)->setEnabled(enabled);
        // A greyed chip without a reason reads as broken. Derived moments
        // need a multi-tilt volume (still deriving in background); native
        // moments mean the site simply has no such data (OPERA single-pol).
        auto tip = productChipTooltip(static_cast<ProductKind>(
            productCombo_->itemData(i).toInt()));
        if (!enabled) {
            const auto kind =
                static_cast<ProductKind>(productCombo_->itemData(i).toInt());
            tip += isDerivedProduct(kind)
                       ? QStringLiteral("\nNot in this volume yet: needs a complete "
                                        "multi-tilt scan (derives in background).")
                       : QStringLiteral("\nNot in this volume: the site sent no such moment.");
        }
        productChips_.at(i)->setToolTip(tip);
        // The map-top tab bar mirrors the same model: same enabled state
        // and reason-annotated tooltip, so availability never disagrees
        // between the dock chips and the GR-style tabs.
        if (productTabBar_ && i < productTabBar_->count()) {
            productTabBar_->setTabEnabled(i, enabled);
            productTabBar_->setTabToolTip(i, tip);
        }
    }
    // Tab bar follows the combo (active-panel-scoped, like the chips).
    // Blocked so the currentChanged -> setCurrentIndex combo path never
    // loops; per-panel focus arrives here via activateMap /
    // updateProductAvailability, and digit keys via the combo setters.
    if (productTabBar_ && productTabBar_->count() == productCombo_->count() &&
        current >= 0) {
        const QSignalBlocker tabBlocker(productTabBar_);
        productTabBar_->setCurrentIndex(current);
    }
    if (activeProductLabel_ && current >= 0 && current < productCombo_->count()) {
        const auto& descriptor = productDescriptors()[static_cast<std::size_t>(current)];
        activeProductLabel_->setText(
            QStringLiteral("%1  ·  %2 %3")
                .arg(QString::fromUtf8(descriptor.label.data()),
                     QString::fromUtf8(descriptor.shortName.data()),
                     QString::fromUtf8(descriptor.unit.data())));
        activeProductLabel_->setToolTip(wrapTooltipText(productExplainer(descriptor.kind)));
    }
}

void MainWindow::rebuildTiltGrid() {
    if (!tiltGridBox_ || !tiltCombo_ || !tiltMinus_ || !tiltPlus_ || !tiltValueButton_) return;
    auto* layout = qobject_cast<QGridLayout*>(tiltGridBox_->layout());
    if (!layout) return;
    const auto enabled = tiltCombo_->isEnabled() && tiltCombo_->count() > 0;
    // Recreate the button grid only when the tilt list or selection actually
    // changed. showFrame() runs this on every frame, and deleting/reallocating
    // every button there was pure playback churn.
    QString signature = QStringLiteral("%1|%2|%3").arg(enabled).arg(tiltCombo_->count()).arg(
        tiltCombo_->currentIndex());
    for (int i = 0; i < tiltCombo_->count(); ++i) {
        signature += QLatin1Char('\x1f') + tiltCombo_->itemText(i) + QLatin1Char('=') +
                     QString::number(tiltCombo_->itemData(i).toInt());
    }
    if (tiltGridBox_->property("tiltGridSignature").toString() == signature) return;
    tiltGridBox_->setProperty("tiltGridSignature", signature);
    QLayoutItem* child = nullptr;
    while ((child = layout->takeAt(0)) != nullptr) {
        delete child->widget();
        delete child;
    }
    tiltGridButtons_.clear();
    tiltMinus_->setEnabled(enabled);
    tiltPlus_->setEnabled(enabled);
    tiltValueButton_->setEnabled(enabled);
    tiltValueButton_->setText(enabled ? tiltCombo_->currentText() : QStringLiteral("No tilts"));
    if (!enabled) {
        tiltGridBox_->hide();
        return;
    }
    int row = 0;
    int column = 0;
    for (int i = 0; i < tiltCombo_->count(); ++i) {
        auto* button = new QToolButton(tiltGridBox_);
        button->setObjectName(QStringLiteral("tiltGridButton"));
        const auto text = tiltCombo_->itemText(i);
        const auto cut = text.indexOf(QChar(0x00b0));
        button->setText(cut > 0 ? text.left(cut + 1) : text);
        button->setCheckable(true);
        button->setChecked(i == tiltCombo_->currentIndex());
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(button, &QToolButton::clicked, this, [this, i] { tiltCombo_->setCurrentIndex(i); });
        layout->addWidget(button, row, column);
        tiltGridButtons_.push_back(button);
        if (++column > 3) {
            column = 0;
            ++row;
        }
    }
}

void MainWindow::refreshLayerBadges() {
    if (!map_) return;
    if (warningsBadge_) warningsBadge_->setText(QString::number(map_->warningCount()));
    if (reportsBadge_) reportsBadge_->setText(QString::number(map_->stormReportCount()));
    if (placefilesBadge_) placefilesBadge_->setText(QString::number(map_->placefileElementCount()));
    if (spcOutlookBadge_) {
        const auto n = map_->spcOutlookCount();
        const bool on = spcOutlookCheck_ && spcOutlookCheck_->isChecked();
        spcOutlookBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                                      : QStringLiteral("quiet"));
        spcOutlookBadge_->setToolTip(!on ? QStringLiteral("SPC outlook layer is off")
                                     : n > 0 ? QStringLiteral("Day 1 + 2 outlook areas on the map")
                                             : QStringLiteral("Layer is on; no outlook areas issued right now"));
    }
    if (mcdBadge_) {
        const auto n = map_->mcdCount();
        const bool on = mcdCheck_ && mcdCheck_->isChecked();
        mcdBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                               : QStringLiteral("quiet"));
        mcdBadge_->setToolTip(!on ? QStringLiteral("MCD layer is off")
                              : n > 0 ? QStringLiteral("Active mesoscale discussions on the map")
                                      : QStringLiteral("Layer is on; no MCDs in effect right now"));
    }
    if (spcFireBadge_) {
        const auto n = map_->spcFireCount();
        const bool on = spcFireCheck_ && spcFireCheck_->isChecked();
        spcFireBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                                   : QStringLiteral("quiet"));
        spcFireBadge_->setToolTip(!on ? QStringLiteral("SPC fire layer is off")
                                  : n > 0 ? QStringLiteral("Day 1 + 2 fire-weather areas on the map")
                                          : QStringLiteral("Layer is on; no fire-weather areas issued right now"));
    }
    if (nhcBadge_) {
        const auto n = map_->nhcStormCount();
        const bool on = nhcCheck_ && nhcCheck_->isChecked();
        nhcBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                               : QStringLiteral("quiet"));
        nhcBadge_->setToolTip(!on ? QStringLiteral("NHC cyclone layer is off")
                              : n > 0 ? QStringLiteral("Active tropical cyclones on the map")
                                      : QStringLiteral("Layer is on; no tropical cyclones active right now"));
    }
    if (wpcBadge_) {
        const auto n = map_->wpcOutlookCount();
        const bool on = wpcCheck_ && wpcCheck_->isChecked();
        wpcBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                               : QStringLiteral("quiet"));
        wpcBadge_->setToolTip(!on ? QStringLiteral("WPC rainfall layer is off")
                              : n > 0 ? QStringLiteral("Day 1-3 excessive rainfall areas on the map")
                                      : QStringLiteral("Layer is on; no excessive rainfall areas issued right now"));
    }
    if (hmsBadge_) {
        const auto n = map_->hmsSmokeCount() + map_->hmsFireCount();
        const bool on = hmsCheck_ && hmsCheck_->isChecked();
        hmsBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                               : QStringLiteral("quiet"));
        hmsBadge_->setToolTip(!on ? QStringLiteral("HMS layer is off")
                              : n > 0 ? QStringLiteral("Fire detections + smoke plumes on the map")
                                      : QStringLiteral("Layer is on; no fires or smoke reported today"));
    }
    if (datBadge_) {
        const auto n = map_->datPathCount();
        const bool on = datCheck_ && datCheck_->isChecked();
        datBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                               : QStringLiteral("quiet"));
        datBadge_->setToolTip(!on ? QStringLiteral("DAT layer is off")
                              : n > 0 ? QStringLiteral("Surveyed tornado paths on the map")
                                      : QStringLiteral("Layer is on; no surveys in the last 90 days"));
    }
    if (hrrrBadge_) {
        const bool has = map_->hrrrHasFrame();
        const bool on = hrrrCheck_ && hrrrCheck_->isChecked();
        hrrrBadge_->setText(!on ? QStringLiteral("off") : has ? QStringLiteral("1")
                                                              : QStringLiteral("quiet"));
        hrrrBadge_->setToolTip(!on ? QStringLiteral("HRRR layer is off")
                               : has ? QStringLiteral("Model reflectivity frame on the map")
                                     : QStringLiteral("Layer is on; no model frame loaded yet"));
    }
    if (goesBadge_) {
        const bool has = map_->goesHasFrame();
        const bool on = goesCheck_ && goesCheck_->isChecked();
        goesBadge_->setText(!on ? QStringLiteral("off") : has ? QStringLiteral("1")
                                                              : QStringLiteral("quiet"));
        goesBadge_->setToolTip(!on ? QStringLiteral("GOES layer is off")
                               : has ? QStringLiteral("Satellite frame on the map")
                                     : QStringLiteral("Layer is on; no satellite frame loaded yet"));
    }
    if (mosaicBadge_) {
        const bool has = map_->mosaicHasFrame();
        const bool on = mosaicCheck_ && mosaicCheck_->isChecked();
        mosaicBadge_->setText(!on ? QStringLiteral("off") : has ? QStringLiteral("1")
                                                                : QStringLiteral("quiet"));
        mosaicBadge_->setToolTip(!on ? QStringLiteral("Mosaic layer is off")
                                 : has ? QStringLiteral("National mosaic frame on the map")
                                       : QStringLiteral("Layer is on; no mosaic frame loaded yet"));
    }
    if (metarBadge_) {
        const auto n = map_->metarCount();
        const bool on = metarCheck_ && metarCheck_->isChecked();
        metarBadge_->setText(!on ? QStringLiteral("off") : n > 0 ? QString::number(n)
                                                                 : QStringLiteral("quiet"));
        metarBadge_->setToolTip(!on ? QStringLiteral("METAR layer is off")
                                : n > 0 ? QStringLiteral("Surface stations on the map")
                                        : QStringLiteral("Layer is on; no stations reporting in this region right now"));
    }
    if (lightningBadge_) {
        if (!cappedweather::glmL2ReaderAvailable() || !lightningCheck_ ||
            !lightningCheck_->isChecked()) {
            lightningBadge_->setText(QStringLiteral("off"));
        } else {
            const auto count = map_->lightningCellCount();
            lightningBadge_->setText(count > 0 ? QString::number(count)
                                              : QStringLiteral("idle"));
        }
    }
    if (fusionBadge_) {
        const bool on = lightningFusionCheck_ && lightningFusionCheck_->isChecked() &&
                        lightningFusionCheck_->isEnabled();
        fusionBadge_->setText(on ? QStringLiteral("on") : QStringLiteral("off"));
    }
    if (shearBadge_) {
        const auto n = map_->radarFeatureCount();
        shearBadge_->setText(!shearCheck_ || !shearCheck_->isChecked() ? QStringLiteral("off")
                            : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (tvsBadge_) {
        const auto n = map_->circulationCount();
        tvsBadge_->setText(!tvsCheck_ || !tvsCheck_->isChecked() ? QStringLiteral("off")
                          : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (hailCoreBadge_) {
        const auto n = map_->hailCoreCount();
        hailCoreBadge_->setText(!hailCoreCheck_ || !hailCoreCheck_->isChecked() ? QStringLiteral("off")
                                : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (zdrColumnBadge_) {
        const auto n = map_->zdrColumnCount();
        zdrColumnBadge_->setText(!zdrColumnCheck_ || !zdrColumnCheck_->isChecked() ? QStringLiteral("off")
                                 : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (tbssBadge_) {
        const auto n = map_->tbssCount();
        tbssBadge_->setText(!tbssCheck_ || !tbssCheck_->isChecked() ? QStringLiteral("off")
                            : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (tdsBadge_) {
        const auto n = map_->tdsCount();
        tdsBadge_->setText(!tdsCheck_ || !tdsCheck_->isChecked() ? QStringLiteral("off")
                          : n > 0 ? QString::number(n) : QStringLiteral("idle"));
    }
    if (scanDiagnosticsLabel_ && map_) {
        const auto text = map_->scanDiagnosticsText();
        scanDiagnosticsLabel_->setText(text.isEmpty() ? QStringLiteral("Scan: —")
                                                      : QStringLiteral("Scan: %1").arg(text));
    }
}

void MainWindow::refreshWarningList() {
    if (!warningList_) return;
    // Same order the canvas paints: severity priority first, then newest.
    // Indexes stored in UserRole address latestWarnings_ (and therefore the
    // canvases, which hold the same vector in the same order).
    QVector<int> order;
    order.reserve(latestWarnings_.size());
    QString filter;
    if (warningFilterCombo_ && warningFilterCombo_->currentIndex() > 0)
        filter = warningFilterCombo_->itemText(warningFilterCombo_->currentIndex());
    for (int i = 0; i < latestWarnings_.size(); ++i) {
        const auto& w = latestWarnings_.at(i);
        if (!filter.isEmpty() && !w.event.contains(filter, Qt::CaseInsensitive) &&
            !w.severity.contains(filter, Qt::CaseInsensitive))
            continue;
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [this](int left, int right) {
        const auto& l = latestWarnings_.at(left);
        const auto& r = latestWarnings_.at(right);
        if (l.alertPriority != r.alertPriority) return l.alertPriority < r.alertPriority;
        // Soonest-expiring first inside a severity band: the item needing
        // eyes now reads first. Undated items sink below dated ones; onset
        // breaks remaining ties newest-first.
        const bool lDated = l.expires.isValid();
        const bool rDated = r.expires.isValid();
        if (lDated != rDated) return lDated;
        if (lDated && l.expires != r.expires) return l.expires < r.expires;
        return l.onset > r.onset;
    });
    warningList_->setUpdatesEnabled(false);
    warningList_->clear();
    constexpr int kInboxCap = 200;
    const auto now = QDateTime::currentDateTimeUtc();
    for (int n = 0; n < order.size() && n < kInboxCap; ++n) {
        const auto& w = latestWarnings_.at(order.at(n));
        const auto when = w.onset.isValid() ? w.onset.toLocalTime().toString(QStringLiteral("MMM d HH:mm"))
                                            : QStringLiteral("—");
        auto* item = new QListWidgetItem(
            QStringLiteral("%1 — %2 (%3 · %4)")
                .arg(w.event, w.headline.isEmpty() ? w.severity : w.headline, when,
                     warningCountdownText(w.expires, now)),
            warningList_);
        item->setData(Qt::UserRole, order.at(n));
        item->setToolTip(QStringLiteral("%1\n%2\nValid: %3 – %4")
                             .arg(w.event, w.headline,
                                  w.onset.isValid() ? w.onset.toLocalTime().toString(Qt::TextDate) : QStringLiteral("?"),
                                  w.expires.isValid() ? w.expires.toLocalTime().toString(Qt::TextDate) : QStringLiteral("?")));
    }
    if (order.size() > kInboxCap)
        warningList_->addItem(QStringLiteral("… plus %1 more (zoom in or filter)").arg(order.size() - kInboxCap));
    if (order.isEmpty()) {
        auto* empty = new QListWidgetItem(QStringLiteral("No active warnings"), warningList_);
        empty->setFlags(empty->flags() & ~Qt::ItemIsSelectable);
        empty->setToolTip(QStringLiteral("The NWS feed answered and there is nothing to show."));
    }
    warningList_->setUpdatesEnabled(true);
}

void MainWindow::refreshTimelineStrip() {
    if (!timelineStrip_) return;
    const auto session = activeSession();
    if (!session || session->history.empty()) {
        timelineStrip_->setFrames({}, -1);
        timelineStrip_->setEvents({});
        return;
    }
    QVector<TimelineStrip::Frame> frames;
    frames.reserve(static_cast<qsizetype>(session->history.size()));
    for (const auto& frame : session->history) {
        frames.push_back({frame.dataTime, frame.failedChunks == 0,
                          session->bookmarks.contains(frame.volumeId), frame.volumeId});
    }
    timelineStrip_->setFrames(std::move(frames), session->frameIndex);
    QVector<QDateTime> events;
    events.reserve(latestWarnings_.size());
    for (const auto& warning : latestWarnings_) {
        if (warning.onset.isValid()) events.push_back(warning.onset);
    }
    timelineStrip_->setEvents(std::move(events));
}

void MainWindow::toggleFrameBookmark() {
    const auto session = activeSession();
    if (!session || session->frameIndex < 0 ||
        session->frameIndex >= static_cast<int>(session->history.size()))
        return;
    const auto& volumeId = session->history.at(static_cast<std::size_t>(session->frameIndex)).volumeId;
    if (session->bookmarks.contains(volumeId)) session->bookmarks.remove(volumeId);
    else session->bookmarks.insert(volumeId);
    QSettings().setValue(QStringLiteral("bookmarks/") + session->radarId,
                         session->bookmarks.values());
    refreshTimelineStrip();
}

void MainWindow::refreshScopeVisibility() {
    if (!perPanelBox_ || !scopeCombo_) return;
    const bool perPanel = scopeCombo_->currentIndex() == 1;
    perPanelBox_->setVisible(perPanel);
    if (perPanel) refreshActivePanelOverlayUi();
    else refreshLayerBadges();
}

void MainWindow::pushAlertDockToCenter() {
    if (!alertCenter_ || !severityCombo_ || !ageSpin_ || !soundCheck_ || !trayCheck_) return;
    AlertConfig cfg = alertCenter_->config();
    cfg.minSeverity = severityCombo_->currentData().toInt();
    cfg.maxWarningAgeMinutes = ageSpin_->value();
    cfg.soundEnabled = soundCheck_->isChecked();
    cfg.systemNotificationEnabled = trayCheck_->isChecked();
    alertCenter_->setConfig(cfg);
}

void MainWindow::refreshAlertDockFromCenter() {
    if (!alertCenter_ || !severityCombo_ || !ageSpin_ || !soundCheck_ || !trayCheck_) return;
    const auto cfg = alertCenter_->config();
    const QSignalBlocker severityBlocker(severityCombo_);
    const QSignalBlocker ageBlocker(ageSpin_);
    const QSignalBlocker soundBlocker(soundCheck_);
    const QSignalBlocker trayBlocker(trayCheck_);
    const auto severityIndex = severityCombo_->findData(cfg.minSeverity);
    severityCombo_->setCurrentIndex(severityIndex >= 0 ? severityIndex : 2);
    ageSpin_->setValue(cfg.maxWarningAgeMinutes);
    soundCheck_->setChecked(cfg.soundEnabled);
    trayCheck_->setChecked(cfg.systemNotificationEnabled);
}

void MainWindow::synchronizeMapView(RadarMapCanvas* source) {
    if (!synchronizePanels_ || synchronizingMapView_ || !source) return;
    synchronizingMapView_ = true;
    for (auto* panel : maps_) {
        if (panel != source) panel->setView(source->viewCenter(), source->viewZoom());
    }
    synchronizingMapView_ = false;
}

void MainWindow::updateVelocityControls() {    if (!velocityModeCombo_ || !map_) return;
    const auto velocityProduct = map_->product() == ProductKind::Velocity;
    if (velocityBox_) velocityBox_->setVisible(velocityProduct);
    velocityModeCombo_->setEnabled(velocityProduct);
    const auto derived = velocityProduct && velocityModeCombo_->currentIndex() != 0;
    nyquistSpin_->setEnabled(derived);
    const auto stormRelative = velocityProduct && velocityModeCombo_->currentIndex() == 2;
    stormDirectionSpin_->setEnabled(stormRelative);
    stormSpeedSpin_->setEnabled(stormRelative);
}

void MainWindow::refreshCappiBox() {
    if (!cappiBox_ || !cappiHeightCombo_ || !map_) return;
    cappiBox_->setVisible(map_->product() == ProductKind::Cappi);
    const QSignalBlocker blocker(cappiHeightCombo_);
    const auto index = cappiHeightCombo_->findData(static_cast<int>(std::llround(cappiHeightM_)));
    cappiHeightCombo_->setCurrentIndex(index >= 0 ? index : 1);
}

void MainWindow::setCappiHeightM(const double heightM) {
    if (heightM <= 0.0 || heightM == cappiHeightM_) return;
    cappiHeightM_ = heightM;
    QSettings().setValue(QStringLiteral("view/cappiHeightM"), cappiHeightM_);
    refreshCappiBox();
    rederiveAllForCappiHeight();
}

void MainWindow::launchFrameRederive(const QString& radarId, const QString& volumeId,
                                     std::shared_ptr<DecodedChunk> base,
                                     const double radarElevationMeters,
                                     const double cappiHeightM) {
    const auto session = sessionFor(radarId, false);
    if (!session || !base || session->derivingVolumeIds.contains(volumeId)) return;
    session->derivingVolumeIds.insert(volumeId);
    const QPointer<MainWindow> guard(this);
    QThreadPool::globalInstance()->start(
        [guard, base, radarId, volumeId, radarElevationMeters, cappiHeightM] {
            auto derived = std::make_shared<DecodedChunk>(*base);
            appendDerivedProducts(*derived, radarElevationMeters, cappiHeightM);
            if (!guard) return;
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, radarId, volumeId, derived, cappiHeightM] {
                    if (guard) guard->swapDerivedVolume(radarId, volumeId, derived, cappiHeightM);
                },
                Qt::QueuedConnection);
        });
}

void MainWindow::rederiveAllForCappiHeight() {
    // Height change: every resident frame carrying a stale CAPPI field gets
    // a background re-derive at the new altitude. Spilled frames are left
    // on disk and re-derive lazily when scrubbed to (showFrame checks the
    // per-frame tag). In-flight derives finish at their launch height;
    // their tag marks them stale so they re-derive once, correctly.
    for (const auto& radarId : radarSessions_.keys()) {
        const auto session = sessionFor(radarId, false);
        if (!session) continue;
        double radarElevationMeters = 0.0;
        const auto radarRow = model_ ? model_->rowForRadar(radarId) : -1;
        if (model_ && radarRow >= 0)
            radarElevationMeters = model_->siteAt(radarRow).antennaElevationMeters;
        for (const auto& frame : session->history) {
            if (!frame.chunk || frame.chunk->rays.empty()) continue;
            const bool hasCappi = std::any_of(
                frame.chunk->rays.cbegin(), frame.chunk->rays.cend(),
                [](const DecodedRay& ray) { return ray.has(ProductKind::Cappi); });
            if (!hasCappi) continue;
            if (!std::isnan(frame.cappiHeightM) && frame.cappiHeightM == cappiHeightM_) continue;
            launchFrameRederive(radarId, frame.volumeId, frame.chunk, radarElevationMeters,
                                cappiHeightM_);
        }
    }
    if (!selectedRadarId_.isEmpty()) {
        radarStatus_ = QStringLiteral("%1 re-deriving CAPPI at %2 km")
                           .arg(selectedRadarId_)
                           .arg(cappiHeightM_ / 1000.0, 0, 'f', 0);
        updateUnifiedStatus();
    }
}

void MainWindow::updateCrossSectionAvailability() {
    if (!crossSectionButton_ || !map_) return;
    const auto available = !isDerivedProduct(map_->product());
    if (!available && crossSectionButton_->isChecked()) crossSectionButton_->setChecked(false);
    crossSectionButton_->setEnabled(available);
    crossSectionButton_->setToolTip(
        available ? QStringLiteral("Draw a vertical cross-section through all tilts")
                  : QStringLiteral("Cross-sections require a native tilt product"));
}

void MainWindow::showCrossSection(const QPointF& start, const QPointF& end) {
    if (isDerivedProduct(map_->product())) return;
    const auto session = activeSession();
    if (!session || session->frameIndex < 0 ||
        session->frameIndex >= static_cast<int>(session->history.size())) return;
    const auto row = model_->rowForRadar(selectedRadarId_);
    if (row < 0) return;
    const auto& site = model_->siteAt(row);
    if (!site.latitude || !site.longitude) return;
    crossSectionStart_ = start;
    crossSectionEnd_ = end;
    crossSectionRadarId_ = selectedRadarId_;
    const auto& frame = session->history.at(static_cast<std::size_t>(session->frameIndex));
    const auto chunk = frameChunk(*session, static_cast<std::size_t>(session->frameIndex));
    if (!chunk) return;
    if (crossSectionDialog_ && crossSectionWidget_) {
        crossSectionDialog_->setWindowTitle(QStringLiteral("%1 Cross-section — latest").arg(selectedRadarId_));
        crossSectionWidget_->setData(chunk, map_->product(), map_->palette(),
                                     map_->customPalette(), map_->velocityProcessing());
        crossSectionDialog_->show();
        crossSectionDialog_->raise();
        crossSectionDialog_->activateWindow();
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setWindowTitle(QStringLiteral("%1 Cross-section — latest").arg(selectedRadarId_));
    dialog->resize(980, 620);
    dialog->setModal(false);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    auto* note = new QLabel(
        QStringLiteral("Latest scan: follows the timeline as new volumes arrive. Keep chasing — this window never blocks radar."),
        dialog);
    note->setWordWrap(true);
    note->setObjectName(QStringLiteral("groupCaption"));
    layout->addWidget(note);
    auto* crossSection = new CrossSectionWidget(
        chunk, {*site.latitude, *site.longitude}, site.antennaElevationMeters,
        start, end, map_->product(), map_->palette(), map_->customPalette(),
        map_->velocityProcessing(), dialog);
    layout->addWidget(crossSection, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* exportButton = buttons->addButton(QStringLiteral("Export CSV"), QDialogButtonBox::ActionRole);
    connect(exportButton, &QPushButton::clicked, this, [this] {
        if (!crossSectionWidget_) return;
        const auto suggested = QStringLiteral("%1-cross-section-%2.csv")
                                   .arg(crossSectionRadarId_,
                                        QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss")));
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("Export cross-section"),
                                                       suggested, QStringLiteral("CSV files (*.csv)"));
        if (!path.isEmpty() && !crossSectionWidget_->exportCsv(path))
            QMessageBox::warning(this, QStringLiteral("Export failed"), QStringLiteral("Could not write %1").arg(path));
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    crossSectionDialog_ = dialog;
    crossSectionWidget_ = crossSection;
    connect(dialog, &QObject::destroyed, this, [this] { crossSectionWidget_ = nullptr; });
    dialog->show();
}

void MainWindow::refreshCrossSection() {
    if (!crossSectionDialog_ || !crossSectionWidget_) return;
    if (crossSectionRadarId_ != selectedRadarId_) return;
    const auto session = activeSession();
    if (!session || session->frameIndex < 0 ||
        session->frameIndex >= static_cast<int>(session->history.size())) return;
    const auto& frame = session->history.at(static_cast<std::size_t>(session->frameIndex));
    // Only live-update when the transect product is still valid.
    if (isDerivedProduct(map_->product())) return;
    // Live cross-section refresh follows the resident chunk only. A spilled
    // frame keeps the last transect while the prefetcher faults it in; never
    // block the playback tick on a disk read.
    const auto chunk = frame.chunk;
    if (!chunk) {
        prefetchSessionSpills(session);
        return;
    }
    crossSectionWidget_->setData(chunk, map_->product(), map_->palette(),
                                 map_->customPalette(), map_->velocityProcessing());
    crossSectionDialog_->setWindowTitle(
        QStringLiteral("%1 Cross-section — %2 (live)")
            .arg(crossSectionRadarId_,
                 frame.dataTime.toLocalTime().toString(QStringLiteral("HH:mm:ss"))));
}

} // namespace cappedweather
