#include "app/main_window.hpp"
#include "app/main_window_internal.hpp"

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

namespace cappedweather {


MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
      model_(new RadarListModel(this)),
      source_(new NexradSource(this)),
      operaSource_(new OperaSource(this)),
      glmSource_(new GlmSource(this)),
      overlaySource_(new WeatherOverlaySource(this)),
      spcSource_(new SpcConvectiveSource(this)),
      nhcSource_(new NhcCycloneSource(this)),
      wpcSource_(new WpcEroSource(this)),
      hmsSource_(new HmsSmokeSource(this)),
      datSource_(new DatPathSource(this)),
      hrrrSource_(new HrrrSource(this)),
      goesSource_(new GoesSource(this)),
      mosaicSource_(new MosaicSource(this)),
      updateChecker_(new UpdateChecker(this)),
      metarSource_(new MetarSource(this)),
      placefileSource_(new PlacefileSource(this)),
      archiveSource_(new ArchiveSource(this)),
      alertCenter_(new AlertCenter(this)),
      refreshTimer_(new QTimer(this)),
      overlayRefreshTimer_(new QTimer(this)),
      animationTimer_(new QTimer(this)),
      healthTimer_(new QTimer(this)) {
    buildUi();

    QSettings settings;
    const auto storedFavorites = settings.value(QStringLiteral("favoriteRadars")).toStringList();
    for (const auto& favorite : storedFavorites) favoriteRadarIds_.insert(favorite);
    recentRadarIds_ = settings.value(QStringLiteral("recentRadars")).toStringList();
    rebuildStationPicker();

    for (auto* panel : maps_) {
        panel->installEventFilter(this);
        connect(panel, &RadarMapCanvas::radarClicked, this, [this](const QString& radarId) {
            const auto row = model_->rowForRadar(radarId);
            if (row >= 0) radarSelected(model_->index(row, 0));
        });
        connect(panel, &RadarMapCanvas::activated, this, [this, panel] { activateMap(panel); });
        connect(panel, &RadarMapCanvas::circulationsUpdated, this,
                [this](const std::vector<CirculationDetection>& detections, const QString& radarId) {
                    if (alertCenter_) alertCenter_->ingestCirculations(detections, radarId);
                });
        connect(panel, &RadarMapCanvas::viewChanged, this,
                [this, panel](const QPointF&, int) { synchronizeMapView(panel); });
        // No viewChanged history hook here on purpose: undo entries are
        // recorded pre-gesture inside the canvas (drag/pinch/wheel), so the
        // back stack holds origins, passive syncs and programmatic jumps
        // bank nothing, and the first Ctrl+Z restores the pre-action view.
        connect(panel, &RadarMapCanvas::crossSectionRequested, this,
                [this, panel](const QPointF& start, const QPointF& end) {
                    activateMap(panel);
                    const QSignalBlocker blocker(crossSectionButton_);
                    crossSectionButton_->setChecked(false);
                    panel->setCrossSectionMode(false);
                    showCrossSection(start, end);
                });
        connect(panel, &RadarMapCanvas::measureModeToggled, this,
                [this, panel](bool enabled) {
                    if (measureButton_) {
                        const QSignalBlocker blocker(measureButton_);
                        measureButton_->setChecked(enabled);
                    }
                });
        connect(panel, &RadarMapCanvas::crossSectionModeToggled, this,
                [this, panel](bool enabled) {
                    if (crossSectionButton_) {
                        const QSignalBlocker blocker(crossSectionButton_);
                        crossSectionButton_->setChecked(enabled);
                    }
                });
        // Linked probe: one panel's hovered geography becomes a ghost readout
        // on every other visible panel. Each target samples its own product
        // and volume, so REF vs VEL can never cross-contaminate.
        connect(panel, &RadarMapCanvas::probeMoved, this,
                [this, panel](const QPointF& lonLat) {
                    for (auto* target : maps_) {
                        if (target == panel || target->isHidden()) continue;
                        const auto sample = target->sampleAtGeo(lonLat);
                        if (!sample.valid) {
                            target->clearLinkedProbe();
                            continue;
                        }
                        const auto& descriptor = productDescriptor(target->product());
                        const auto productLabel =
                            QString::fromUtf8(descriptor.label.data()).section(QLatin1Char(' '), 0, 0);
                        target->setLinkedProbe(lonLat, sample.valueText,
                                               QStringLiteral("%1 %2").arg(target->radarId(), productLabel));
                    }
                });
        connect(panel, &RadarMapCanvas::probeHidden, this, [this, panel] {
            for (auto* target : maps_) {
                if (target == panel) continue;
                target->clearLinkedProbe();
            }
        });
    }
    connect(stationCombo_, qOverload<int>(&QComboBox::activated), this, [this](const int index) {
        const auto radarId = stationCombo_->itemData(index).toString();
        const auto row = model_->rowForRadar(radarId);
        if (row >= 0) radarSelected(model_->index(row, 0));
    });
    connect(stationCombo_->lineEdit(), &QLineEdit::returnPressed, this, [this] {
        const auto query = stationCombo_->currentText().trimmed();
        for (int index = 0; index < stationCombo_->count(); ++index) {
            if (!stationCombo_->itemText(index).contains(query, Qt::CaseInsensitive) &&
                stationCombo_->itemData(index).toString().compare(query, Qt::CaseInsensitive) != 0) continue;
            const auto row = model_->rowForRadar(stationCombo_->itemData(index).toString());
            if (row >= 0) radarSelected(model_->index(row, 0));
            break;
        }
    });
    connect(favoriteButton_, &QToolButton::toggled, this, [this](const bool favorite) {
        if (selectedRadarId_.isEmpty()) return;
        if (favorite) favoriteRadarIds_.insert(selectedRadarId_);
        else favoriteRadarIds_.remove(selectedRadarId_);
        favoriteButton_->setText(favorite ? QStringLiteral("★") : QStringLiteral("☆"));
        QSettings().setValue(QStringLiteral("favoriteRadars"), favoriteRadarIds_.values());
        rebuildStationPicker();
    });
    connect(productCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](const int index) {
        map_->setProduct(static_cast<ProductKind>(productCombo_->itemData(index).toInt()));
        updateCrossSectionAvailability();
        rebuildTiltCombo();
        updateVelocityControls();
        refreshCappiBox();
    });
    connect(tiltCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](const int index) {
        if (index >= 0 && tiltCombo_->itemData(index).isValid()) {
            map_->setElevationFilter(tiltCombo_->itemData(index).toInt());
        }
    });
    connect(refreshTimer_, &QTimer::timeout, this, &MainWindow::requestSelectedRadar);
    connect(overlayRefreshTimer_, &QTimer::timeout, overlaySource_, &WeatherOverlaySource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, spcSource_, &SpcConvectiveSource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, nhcSource_, &NhcCycloneSource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, wpcSource_, &WpcEroSource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, hmsSource_, &HmsSmokeSource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, datSource_, &DatPathSource::refresh);
    connect(overlayRefreshTimer_, &QTimer::timeout, metarSource_, &MetarSource::refresh);
    connect(animationTimer_, &QTimer::timeout, this, &MainWindow::advanceFrame);
    // Countdown ticker: re-renders the warning inbox every 30 s so the
    // per-item time-to-expire suffixes tick down between feed rounds.
    // Same cost as one inbox rebuild (capped at 200 rows), no network.
    auto* inboxTicker = new QTimer(this);
    inboxTicker->setInterval(30'000);
    inboxTicker->setSingleShot(false);
    connect(inboxTicker, &QTimer::timeout, this, &MainWindow::refreshWarningList);
    inboxTicker->start();
    healthTimer_->setInterval(30'000); // 30 s — enough resolution to flip Online/Stale
    healthTimer_->setSingleShot(false);
    connect(healthTimer_, &QTimer::timeout, this, &MainWindow::recomputeRadarHealth);
    healthTimer_->start();
    connect(frameSlider_, &QSlider::valueChanged, this, [this](const int index) {
        const auto session = activeSession();
        if (!session) return;
        session->followLatest = index == static_cast<int>(session->history.size()) - 1 && followLatestButton_->isChecked();
        showFrame(index);
    });
    connect(previousButton_, &QToolButton::clicked, this, [this] {
        const auto session = activeSession();
        if (!session) return;
        stopAnimation();
        session->followLatest = false;
        showFrame(std::max(0, session->frameIndex - 1));
    });
    connect(nextButton_, &QToolButton::clicked, this, [this] {
        const auto session = activeSession();
        if (!session) return;
        stopAnimation();
        session->followLatest = session->frameIndex + 1 >= static_cast<int>(session->history.size()) - 1 &&
                                followLatestButton_->isChecked();
        showFrame(std::min(static_cast<int>(session->history.size()) - 1, session->frameIndex + 1));
    });
    connect(playButton_, &QToolButton::toggled, this, [this](const bool playing) {
        const auto session = activeSession();
        if (!session) return;
        if (!playing || session->history.size() < 2) {
            if (playing) ensureHistoryLoaded(true);
            stopAnimation();
            return;
        }
        session->followLatest = false;
        followLatestButton_->setChecked(false);
        if (session->frameIndex >= static_cast<int>(session->history.size()) - 1) showFrame(0);
        playButton_->setText(QStringLiteral("Pause"));
        animationTimer_->start(speedCombo_->currentData().toInt());
    });
    connect(followLatestButton_, &QToolButton::toggled, this, [this](const bool follow) {
        const auto session = activeSession();
        if (!session) return;
        session->followLatest = follow;
        if (follow && !session->history.empty()) showFrame(static_cast<int>(session->history.size()) - 1);
    });
    connect(speedCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (animationTimer_->isActive()) animationTimer_->setInterval(speedCombo_->currentData().toInt());
    });
    connect(warningsCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) {
            if (!panel->overlayOverrides().has_value()) panel->setWarningsVisible(visible);
        }
    });
    connect(reportsCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) {
            if (!panel->overlayOverrides().has_value()) panel->setStormReportsVisible(visible);
        }
    });
    connect(lightningCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) {
            if (!panel->overlayOverrides().has_value()) panel->setLightningVisible(visible);
        }
        lightningFusionCheck_->setEnabled(visible);
        refreshLayerBadges();
    });
    connect(lightningFusionCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) {
            if (!panel->overlayOverrides().has_value()) panel->setLightningFusionVisible(visible);
        }
        refreshLayerBadges();
    });
    connect(shearCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setShearVisible(visible);
        refreshLayerBadges();
    });
    connect(tvsCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setTvsVisible(visible);
        refreshLayerBadges();
    });
    connect(hailCoreCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setHailVisible(visible);
        refreshLayerBadges();
    });
    connect(zdrColumnCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setZdrVisible(visible);
        refreshLayerBadges();
    });
    connect(tbssCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setTbssVisible(visible);
        refreshLayerBadges();
    });
    connect(tdsCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setTdsVisible(visible);
        refreshLayerBadges();
    });
    connect(placefilesCheck_, &QCheckBox::toggled, this, [this](const bool visible) {
        for (auto* panel : maps_) panel->setPlacefilesVisible(visible);
    });
    connect(spcOutlookCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setSpcOutlookVisible(visible);
        refreshLayerBadges();
    });
    connect(spcFireCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setSpcFireVisible(visible);
        refreshLayerBadges();
    });
    connect(nhcCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setNhcVisible(visible);
        refreshLayerBadges();
    });
    connect(wpcCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setWpcVisible(visible);
        if (wpcSource_) wpcSource_->setEnabled(visible);
        if (visible && wpcSource_) wpcSource_->refresh();
        refreshLayerBadges();
    });
    connect(hmsCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setHmsVisible(visible);
        refreshLayerBadges();
    });
    connect(hrrrCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setHrrrVisible(visible);
        if (hrrrSource_) hrrrSource_->setEnabled(visible);
        if (visible && hrrrSource_) hrrrSource_->refresh();
        refreshLayerBadges();
    });
    connect(goesCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setGoesVisible(visible);
        if (goesSource_) goesSource_->setEnabled(visible);
        if (visible && goesSource_) goesSource_->refresh();
        refreshLayerBadges();
    });
    connect(mosaicCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setMosaicVisible(visible);
        if (mosaicSource_) mosaicSource_->setEnabled(visible);
        if (visible && mosaicSource_) mosaicSource_->refresh();
        refreshLayerBadges();
    });
    connect(datCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setDatVisible(visible);
        refreshLayerBadges();
    });
    connect(mcdCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setMcdVisible(visible);
        refreshLayerBadges();
    });
    connect(metarCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setMetarVisible(visible);
        refreshLayerBadges();
    });
    connect(addPlacefileButton_, &QToolButton::clicked, this, &MainWindow::openLocalPlacefile);
    connect(addPlacefileUrlButton_, &QToolButton::clicked, this, &MainWindow::addPlacefileUrl);
    connect(clearPlacefilesButton_, &QToolButton::clicked, this, &MainWindow::clearPlacefiles);
    connect(placefileSource_, &PlacefileSource::documentsChanged, this,
            [this](QVector<PlacefileDocument> documents) {
                for (auto* panel : maps_) panel->setPlacefiles(documents);
                clearPlacefilesButton_->setEnabled(!documents.isEmpty());
                refreshLayerBadges();
            });
    connect(placefileSource_, &PlacefileSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(source_, &NexradSource::statusChanged, this, &MainWindow::sourceStatusChanged);
    connect(source_, &NexradSource::requestFailed, this, &MainWindow::sourceFailed);
    connect(source_, &NexradSource::catalogReceived, this, &MainWindow::catalogReceived);
    connect(source_, &NexradSource::volumeStarted, this, &MainWindow::volumeStarted);
    connect(source_, &NexradSource::volumeProgress, this, &MainWindow::volumeProgress);
    connect(source_, &NexradSource::chunkDecoded, this, &MainWindow::chunkDecoded);
    connect(source_, &NexradSource::volumeReady, this,
            [this](const QString& radarId, const QString& volumeId, int chunkCount,
                   int failedChunks, const QDateTime& receivedAt) {
                volumeReady(radarId, volumeId, chunkCount, failedChunks, receivedAt, true);
            });
    connect(operaSource_, &OperaSource::statusChanged, this, &MainWindow::sourceStatusChanged);
    connect(operaSource_, &OperaSource::requestFailed, this, &MainWindow::sourceFailed);
    connect(operaSource_, &OperaSource::volumeStarted, this, &MainWindow::volumeStarted);
    connect(operaSource_, &OperaSource::volumeProgress, this, &MainWindow::volumeProgress);
    connect(operaSource_, &OperaSource::chunkDecoded, this, &MainWindow::chunkDecoded);
    connect(operaSource_, &OperaSource::volumeReady, this,
            [this](const QString& radarId, const QString& volumeId, int chunkCount,
                   int failedChunks, const QDateTime& receivedAt) {
                volumeReady(radarId, volumeId, chunkCount, failedChunks, receivedAt, true);
            });
    connect(archiveSource_, &ArchiveSource::statusChanged, this, &MainWindow::sourceStatusChanged);
    connect(archiveSource_, &ArchiveSource::requestFailed, this,
            [this](const QString& radarId, const QString& message) {
                if (radarId != selectedRadarId()) return;
                radarStatus_ = QStringLiteral("%1 archive: %2").arg(radarId, message);
                updateUnifiedStatus();
                statusBar()->showMessage(radarStatus_, 8000);
            });
    connect(archiveSource_, &ArchiveSource::volumeStarted, this, &MainWindow::volumeStarted);
    connect(archiveSource_, &ArchiveSource::volumeProgress, this, &MainWindow::volumeProgress);
    connect(archiveSource_, &ArchiveSource::chunkDecoded, this, &MainWindow::chunkDecoded);
    connect(archiveSource_, &ArchiveSource::volumeReady, this,
            [this](const QString& radarId, const QString& volumeId, int chunkCount,
                   int failedChunks, const QDateTime& receivedAt) {
                // Case loads assemble through the same pipeline but must not
                // move the live health clocks: their timestamps are history.
                volumeReady(radarId, volumeId, chunkCount, failedChunks, receivedAt, false);
            });
    connect(overlaySource_, &WeatherOverlaySource::overlaysReady, this,
            [this](QVector<WeatherWarning> warnings, QVector<StormReport> reports, const QDateTime&) {
                for (auto* panel : maps_) panel->setWeatherOverlays(warnings, reports);
                if (alertCenter_) alertCenter_->ingestWarnings(warnings);
                latestWarnings_ = std::move(warnings);
                refreshWarningList();
                refreshTimelineStrip();
                refreshLayerBadges();
            });
    connect(overlaySource_, &WeatherOverlaySource::statusChanged, this, [this](const QString& status) {
        overlayStatus_ = status;
        updateUnifiedStatus();
    });
    connect(spcSource_, &SpcConvectiveSource::outlooksReady, this,
            [this](QVector<SpcOutlookFeature> outlooks) {
                for (auto* panel : maps_) panel->setSpcOutlooks(outlooks);
                refreshLayerBadges();
            });
    connect(spcSource_, &SpcConvectiveSource::fireOutlooksReady, this,
            [this](QVector<SpcOutlookFeature> outlooks) {
                for (auto* panel : maps_) panel->setSpcFireOutlooks(outlooks);
                refreshLayerBadges();
            });
    connect(spcSource_, &SpcConvectiveSource::mcdsReady, this, [this](QVector<SpcMcd> mcds) {
        for (auto* panel : maps_) panel->setMcds(mcds);
        refreshLayerBadges();
    });
    connect(spcSource_, &SpcConvectiveSource::statusChanged, this, [this](const QString& status) {
        spcStatus_ = status;
        updateUnifiedStatus();
    });
    connect(nhcSource_, &NhcCycloneSource::cyclonesReady, this,
            [this](QVector<NhcStorm> storms) {
                for (auto* panel : maps_) panel->setNhcStorms(storms);
                refreshLayerBadges();
            });
    connect(nhcSource_, &NhcCycloneSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(wpcSource_, &WpcEroSource::outlooksReady, this,
            [this](QVector<SpcOutlookFeature> outlooks) {
                for (auto* panel : maps_) panel->setWpcOutlooks(outlooks);
                refreshLayerBadges();
            });
    connect(wpcSource_, &WpcEroSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(hmsSource_, &HmsSmokeSource::smokeReady, this,
            [this](QVector<HmsSmokePlume> plumes) {
                for (auto* panel : maps_) panel->setHmsSmoke(plumes);
                refreshLayerBadges();
            });
    connect(hmsSource_, &HmsSmokeSource::firesReady, this,
            [this](QVector<HmsFirePoint> fires) {
                for (auto* panel : maps_) panel->setHmsFires(fires);
                refreshLayerBadges();
            });
    connect(hmsSource_, &HmsSmokeSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(datSource_, &DatPathSource::pathsReady, this,
            [this](QVector<DatPath> paths) {
                for (auto* panel : maps_) panel->setDatPaths(paths);
                refreshLayerBadges();
            });
    connect(datSource_, &DatPathSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(hrrrSource_, &HrrrSource::frameReady, this,
            [this](std::optional<HrrrFrame> frame) {
                for (auto* panel : maps_) panel->setHrrrFrame(frame);
                refreshLayerBadges();
            });
    connect(hrrrSource_, &HrrrSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(goesSource_, &GoesSource::frameReady, this,
            [this](std::optional<GoesFrame> frame) {
                for (auto* panel : maps_) panel->setGoesFrame(frame);
                refreshLayerBadges();
            });
    connect(goesSource_, &GoesSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(mosaicSource_, &MosaicSource::frameReady, this,
            [this](std::optional<MosaicFrame> frame) {
                for (auto* panel : maps_) panel->setMosaicFrame(frame);
                refreshLayerBadges();
            });
    connect(mosaicSource_, &MosaicSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(metarSource_, &MetarSource::metarsReady, this, [this](QVector<MetarObs> metars) {
        for (auto* panel : maps_) panel->setMetars(metars);
        refreshLayerBadges();
    });
    connect(metarSource_, &MetarSource::statusChanged, this, [this](const QString& status) {
        statusBar()->showMessage(status, 8000);
    });
    connect(glmSource_, &GlmSource::cellsUpdated, this,
            [this](QVector<LightningCellSnapshot> cells, const QDateTime&, int, int) {
                std::vector<LightningCellSnapshot> snapshots(cells.begin(), cells.end());
                for (auto* panel : maps_) panel->setLightningCells(snapshots);
                if (alertCenter_) alertCenter_->ingestLightningCells(snapshots);
                refreshLayerBadges();
            });
    connect(glmSource_, &GlmSource::statusChanged, this, [this](const QString& status) {
        lightningStatus_ = status;
        updateUnifiedStatus();
    });
    connect(glmSource_, &GlmSource::requestFailed, this, [this](const QString& message) {
        lightningStatus_ = message;
        updateUnifiedStatus();
    });

    connect(retryButton_, &QToolButton::clicked, this, [this] {
        const auto session = activeSession();
        if (!session) return;
        retryButton_->hide();
        session->requestActive = true;
        if (session->historyRequested) {
            session->historyLoadStarted = true;
            requestRecentFor(selectedRadarId_, historyVolumeCount_);
        } else {
            requestLatestFor(selectedRadarId_);
        }
    });
    connect(cancelButton_, &QToolButton::clicked, this, [this] {
        const auto session = activeSession();
        cancelFor(selectedRadarId_);
        archiveSource_->cancel();
        if (session) {
            session->requestActive = false;
            session->playWhenHistoryReady = false;
        }
        for (auto* panel : maps_) panel->setLoading(false);
        loadingProgress_->hide();
        cancelButton_->hide();
    });

    const auto addShortcut = [this](const QKeySequence& key, auto action) {
        auto* shortcut = new QShortcut(key, this);
        connect(shortcut, &QShortcut::activated, this, action);
    };
    addShortcut(QKeySequence(Qt::Key_Space), [this] { if (playButton_->isEnabled()) playButton_->toggle(); });
    addShortcut(QKeySequence(Qt::Key_Left), [this] { previousButton_->click(); });
    addShortcut(QKeySequence(Qt::Key_Right), [this] { nextButton_->click(); });
    addShortcut(QKeySequence(Qt::Key_Home), [this] {
        const auto session = activeSession();
        if (!session || session->history.empty()) return;
        stopAnimation();
        session->followLatest = false;
        showFrame(0);
    });
    addShortcut(QKeySequence(Qt::Key_End), [this] {
        const auto session = activeSession();
        if (!session || session->history.empty()) return;
        session->followLatest = followLatestButton_->isChecked();
        showFrame(static_cast<int>(session->history.size()) - 1);
    });
    addShortcut(QKeySequence(Qt::Key_P), [this] {
        if (!map_) return;
        map_->setPinnedOverlayLocked(!map_->pinnedOverlayLocked());
        updateUnifiedStatus();
    });
    // Painted cards take no Qt focus, so Up/Down scroll the active panel's
    // pinned card whenever one overflows. Editing widgets keep their keys:
    // combos, spinners, sliders, and lists navigate natively when focused.
    const auto scrollActiveCard = [this](const int pixels) {
        if (!map_ || !map_->hasScrollablePinnedCard()) return;
        const auto* focused = QApplication::focusWidget();
        if (focused &&
            (qobject_cast<const QComboBox*>(focused) || qobject_cast<const QAbstractSpinBox*>(focused) ||
             qobject_cast<const QSlider*>(focused) || qobject_cast<const QListWidget*>(focused) ||
             qobject_cast<const QLineEdit*>(focused))) {
            return;
        }
        map_->scrollPinnedCard(pixels);
    };
    addShortcut(QKeySequence(Qt::Key_Up), [scrollActiveCard] { scrollActiveCard(60); });
    addShortcut(QKeySequence(Qt::Key_Down), [scrollActiveCard] { scrollActiveCard(-60); });
    addShortcut(QKeySequence::Undo, [this] {
        if (map_ && map_->canUndoView()) {
            map_->undoView();
            statusBar()->showMessage(QStringLiteral("View undo (%1 left)").arg(map_->viewBackSizeForUi()), 3000);
        }
    });
    addShortcut(QKeySequence::Redo, [this] {
        if (map_ && map_->canRedoView()) {
            map_->redoView();
            statusBar()->showMessage(QStringLiteral("View redo (%1 forward)").arg(map_->viewForwardSizeForUi()), 3000);
        }
    });
    connect(timeJumpEdit_, &QDateTimeEdit::editingFinished, this, [this] {
        const auto session = activeSession();
        if (!session || session->history.empty()) return;
        const auto target = timeJumpEdit_->dateTime();
        if (target <= timeJumpEdit_->minimumDateTime()) return; // special value
        int bestIndex = 0;
        qint64 bestDelta = std::numeric_limits<qint64>::max();
        for (std::size_t i = 0; i < session->history.size(); ++i) {
            const auto dt = session->history[i].dataTime;
            if (!dt.isValid()) continue;
            const auto delta = std::abs(dt.toSecsSinceEpoch() - target.toSecsSinceEpoch());
            if (delta < bestDelta) { bestDelta = delta; bestIndex = static_cast<int>(i); }
        }
        stopAnimation();
        session->followLatest = false;
        showFrame(bestIndex);
    });
    addShortcut(QKeySequence(Qt::Key_PageUp), [this] {
        tiltCombo_->setCurrentIndex(std::max(0, tiltCombo_->currentIndex() - 1));
    });
    addShortcut(QKeySequence(Qt::Key_PageDown), [this] {
        tiltCombo_->setCurrentIndex(std::min(tiltCombo_->count() - 1, tiltCombo_->currentIndex() + 1));
    });
    addShortcut(QKeySequence(Qt::Key_Plus), [this] { map_->zoomIn(); });
    addShortcut(QKeySequence(Qt::Key_Minus), [this] { map_->zoomOut(); });
    addShortcut(QKeySequence(Qt::Key_R), [this] { map_->recenterSelected(); });
    addShortcut(QKeySequence(Qt::Key_L), [this] { followLatestButton_->setChecked(true); });
    addShortcut(QKeySequence(Qt::Key_B), [this] { toggleFrameBookmark(); });
    addShortcut(QKeySequence(QStringLiteral("Ctrl+K")), [this] { showCommandPalette(); });
    // Products 1-9 take digit keys, the 10th takes 0 (GR-style).
    for (int product = 0; product < productCombo_->count() && product < 10; ++product) {
        const auto key = product < 9 ? Qt::Key_1 + product : Qt::Key_0;
        addShortcut(QKeySequence(key), [this, product] { productCombo_->setCurrentIndex(product); });
    }
    addShortcut(QKeySequence(QStringLiteral("?")), [this] {
        auto* dialog = new ShortcutHelpDialog(this);
        dialog->setModal(false);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    addShortcut(QKeySequence(Qt::Key_F1), [this] {
        auto* dialog = new ShortcutHelpDialog(this);
        dialog->setModal(false);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    addShortcut(QKeySequence(Qt::Key_Escape), [this] {
        if (map_) {
            if (!map_->infoCardRect().isEmpty()) map_->clearPinnedOverlay();
            else {
                map_->setMeasureMode(false);
                map_->setCrossSectionMode(false);
                if (measureButton_) measureButton_->setChecked(false);
                if (crossSectionButton_) crossSectionButton_->setChecked(false);
            }
        }
    });
    addShortcut(QKeySequence(Qt::Key_F11), [this] {
        if (maximizePanelButton_) maximizePanelButton_->toggle();
        else togglePanelMaximized();
    });

    restoreSettings();
    remotePlacefileUrls_ = QSettings().value(QStringLiteral("placefiles/urls")).toStringList();
    remotePlacefileUrls_.erase(
        std::remove_if(remotePlacefileUrls_.begin(), remotePlacefileUrls_.end(),
                       [](const QString& value) { return placefileUrlContainsCredentials(QUrl(value)); }),
        remotePlacefileUrls_.end());
    QSettings().setValue(QStringLiteral("placefiles/urls"), remotePlacefileUrls_);

    for (auto* panel : maps_) panel->setSites(model_->sites());
    if (model_->rowCount() > 0) {
        const auto primaryRadar = settings.value(
            QStringLiteral("lastRadar"), settings.value(QStringLiteral("panels/radar0"))).toString();
        auto row = chaseMode_ ? -1 : model_->rowForRadar(primaryRadar);
        if (row < 0) row = 0;
        radarSelected(model_->index(row, 0));
        if (chaseMode_) selectNearestChaseRadar();
    }
    for (const auto& sourceUrl : remotePlacefileUrls_) placefileSource_->addUrl(QUrl(sourceUrl));
    source_->requestCatalog();
    refreshTimer_->start(std::clamp(settings.value(QStringLiteral("network/radarRefreshSeconds"), 60).toInt(),
                                    30, 600) * 1000);
    overlaySource_->refresh();
    spcSource_->refresh();
    nhcSource_->refresh();
    if (wpcCheck_ && wpcCheck_->isChecked()) wpcSource_->refresh();
    hmsSource_->refresh();
    datSource_->refresh();
    // Heavy raster context stays opt-in: no fetch on startup when the
    // layer is off. Toggling the checkbox refreshes on demand.
    // setEnabled mirrors visibility so periodic timers never refetch a
    // hidden layer; refresh() itself no-ops while disabled.
    if (hrrrSource_) hrrrSource_->setEnabled(hrrrCheck_ && hrrrCheck_->isChecked());
    if (goesSource_) goesSource_->setEnabled(goesCheck_ && goesCheck_->isChecked());
    if (mosaicSource_) mosaicSource_->setEnabled(mosaicCheck_ && mosaicCheck_->isChecked());
    if (wpcSource_) wpcSource_->setEnabled(wpcCheck_ && wpcCheck_->isChecked());
    if (hrrrCheck_ && hrrrCheck_->isChecked()) hrrrSource_->refresh();
    if (goesCheck_ && goesCheck_->isChecked()) goesSource_->refresh();
    if (mosaicCheck_ && mosaicCheck_->isChecked()) mosaicSource_->refresh();
    metarSource_->refresh();
    overlayRefreshTimer_->start(std::clamp(settings.value(QStringLiteral("network/overlayRefreshSeconds"), 60).toInt(),
                                           30, 600) * 1000);
    glmSource_->configure(glmConfigFromSettings());
    glmSource_->start();
    // Weekly update discovery, 15 s after startup so launch stays fast.
    // Skipped in test mode (automated runs must not hit the network for
    // this); silent unless a newer build exists.
    if (!QStandardPaths::isTestModeEnabled()) {
        const auto lastCheck = settings.value(QStringLiteral("network/lastUpdateCheck"), 0);
        if (updateCheckDue(lastCheck.toLongLong(),
                           QDateTime::currentDateTimeUtc().toSecsSinceEpoch())) {
            QTimer::singleShot(15000, this, [this] { runUpdateCheck(true); });
        }
    }
    if (!restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray())) {
        if (const auto* screen = QGuiApplication::primaryScreen()) {
            const auto available = screen->availableGeometry();
            // Chase laptops are 1440p/4K now: use most of the screen instead of
            // a postage stamp. Small screens still clamp to a usable minimum.
            const bool large = available.width() >= 1400 || available.height() >= 850;
            const auto width = large
                ? std::clamp(static_cast<int>(available.width() * 0.90), 1100, 1800)
                : std::clamp(static_cast<int>(available.width() * 0.82), 900, 1180);
            const auto height = large
                ? std::clamp(static_cast<int>(available.height() * 0.88), 700, 1050)
                : std::clamp(static_cast<int>(available.height() * 0.84), 620, 780);
            resize(std::min(width, available.width()), std::min(height, available.height()));
        } else {
            resize(1024, 680);
        }
    }
    const auto dockState = settings.value(QStringLiteral("window/dockState")).toByteArray();
    if (!dockState.isEmpty()) restoreState(dockState, 1);
    const auto maximumDockWidth = std::max(220, width() - 420);
    pendingDockWidth_ = std::clamp(
        settings.value(QStringLiteral("window/controlDockWidth"), 272).toInt(),
        220, maximumDockWidth);
    settingsRestoreComplete_ = true;
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (pendingDockWidth_ <= 0 || !controlDock_) return;
    resizeDocks({controlDock_}, {pendingDockWidth_}, Qt::Horizontal);
    pendingDockWidth_ = -1;
}

void MainWindow::applyTheme(const AppTheme theme) {
    theme_ = theme;
    QGuiApplication::setPalette(appPalette(theme));
    qApp->setStyleSheet(appStylesheet(theme, fontScale_));
    if (mapGrid_ != nullptr) mapGrid_->setSpacing(theme == AppTheme::Prototype ? 6 : 4);
    const auto accent = appAccent(theme);
    for (auto* panel : maps_) {
        if (panel != nullptr) panel->setActiveBorderColor(accent);
    }
    update();
}

void MainWindow::applyFontScale(const double scale) {
    fontScale_ = std::clamp(scale, 0.8, 1.5);
    setHudFontScale(fontScale_);
    QFont appFont = QGuiApplication::font();
    appFont.setPointSizeF(std::max(1.0, uiBasePointSize_ * fontScale_));
    QGuiApplication::setFont(appFont);
    // Re-issue the theme sheet so the pinned chrome sizes (dock titles,
    // badges, tabs) follow the same scale as the app font and map HUD.
    qApp->setStyleSheet(appStylesheet(theme_, fontScale_));
    for (auto* panel : maps_) {
        if (panel != nullptr) panel->update();
    }
    update();
}

void MainWindow::buildUi() {
    setWindowTitle(QStringLiteral("CappedWeather - Level II Radar"));

    QFont uiFont = QGuiApplication::font();
    uiFont.setFamilies({QStringLiteral("IBM Plex Sans"), QStringLiteral("Segoe UI"),
                        QStringLiteral("Noto Sans"), QStringLiteral("DejaVu Sans")});
    QGuiApplication::setFont(uiFont);
    uiBasePointSize_ = uiFont.pointSizeF() > 0.0 ? uiFont.pointSizeF() : 9.0;
    QFont monoFont = uiFont;
    monoFont.setFamilies({QStringLiteral("IBM Plex Mono"), QStringLiteral("Cascadia Mono"),
                          QStringLiteral("Consolas"), QStringLiteral("monospace")});

    applyTheme(theme_);

    auto* mapHost = new QWidget(this);
    mapHost->setObjectName(QStringLiteral("mapHost"));
    mapHost_ = mapHost;
    auto* mapColumn = new QVBoxLayout(mapHost);
    mapColumn->setContentsMargins(0, 0, 0, 0);
    mapColumn->setSpacing(0);
    mapColumn_ = mapColumn;
    // GR-style product tabs above the map: short operational names on the
    // tab, full label + explainer in the tooltip. productCombo_ stays the
    // data owner; the tab bar is a visible face like the chip grid.
    productTabBar_ = new QTabBar(mapHost);
    productTabBar_->setObjectName(QStringLiteral("productTabBar"));
    productTabBar_->setAccessibleName(QStringLiteral("Radar product tabs"));
    productTabBar_->setUsesScrollButtons(true);
    productTabBar_->setExpanding(false);
    productTabBar_->setDocumentMode(true);
    for (const auto& product : productDescriptors()) {
        const int tab = productTabBar_->addTab(QString::fromUtf8(product.shortName.data()));
        productTabBar_->setTabToolTip(tab, productChipTooltip(product.kind));
        productTabBar_->setTabData(tab, static_cast<int>(product.kind));
    }
    productTabBar_->setCurrentIndex(0);
    connect(productTabBar_, &QTabBar::currentChanged, this, [this](const int index) {
        if (!productCombo_ || index < 0 || index >= productCombo_->count()) return;
        if (productCombo_->currentIndex() == index) return;
        productCombo_->setCurrentIndex(index);
    });
    mapColumn->addWidget(productTabBar_);
    auto* mapGridHost = new QWidget(mapHost);
    mapGridHost->setObjectName(QStringLiteral("mapGridHost"));
    mapGridHost_ = mapGridHost;
    mapGrid_ = new QGridLayout(mapGridHost);
    mapGrid_->setContentsMargins(0, 0, 0, 0);
    // Themed gutter (see applyTheme). This used to hardcode 4 here, which
    // silently overwrote the 6 px the Squall theme had just installed.
    mapGrid_->setSpacing(theme_ == AppTheme::Prototype ? 6 : 4);
    for (int panel = 0; panel < 4; ++panel) {
        auto* canvas = new RadarMapCanvas(mapGridHost);
        canvas->setObjectName(panel == 0 ? QStringLiteral("radarMap")
                                        : QStringLiteral("radarMapPanel%1").arg(panel + 1));
        maps_.push_back(canvas);
        panelRadarIds_.push_back({});
    }
    maps_.at(0)->setProduct(ProductKind::Reflectivity);
    maps_.at(1)->setProduct(ProductKind::Velocity);
    maps_.at(2)->setProduct(ProductKind::CorrelationCoefficient);
    maps_.at(3)->setProduct(ProductKind::DifferentialReflectivity);
    map_ = maps_.front();
    map_->setActivePanel(true);
    mapColumn->addWidget(mapGridHost, 1);
    setPanelLayout(0);
    setCentralWidget(mapHost);

    emptyStateHint_ = new QLabel(mapHost);
    emptyStateHint_->setObjectName(QStringLiteral("emptyStateHint"));
    emptyStateHint_->setText(QStringLiteral(
        "Welcome to CappedWeather — latest Level II in 3 steps:\n"
        "1. Pick a radar (search ID, city, or ★ favorites)   2. Keep Latest on   3. Turn on Warnings + Reports\n"
        "Chasing? Settings → chase position → nearest radar. Press ? for shortcuts."));
    emptyStateHint_->setAlignment(Qt::AlignCenter);
    emptyStateHint_->setWordWrap(true);
    emptyStateHint_->setAccessibleName(QStringLiteral("Getting started"));
    // Styling lives in the theme sheet. A per-widget setStyleSheet outranks the
    // application sheet, so the inline version pinned this card to Squall colors
    // forever and the theme rule was dead.
    emptyStateHint_->raise();
    emptyStateHint_->show();

    offlineBanner_ = new QLabel(mapHost);
    offlineBanner_->setObjectName(QStringLiteral("offlineBanner"));
    offlineBanner_->setText(QStringLiteral("OFFLINE — showing cached volumes + basemap"));
    offlineBanner_->setAlignment(Qt::AlignCenter);
    offlineBanner_->setAccessibleName(QStringLiteral("Offline status"));
    offlineBanner_->hide();

    controlDock_ = new QDockWidget(QStringLiteral("RADAR"), this);
    controlDock_->setObjectName(QStringLiteral("controlDock"));
    controlDock_->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetClosable |
                              QDockWidget::DockWidgetFloatable);
    controlDock_->setMinimumWidth(300);
    controlDock_->setAccessibleName(QStringLiteral("Radar controls"));
    controlDock_->setAccessibleDescription(
        QStringLiteral("Station, product, layers, view and tools. Close it to maximize map."));
    auto* controlScroll = new QScrollArea(controlDock_);
    controlScroll->setWidgetResizable(true);
    controlScroll->setFrameShape(QFrame::NoFrame);
    controlScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* controlBody = new QWidget(controlScroll);
    controlBody->setObjectName(QStringLiteral("dockBody"));
    auto* controlLayout = new QVBoxLayout(controlBody);
    controlLayout->setContentsMargins(12, 8, 12, 12);
    controlLayout->setSpacing(4);
    const auto makeGroup = [this](QVBoxLayout* pageLayout, const QString& title,
                              const QString& key) {
        auto* page = pageLayout->parentWidget();
        auto* header = new QToolButton(page);
        header->setObjectName(QStringLiteral("groupHeader"));
        header->setText(title);
        header->setCheckable(true);
        header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        auto* body = new QWidget(page);
        auto* bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(0, 2, 0, 8);
        bodyLayout->setSpacing(5);
        pageLayout->addWidget(header);
        pageLayout->addWidget(body);
        const bool collapsed =
            QSettings().value(QStringLiteral("ui/collapsed/") + key, false).toBool();
        header->setChecked(!collapsed);
        header->setArrowType(header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        body->setVisible(!collapsed);
        connect(header, &QToolButton::toggled, this, [header, body, key](bool expanded) {
            header->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
            body->setVisible(expanded);
            QSettings().setValue(QStringLiteral("ui/collapsed/") + key, !expanded);
        });
        return bodyLayout;
    };
    const auto makeBadge = [controlBody](const QString& name) {
        auto* badge = new QLabel(QStringLiteral("–"), controlBody);
        badge->setObjectName(name);
        // The stylesheets target this property, not an object name: the badges
        // are named warningsBadge/reportsBadge/..., so a `QLabel#layerBadge`
        // rule could never match and they rendered as full-brightness body
        // text - louder than the checkbox label they belong to.
        badge->setProperty("layerBadge", true);
        badge->setAlignment(Qt::AlignCenter);
        return badge;
    };
    // A QComboBox sizes itself to its *longest item*, so a label like
    // "Severe (warnings only, default)" or "Native operational palette" sets a
    // hard minimum for the whole dock layout. The scroll area hides its
    // horizontal scrollbar and cannot shrink below that minimum, so everything
    // to the right was silently clipped. Pin these to a short contents length
    // and let the row's expanding policy hand them the leftover width; the
    // popup still opens at full item width.
    const auto makeShrinkableCombo = [](QComboBox* combo, const int characters) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(characters);
        combo->setMinimumWidth(0);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return combo;
    };

    // Pinned station status card: selected station + data health stay visible
    // even when every group below is collapsed.
    auto* stationCard = new QFrame(controlBody);
    stationCard->setObjectName(QStringLiteral("stationCard"));
    auto* stationCardLayout = new QVBoxLayout(stationCard);
    stationCardLayout->setContentsMargins(10, 8, 10, 8);
    stationCardLayout->setSpacing(3);
    controlLayout->addWidget(stationCard);
    stationSummaryLabel_ = new QLabel(QStringLiteral("Select a radar"), stationCard);
    stationSummaryLabel_->setObjectName(QStringLiteral("section"));
    stationSummaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stationSummaryLabel_->setMinimumWidth(0);
    stationSummaryLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    stationCardLayout->addWidget(stationSummaryLabel_);
    auto* healthRow = new QHBoxLayout();
    healthRow->setObjectName(QStringLiteral("healthRow"));
    healthDot_ = new QLabel(stationCard);
    healthDot_->setObjectName(QStringLiteral("healthDot"));
    healthDot_->setFixedSize(12, 12);
    healthDot_->setToolTip(QStringLiteral("Radar data health"));
    healthRow->addWidget(healthDot_);
    healthLabel_ = new QLabel(QStringLiteral("Unknown"), stationCard);
    healthLabel_->setObjectName(QStringLiteral("healthLabel"));
    healthLabel_->setToolTip(QStringLiteral("Reflects whether real Level II chunks are arriving for the selected radar"));
    healthRow->addWidget(healthLabel_, 1);
    stationCardLayout->addLayout(healthRow);
    setRadarHealth(RadarHealthState::Unknown, QStringLiteral("Pick a station to begin"));
    statusLabel_ = new QLabel(controlBody);
    statusLabel_->setObjectName(QStringLiteral("section"));
    statusLabel_->hide();
    controlLayout->addWidget(statusLabel_);

    // Tabbed sidebar: one long scrolling column became four short ones, so
    // the dock stops scrolling on a laptop window. The pinned station card
    // above stays visible on every tab; groups keep their collapse state.
    sidebarTabs_ = new QTabWidget(controlBody);
    sidebarTabs_->setObjectName(QStringLiteral("sidebarTabs"));
    QVBoxLayout* radarPageLayout = nullptr;
    QVBoxLayout* layersPageLayout = nullptr;
    QVBoxLayout* displayPageLayout = nullptr;
    QVBoxLayout* alertsPageLayout = nullptr;
    const auto makeTabPage = [this, controlBody](const QString& title, QVBoxLayout*& pageLayout) {
        auto* page = new QWidget(controlBody);
        // Same background as the old flat body; the theme paints #dockBody.
        page->setObjectName(QStringLiteral("dockBody"));
        pageLayout = new QVBoxLayout(page);
        pageLayout->setContentsMargins(0, 4, 0, 0);
        pageLayout->setSpacing(4);
        sidebarTabs_->addTab(page, title);
    };
    makeTabPage(QStringLiteral("Radar"), radarPageLayout);
    makeTabPage(QStringLiteral("Layers"), layersPageLayout);
    makeTabPage(QStringLiteral("Display"), displayPageLayout);
    makeTabPage(QStringLiteral("Alerts"), alertsPageLayout);
    controlLayout->addWidget(sidebarTabs_, 1);
    connect(sidebarTabs_, &QTabWidget::currentChanged, this, [this](int index) {
        QSettings().setValue(QStringLiteral("ui/sidebarTab"), index);
    });

    auto* radarGroup = makeGroup(radarPageLayout, QStringLiteral("Radar"), QStringLiteral("radar"));
    auto* stationRow = new QHBoxLayout();
    stationRow->setSpacing(4);
    stationCombo_ = new QComboBox(controlBody);
    stationCombo_->setObjectName(QStringLiteral("stationCombo"));
    stationCombo_->setEditable(true);
    stationCombo_->setInsertPolicy(QComboBox::NoInsert);
    // A 24-character minimum plus AdjustToMinimumContentsLengthWithIcon forced
    // this combo to ~24 chars wide, which dragged the whole dock body past the
    // dock's own width. The scroll area hides its horizontal scrollbar, so
    // every row to the right of it silently got clipped: "Clear" lost its last
    // letter, the warning filter lost its right edge, and the opacity slider
    // handles were sliced in half. Let the expanding size policy fill the row
    // and keep only a small floor so the field never collapses to nothing.
    stationCombo_->setMinimumContentsLength(6);
    stationCombo_->setMinimumWidth(0);
    stationCombo_->lineEdit()->setPlaceholderText(QStringLiteral("Find radar, city, or state…"));
    stationCombo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    stationRow->addWidget(stationCombo_, 1);
    favoriteButton_ = new QToolButton(controlBody);
    favoriteButton_->setObjectName(QStringLiteral("favoriteRadarButton"));
    favoriteButton_->setText(QStringLiteral("☆"));
    favoriteButton_->setMinimumWidth(0);
    favoriteButton_->setCheckable(true);
    favoriteButton_->setToolTip(QStringLiteral("Favorite selected radar"));
    stationRow->addWidget(favoriteButton_);
    radarGroup->addLayout(stationRow);

    auto* productGroup = makeGroup(radarPageLayout, QStringLiteral("Product and tilt"), QStringLiteral("product"));
    // The combo stays the data owner (logic, persistence, tests address it);
    // the chip grid is its visible face. It is hidden, never removed.
    productCombo_ = new QComboBox(controlBody);
    productCombo_->setObjectName(QStringLiteral("productCombo"));
    for (const auto& product : productDescriptors()) {
        productCombo_->addItem(QString::fromUtf8(product.label.data()), static_cast<int>(product.kind));
    }
    productCombo_->hide();
    // Spells out the selected product in full. The chips carry the standard
    // 3-5 letter operational abbreviations, which is what fits two columns in
    // a 320 px dock; without this line the user had no readable full name
    // anywhere in the panel.
    activeProductLabel_ = new QLabel(controlBody);
    activeProductLabel_->setObjectName(QStringLiteral("activeProductLabel"));
    productGroup->addWidget(activeProductLabel_);
    auto* chipGrid = new QGridLayout();
    chipGrid->setSpacing(5);
    chipGrid->setObjectName(QStringLiteral("productChipGrid"));
    int chipRow = 0;
    int chipColumn = 0;
    for (const auto& product : productDescriptors()) {
        const auto kind = product.kind;
        auto* chip = new QToolButton(controlBody);
        chip->setObjectName(QStringLiteral("productChip"));
        chip->setText(QString::fromUtf8(product.shortName.data()));
        chip->setAccessibleName(QString::fromUtf8(product.label.data()));
        chip->setIcon(productChipIcon(kind));
        chip->setIconSize(QSize(14, 14));
        chip->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        chip->setToolTip(productChipTooltip(kind));
        chip->setCheckable(true);
        chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        chip->setProperty("productKind", static_cast<int>(kind));
        connect(chip, &QToolButton::clicked, this, [this, kind] {
            const auto index = productCombo_->findData(static_cast<int>(kind));
            if (index >= 0) productCombo_->setCurrentIndex(index);
        });
        chipGrid->addWidget(chip, chipRow, chipColumn);
        productChips_.push_back(chip);
        if (++chipColumn > 1) {
            chipColumn = 0;
            ++chipRow;
        }
    }
    productGroup->addLayout(chipGrid);
    connect(productCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { syncProductChips(); });
    // Tilt stepper + expandable tilt grid. tiltCombo_ stays the data owner.
    tiltCombo_ = new QComboBox(controlBody);
    tiltCombo_->setObjectName(QStringLiteral("tiltCombo"));
    tiltCombo_->addItem(QStringLiteral("Latest available tilt"));
    tiltCombo_->setEnabled(false);
    tiltCombo_->hide();
    auto* tiltStepper = new QHBoxLayout();
    tiltStepper->setSpacing(5);
    tiltMinus_ = new QToolButton(controlBody);
    tiltMinus_->setObjectName(QStringLiteral("tiltMinusButton"));
    tiltMinus_->setText(QStringLiteral("−"));
    tiltMinus_->setToolTip(QStringLiteral("Previous tilt (PgUp)"));
    tiltPlus_ = new QToolButton(controlBody);
    tiltPlus_->setObjectName(QStringLiteral("tiltPlusButton"));
    tiltPlus_->setText(QStringLiteral("+"));
    tiltPlus_->setToolTip(QStringLiteral("Next tilt (PgDn)"));
    tiltValueButton_ = new QToolButton(controlBody);
    tiltValueButton_->setObjectName(QStringLiteral("tiltValueButton"));
    tiltValueButton_->setToolTip(QStringLiteral("Click for the full tilt list (PgUp/PgDn steps)"));
    tiltValueButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    tiltStepper->addWidget(tiltMinus_);
    tiltStepper->addWidget(tiltValueButton_, 1);
    tiltStepper->addWidget(tiltPlus_);
    productGroup->addLayout(tiltStepper);
    tiltGridBox_ = new QWidget(controlBody);
    tiltGridBox_->setObjectName(QStringLiteral("tiltGrid"));
    auto* tiltGridLayout = new QGridLayout(tiltGridBox_);
    tiltGridLayout->setContentsMargins(0, 0, 0, 0);
    tiltGridLayout->setSpacing(4);
    productGroup->addWidget(tiltGridBox_);
    tiltGridBox_->hide();
    connect(tiltMinus_, &QToolButton::clicked, this, [this] {
        if (tiltCombo_->isEnabled() && tiltCombo_->currentIndex() > 0)
            tiltCombo_->setCurrentIndex(tiltCombo_->currentIndex() - 1);
    });
    connect(tiltPlus_, &QToolButton::clicked, this, [this] {
        if (tiltCombo_->isEnabled() && tiltCombo_->currentIndex() + 1 < tiltCombo_->count())
            tiltCombo_->setCurrentIndex(tiltCombo_->currentIndex() + 1);
    });
    connect(tiltValueButton_, &QToolButton::clicked, this, [this] {
        tiltGridBox_->setVisible(!tiltGridBox_->isVisible());
    });
    connect(tiltCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { rebuildTiltGrid(); });
    syncProductChips();
    // Velocity processing only applies to the Velocity product, so its
    // controls live inside the product group and appear contextually.
    velocityBox_ = new QWidget(controlBody);
    velocityBox_->setObjectName(QStringLiteral("velocityBox"));
    auto* velocityBoxLayout = new QVBoxLayout(velocityBox_);
    velocityBoxLayout->setContentsMargins(0, 0, 0, 0);
    velocityBoxLayout->setSpacing(4);
    auto* velocityCaption = new QLabel(QStringLiteral("Velocity processing"), controlBody);
    velocityCaption->setObjectName(QStringLiteral("groupCaption"));
    velocityBoxLayout->addWidget(velocityCaption);
    productGroup->addWidget(velocityBox_);
    velocityBox_->hide();
    // CAPPI altitude selector: same contextual pattern as the velocity box,
    // visible only while the active panel views CAPPI. The height is a
    // global MSL setting (the derived field lives on the shared chunk),
    // so changing it re-derives histories in the background.
    cappiBox_ = new QWidget(controlBody);
    cappiBox_->setObjectName(QStringLiteral("cappiBox"));
    auto* cappiBoxLayout = new QVBoxLayout(cappiBox_);
    cappiBoxLayout->setContentsMargins(0, 0, 0, 0);
    cappiBoxLayout->setSpacing(4);
    auto* cappiCaption = new QLabel(QStringLiteral("CAPPI height (MSL)"), controlBody);
    cappiCaption->setObjectName(QStringLiteral("groupCaption"));
    cappiBoxLayout->addWidget(cappiCaption);
    cappiHeightCombo_ = new QComboBox(controlBody);
    cappiHeightCombo_->setObjectName(QStringLiteral("cappiHeightCombo"));
    cappiHeightCombo_->addItem(QStringLiteral("2 km"), 2000);
    cappiHeightCombo_->addItem(QStringLiteral("3 km"), 3000);
    cappiHeightCombo_->addItem(QStringLiteral("4 km"), 4000);
    cappiHeightCombo_->addItem(QStringLiteral("5 km"), 5000);
    cappiHeightCombo_->addItem(QStringLiteral("7 km"), 7000);
    cappiHeightCombo_->setToolTip(QStringLiteral("Constant altitude, meters above sea level. Below the lowest beam shows the lowest tilt; above the scan top shows no data."));
    cappiBoxLayout->addWidget(cappiHeightCombo_);
    productGroup->addWidget(cappiBox_);
    cappiBox_->hide();
    connect(cappiHeightCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](const int index) {
                if (index >= 0 && cappiHeightCombo_->itemData(index).isValid())
                    setCappiHeightM(cappiHeightCombo_->itemData(index).toDouble());
            });

    auto* layersGroup = makeGroup(layersPageLayout, QStringLiteral("Layers"), QStringLiteral("layers"));
    auto* displayGroup = makeGroup(displayPageLayout, QStringLiteral("Display"), QStringLiteral("display"));
    auto* alertsGroup = makeGroup(alertsPageLayout, QStringLiteral("Alerts"), QStringLiteral("alerts"));
    // Warning inbox: the sorted worklist for the 181-warning days. Click a
    // row to fly the active panel to the polygon and pin its card; hovering
    // a row outlines the polygon on the map. Populated by refreshWarningList
    // from the overlaysReady snapshot.
    auto* inboxCaption = new QLabel(QStringLiteral("Active warnings"), controlBody);
    inboxCaption->setObjectName(QStringLiteral("groupCaption"));
    alertsGroup->addWidget(inboxCaption);
    warningList_ = new QListWidget(controlBody);
    warningList_->setObjectName(QStringLiteral("warningList"));
    warningList_->setMinimumHeight(120);
    warningList_->setMaximumHeight(220);
    warningList_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::MinimumExpanding);
    warningList_->setMouseTracking(true);
    warningList_->viewport()->setMouseTracking(true);
    warningList_->viewport()->installEventFilter(this);
    warningList_->setToolTip(QStringLiteral("Warnings sorted by severity, then newest. Click to locate, hover to highlight."));
    alertsGroup->addWidget(warningList_);
    connect(warningList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item || !map_) return;
        map_->focusWarning(item->data(Qt::UserRole).toInt());
    });
    connect(warningList_, &QListWidget::itemEntered, this, [this](QListWidgetItem* item) {
        if (!map_) return;
        map_->setHighlightedWarning(item ? item->data(Qt::UserRole).toInt() : -1);
    });
    auto* scopeRow = new QHBoxLayout();
    auto* scopeLabel = new QLabel(QStringLiteral("Show layers on"), controlBody);
    scopeCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 9);
    scopeCombo_->setObjectName(QStringLiteral("scopeCombo"));
    scopeCombo_->addItems({QStringLiteral("All panels"), QStringLiteral("Active panel only")});
    scopeCombo_->setToolTip(QStringLiteral("Whether layer toggles below drive every panel or just the active one"));
    scopeRow->addWidget(scopeLabel);
    scopeRow->addWidget(scopeCombo_, 1);
    layersGroup->addLayout(scopeRow);
    connect(scopeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings().setValue(QStringLiteral("ui/layerScope"), scopeCombo_->currentIndex());
        refreshScopeVisibility();
    });
    // One row per layer: toggle + live count badge. The checkboxes stay the
    // data owners (logic, persistence, tests address them).
    const auto makeLayerRow = [controlBody, layersGroup, makeBadge](
                                  QCheckBox*& check, const QString& name, const QString& object,
                                  const QString& sub, QLabel*& badge, const QString& badgeName,
                                  bool checked, const QString& tip) {
        auto* row = new QHBoxLayout();
        row->setSpacing(8);
        check = new QCheckBox(name, controlBody);
        check->setObjectName(object);
        check->setChecked(checked);
        if (!tip.isEmpty()) check->setToolTip(tip);
        check->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        row->addWidget(check, 1);
        badge = makeBadge(badgeName);
        row->addWidget(badge);
        layersGroup->addLayout(row);
        if (!sub.isEmpty()) {
            auto* subLabel = new QLabel(sub, controlBody);
            subLabel->setObjectName(QStringLiteral("layerSub"));
            layersGroup->addWidget(subLabel);
        }
    };
    makeLayerRow(warningsCheck_, QStringLiteral("Warnings"), QStringLiteral("warningsCheck"),
                 QStringLiteral("Tornado, severe, flash flood"), warningsBadge_,
                 QStringLiteral("warningsBadge"), true, {});
    makeLayerRow(reportsCheck_, QStringLiteral("Storm reports"), QStringLiteral("reportsCheck"),
                 QStringLiteral("Tornado, hail, wind, rolling 24 h"), reportsBadge_,
                 QStringLiteral("reportsBadge"), true, {});
    makeLayerRow(lightningCheck_, QStringLiteral("GLM lightning jumps"),
                 QStringLiteral("lightningCheck"), QStringLiteral("Live GOES-18/19 jump cells"),
                 lightningBadge_, QStringLiteral("lightningBadge"), true,
                 QStringLiteral("Live GOES-18/19 total-lightning jump cells"));
    makeLayerRow(lightningFusionCheck_, QStringLiteral("Radar fusion"),
                 QStringLiteral("lightningFusionCheck"),
                 QStringLiteral("Jumps matched to reflectivity objects"), fusionBadge_,
                 QStringLiteral("fusionBadge"), true,
                 QStringLiteral("Associate GLM jumps with reflectivity objects and azimuthal shear"));
    makeLayerRow(shearCheck_, QStringLiteral("Rotation / shear"),
                 QStringLiteral("shearCheck"),
                 QStringLiteral("Azimuthal-shear objects, lightning not required"), shearBadge_,
                 QStringLiteral("shearBadge"), true,
                 QStringLiteral("Thresholded rotation couplets from Level II velocity (pink = rotating)"));
    makeLayerRow(tvsCheck_, QStringLiteral("TVS / meso markers"),
                 QStringLiteral("tvsCheck"),
                 QStringLiteral("NSSL-style couplet + depth tracking"), tvsBadge_,
                 QStringLiteral("tvsBadge"), true,
                 QStringLiteral("Tornado-vortex and mesocyclone markers from gate-to-gate couplets with vertical and time continuity (red triangle = TVS, orange diamond = meso)"));
    makeLayerRow(hailCoreCheck_, QStringLiteral("Hail cores (VIL density)"),
                 QStringLiteral("hailCoreCheck"),
                 QStringLiteral("VIL density guidance, size ranges not diameters"), hailCoreBadge_,
                 QStringLiteral("hailCoreBadge"), true,
                 QStringLiteral("Hail guidance from VIL divided by echo-top height (3.5 severe possible, 4.0 likely, 4.5 significant). Correlates with hail size, never measures a diameter. Per-storm swath footprints accumulate along tracked storms and export in the frame KML."));
    makeLayerRow(zdrColumnCheck_, QStringLiteral("ZDR columns (updraft)"),
                 QStringLiteral("zdrColumnCheck"),
                 QStringLiteral("Dual-pol updraft proxy, guidance only"), zdrColumnBadge_,
                 QStringLiteral("zdrColumnBadge"), true,
                 QStringLiteral("ZDR columns mark strong updrafts lofting big drops (ZDR 1+ dB in 40+ dBZ over 1.5+ km on 2+ tilts). No columns on single-pol volumes. Guidance only, never a hail size."));
    makeLayerRow(tbssCheck_, QStringLiteral("Hail spike (TBSS)"),
                 QStringLiteral("tbssCheck"),
                 QStringLiteral("Down-radial weak-echo spike, guidance only"), tbssBadge_,
                 QStringLiteral("tbssBadge"), true,
                 QStringLiteral("Three-body scatter spikes behind 60+ dBZ cores: weak echo running 4+ km downrange on 3+ adjacent rays. Large hail is likely inside the core. Guidance only, never a size."));
    makeLayerRow(tdsCheck_, QStringLiteral("Debris signature (TDS)"),
                 QStringLiteral("tdsCheck"),
                 QStringLiteral("CC drop at a live couplet, persisted"), tdsBadge_,
                 QStringLiteral("tdsBadge"), true,
                 QStringLiteral("Polarimetric debris confirmation: low correlation coefficient collocated with a rotation couplet, shown only after repeating across volumes. Confirms lofted debris, never predicts."));
    makeLayerRow(placefilesCheck_, QStringLiteral("GR placefiles"), QStringLiteral("placefilesCheck"),
                 QStringLiteral("Chaser and spotter feeds"), placefilesBadge_,
                 QStringLiteral("placefilesBadge"), true,
                 QStringLiteral("Show loaded GR-compatible placefile markers and boundaries"));
    makeLayerRow(spcOutlookCheck_, QStringLiteral("SPC outlook"), QStringLiteral("spcOutlookCheck"),
                 QStringLiteral("Day 1 + 2 categorical risk"), spcOutlookBadge_,
                 QStringLiteral("spcOutlookBadge"), true,
                 QStringLiteral("Storm Prediction Center Day 1 and Day 2 categorical outlooks in official colors. Context, not a warning."));
    makeLayerRow(spcFireCheck_, QStringLiteral("SPC fire weather"), QStringLiteral("spcFireCheck"),
                 QStringLiteral("Day 1 + 2 Elevated/Critical risk"), spcFireBadge_,
                 QStringLiteral("spcFireBadge"), true,
                 QStringLiteral("Storm Prediction Center Day 1 and Day 2 fire-weather outlooks (DryT + WindRH) in official orange colors. Context, not a warning."));
    makeLayerRow(nhcCheck_, QStringLiteral("NHC cyclones"), QStringLiteral("nhcCheck"),
                 QStringLiteral("Active cones + forecast tracks"), nhcBadge_,
                 QStringLiteral("nhcBadge"), true,
                 QStringLiteral("National Hurricane Center active tropical cyclones: forecast cone plus track line. Hurricane watches/warnings already arrive through NWS alerts."));
    makeLayerRow(wpcCheck_, QStringLiteral("WPC rainfall"), QStringLiteral("wpcCheck"),
                 QStringLiteral("Day 1-3 excessive rainfall risk"), wpcBadge_,
                 QStringLiteral("wpcBadge"), true,
                 QStringLiteral("Weather Prediction Center Day 1-3 excessive rainfall outlooks in official colors (Marginal green, Slight yellow, Moderate red, High pink). Flash-flood guidance context, not a warning."));
    makeLayerRow(hmsCheck_, QStringLiteral("HMS fire + smoke"), QStringLiteral("hmsCheck"),
                 QStringLiteral("Daily detections + plumes"), hmsBadge_,
                 QStringLiteral("hmsBadge"), true,
                 QStringLiteral("NOAA Hazard Mapping System: daily fire detections (satellite, FRP) plus smoke polygons in official density colors (light green, medium yellow, heavy red). Satellite analysis context, not a warning."));
    makeLayerRow(datCheck_, QStringLiteral("DAT surveys"), QStringLiteral("datCheck"),
                 QStringLiteral("Tornado paths, last 90 days"), datBadge_,
                 QStringLiteral("datBadge"), true,
                 QStringLiteral("NWS Damage Assessment Toolkit survey centerlines colored by EF rating (app severity ramp). Post-event ground truth, never a forecast."));
    makeLayerRow(hrrrCheck_, QStringLiteral("HRRR simulated"), QStringLiteral("hrrrCheck"),
                 QStringLiteral("Model reflectivity under echo"), hrrrBadge_,
                 QStringLiteral("hrrrBadge"), true,
                 QStringLiteral("HRRR composite reflectivity for the latest analysis, painted under live echo in echo colors at reduced alpha. Model guidance with its valid hour on display, never observed echo."));
    {
        // Lead picker directly under its layer row: analysis plus same-cycle
        // forecast steps through the identical subset path. The legend chip
        // always shows the frame's valid hour, so model runs never read as now.
        auto* hrrrLeadRow = new QHBoxLayout();
        hrrrLeadRow->setSpacing(8);
        auto* hrrrLeadLabel = new QLabel(QStringLiteral("Valid"), controlBody);
        hrrrLeadCombo_ = new QComboBox(controlBody);
        hrrrLeadCombo_->setObjectName(QStringLiteral("hrrrLeadCombo"));
        hrrrLeadCombo_->addItem(QStringLiteral("analysis"), 0);
        hrrrLeadCombo_->addItem(QStringLiteral("+1 h"), 1);
        hrrrLeadCombo_->addItem(QStringLiteral("+2 h"), 2);
        hrrrLeadCombo_->addItem(QStringLiteral("+3 h"), 3);
        hrrrLeadCombo_->addItem(QStringLiteral("+6 h"), 6);
        hrrrLeadCombo_->addItem(QStringLiteral("+12 h"), 12);
        hrrrLeadCombo_->setToolTip(QStringLiteral("HRRR valid time. Refetches on change."));
        hrrrLeadRow->addWidget(hrrrLeadLabel);
        hrrrLeadRow->addWidget(hrrrLeadCombo_, 1);
        layersGroup->addLayout(hrrrLeadRow);
        connect(hrrrLeadCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (!hrrrSource_ || index < 0) return;
            hrrrSource_->setLeadHours(hrrrLeadCombo_->itemData(index).toInt());
        });
    }
    makeLayerRow(goesCheck_, QStringLiteral("GOES infrared"), QStringLiteral("goesCheck"),
                 QStringLiteral("Cloud tops under echo"), goesBadge_,
                 QStringLiteral("goesBadge"), true,
                 QStringLiteral("GOES ABI infrared brightness temperature under live echo in grayscale (cold white). Observed context with its scan time on display."));
    {
        // Channel picker lives directly under its layer row: clean IR (13),
        // upper water vapor (8), shortwave IR (7). Visible channels stay out
        // (file size plus a solar path the IR painter does not need).
        auto* goesChannelRow = new QHBoxLayout();
        goesChannelRow->setSpacing(8);
        auto* goesChannelLabel = new QLabel(QStringLiteral("Band"), controlBody);
        goesChannelCombo_ = new QComboBox(controlBody);
        goesChannelCombo_->setObjectName(QStringLiteral("goesChannelCombo"));
        goesChannelCombo_->addItem(QStringLiteral("13 clean IR"), 13);
        goesChannelCombo_->addItem(QStringLiteral("8 upper water vapor"), 8);
        goesChannelCombo_->addItem(QStringLiteral("7 shortwave IR"), 7);
        goesChannelCombo_->setToolTip(QStringLiteral("GOES ABI infrared band. Refetches on change."));
        goesChannelRow->addWidget(goesChannelLabel);
        goesChannelRow->addWidget(goesChannelCombo_, 1);
        layersGroup->addLayout(goesChannelRow);
        connect(goesChannelCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (!goesSource_ || index < 0) return;
            goesSource_->setChannel(goesChannelCombo_->itemData(index).toInt());
        });
    }
    makeLayerRow(mosaicCheck_, QStringLiteral("National mosaic"), QStringLiteral("mosaicCheck"),
                 QStringLiteral("IEM N0Q under echo"), mosaicBadge_,
                 QStringLiteral("mosaicBadge"), true,
                 QStringLiteral("IEM NEXRAD national reflectivity mosaic under live echo in native colors (near-black stays out). Observed context with its scan time on display."));
    makeLayerRow(mcdCheck_, QStringLiteral("SPC discussions"), QStringLiteral("mcdCheck"),
                 QStringLiteral("Active mesoscale discussions"), mcdBadge_,
                 QStringLiteral("mcdBadge"), true,
                 QStringLiteral("Active SPC mesoscale discussions with watch probability. Tornado and severe watches already arrive through NWS alerts."));
    makeLayerRow(metarCheck_, QStringLiteral("METAR stations"), QStringLiteral("metarCheck"),
                 QStringLiteral("Surface temp/dew/wind near the radar"), metarBadge_,
                 QStringLiteral("metarBadge"), true,
                 QStringLiteral("Nearby METAR surface observations: temp/dew markers colored by flight category, full wind and age on click. Dotted outer rings show experimental precip type (snow/mix/rain) where a melting level is measured."));
    auto* placefileRow = new QHBoxLayout();
    placefileRow->setSpacing(4);
    // Share the row evenly and allow shrinking. These three default to their
    // sizeHint, so a narrow dock clipped the last one.
    const auto makeRowButton = [controlBody](const QString& text, const QString& object,
                                             const QString& tip) {
        auto* button = new QToolButton(controlBody);
        button->setObjectName(object);
        button->setText(text);
        button->setToolTip(tip);
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return button;
    };
    addPlacefileButton_ = makeRowButton(QStringLiteral("File…"),
                                        QStringLiteral("addPlacefileButton"),
                                        QStringLiteral("Open a local GR placefile"));
    placefileRow->addWidget(addPlacefileButton_);
    addPlacefileUrlButton_ = makeRowButton(QStringLiteral("URL…"),
                                           QStringLiteral("addPlacefileUrlButton"),
                                           QStringLiteral("Fetch a GR placefile URL with automatic refresh"));
    placefileRow->addWidget(addPlacefileUrlButton_);
    clearPlacefilesButton_ = makeRowButton(QStringLiteral("Clear"),
                                          QStringLiteral("clearPlacefilesButton"),
                                          QStringLiteral("Remove all loaded placefiles"));
    clearPlacefilesButton_->setEnabled(false);
    placefileRow->addWidget(clearPlacefilesButton_);
    layersGroup->addLayout(placefileRow);

    proximityFilterCheck_ = new QCheckBox(QStringLiteral("Filter warnings to selected radar / chase point"), controlBody);
    proximityFilterCheck_->setObjectName(QStringLiteral("proximityFilterCheck"));
    proximityFilterCheck_->setToolTip(QStringLiteral("Hide warnings outside the radius below, on screen and in alerts"));
    // Added to the layout later, inside the notify block below.
    auto* proximityRow = new QHBoxLayout();
    auto* proximityLabel = new QLabel(QStringLiteral("Proximity radius"), controlBody);
    proximityFilterRadius_ = new QDoubleSpinBox(controlBody);
    proximityFilterRadius_->setRange(10.0, 1500.0);
    proximityFilterRadius_->setSuffix(QStringLiteral(" km"));
    proximityFilterRadius_->setSingleStep(10.0);
    proximityFilterRadius_->setValue(200.0);
    proximityFilterRadius_->setEnabled(false);
    // Spin boxes size to their widest representable value ("1500.0 km"), which
    // is wide enough to push the label off a narrow dock row. An explicit
    // minimum width of 0 lets the row layout compress them instead.
    proximityFilterRadius_->setMinimumWidth(0);
    proximityFilterRadius_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    proximityRow->addWidget(proximityLabel);
    proximityRow->addWidget(proximityFilterRadius_, 1);
    // Added to the layout later, inside the notify block below.
    connect(proximityFilterCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        proximityFilterRadius_->setEnabled(enabled);
        pushProximityFilterToCanvases();
    });
    connect(proximityFilterRadius_, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { pushProximityFilterToCanvases(); });

    // Per-panel overlay overrides. The global layer rows above remain the
    // default for every panel. This box only appears when the scope selector
    // is set to "Active panel only"; editing here freezes the active panel's
    // visibility state until "Use global" clears it.
    perPanelBox_ = new QWidget(controlBody);
    perPanelBox_->setObjectName(QStringLiteral("perPanelBox"));
    auto* perPanelLayout = new QVBoxLayout(perPanelBox_);
    perPanelLayout->setContentsMargins(0, 0, 0, 0);
    perPanelLayout->setSpacing(4);
    layersGroup->addWidget(perPanelBox_);
    activePanelOverlayLabel_ = new QLabel(QStringLiteral("(no panel)"), controlBody);
    activePanelOverlayLabel_->setObjectName(QStringLiteral("activePanelOverlayLabel"));
    activePanelOverlayLabel_->setToolTip(
        QStringLiteral("Click a panel first; these controls then act on the active panel only."));
    perPanelLayout->addWidget(activePanelOverlayLabel_);
    activePanelWarnings_ = new QCheckBox(QStringLiteral("Warnings"), controlBody);
    activePanelReports_ = new QCheckBox(QStringLiteral("Storm reports"), controlBody);
    activePanelLightning_ = new QCheckBox(QStringLiteral("GLM lightning"), controlBody);
    activePanelFusion_ = new QCheckBox(QStringLiteral("Radar fusion"), controlBody);
    perPanelLayout->addWidget(activePanelWarnings_);
    perPanelLayout->addWidget(activePanelReports_);
    perPanelLayout->addWidget(activePanelLightning_);
    perPanelLayout->addWidget(activePanelFusion_);
    auto* perPanelRow = new QHBoxLayout();
    useGlobalButton_ = new QToolButton(controlBody);
    useGlobalButton_->setText(QStringLiteral("Use global"));
    useGlobalButton_->setToolTip(QStringLiteral("Drop the per-panel override and follow the global toggles above"));
    perPanelRow->addWidget(useGlobalButton_);
    perPanelRow->addStretch(1);
    perPanelLayout->addLayout(perPanelRow);
    const auto applyActivePanelOverrides = [this]() {
        if (!map_) return;
        RadarMapCanvas::OverlayVisibility overrides;
        overrides.warnings = activePanelWarnings_->isChecked();
        overrides.stormReports = activePanelReports_->isChecked();
        overrides.lightning = activePanelLightning_->isChecked();
        overrides.lightningFusion = activePanelFusion_->isChecked();
        map_->setOverlayOverrides(overrides);
        if (useGlobalButton_) useGlobalButton_->setEnabled(true);
    };
    connect(activePanelWarnings_, &QCheckBox::toggled, this, applyActivePanelOverrides);
    connect(activePanelReports_, &QCheckBox::toggled, this, applyActivePanelOverrides);
    connect(activePanelLightning_, &QCheckBox::toggled, this, applyActivePanelOverrides);
    connect(activePanelFusion_, &QCheckBox::toggled, this, applyActivePanelOverrides);
    connect(useGlobalButton_, &QToolButton::clicked, this, [this]() {
        if (!map_) return;
        map_->setOverlayOverrides(std::nullopt);
        refreshActivePanelOverlayUi();
    });
    refreshActivePanelOverlayUi();
    if (!cappedweather::glmL2ReaderAvailable()) {
        lightningCheck_->setEnabled(false);
        lightningCheck_->setChecked(false);
        lightningCheck_->setToolTip(QStringLiteral(
            "GLM lightning jumps require a CappedWeather build with netCDF-C support. "
            "Reinstall with netCDF or set CAPPEDWEATHER_REQUIRE_NETCDF=OFF to use a stub."));
        lightningFusionCheck_->setEnabled(false);
        lightningFusionCheck_->setChecked(false);
        lightningFusionCheck_->setToolTip(QStringLiteral(
            "Radar fusion requires live GLM data, which is disabled in this build."));
    }
    glmStatusNote_ = new QLabel(controlBody);
    glmStatusNote_->setObjectName(QStringLiteral("glmStatusNote"));
    glmStatusNote_->setWordWrap(true);
    glmStatusNote_->setVisible(false);
    alertsGroup->addWidget(glmStatusNote_);
    warningFilterCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 11);
    warningFilterCombo_->addItems({QStringLiteral("All warnings"), QStringLiteral("Tornado"),
                                   QStringLiteral("Severe Thunderstorm"), QStringLiteral("Flash Flood"),
                                   QStringLiteral("Extreme")});
    warningFilterCombo_->setToolTip(QStringLiteral("Filter visible warning polygons"));
    layersGroup->addWidget(warningFilterCombo_);
    connect(warningFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        for (auto* panel : maps_)
            panel->setWarningFilter(index == 0 ? QString{} : warningFilterCombo_->itemText(index));
        refreshWarningList();
    });
    auto* reportKindRow = new QHBoxLayout();
    reportKindRow->setSpacing(8);
    tornadoCheck_ = new QCheckBox(QStringLiteral("Tornado"), controlBody);
    hailCheck_ = new QCheckBox(QStringLiteral("Hail"), controlBody);
    windCheck_ = new QCheckBox(QStringLiteral("Wind"), controlBody);
    for (auto* check : {tornadoCheck_, hailCheck_, windCheck_}) check->setChecked(true);
    reportKindRow->addWidget(tornadoCheck_);
    reportKindRow->addWidget(hailCheck_);
    reportKindRow->addWidget(windCheck_);
    reportKindRow->addStretch(1);
    layersGroup->addLayout(reportKindRow);
    connect(tornadoCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setStormReportKindVisible(StormReportKind::Tornado, visible);
    });
    connect(hailCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setStormReportKindVisible(StormReportKind::Hail, visible);
    });
    connect(windCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setStormReportKindVisible(StormReportKind::Wind, visible);
    });
    auto* opacityRow = new QHBoxLayout();
    opacityRow->setSpacing(8);
    auto* opacityLabel = new QLabel(QStringLiteral("Echo opacity"), controlBody);
    opacityLabel->setObjectName(QStringLiteral("section"));
    opacityRow->addWidget(opacityLabel);
    radarOpacitySlider_ = new QSlider(Qt::Horizontal, controlBody);
    radarOpacitySlider_->setRange(20, 100);
    radarOpacitySlider_->setValue(80);
    radarOpacitySlider_->setToolTip(QStringLiteral("Radar opacity"));
    opacityRow->addWidget(radarOpacitySlider_, 1);
    displayGroup->addLayout(opacityRow);
    connect(radarOpacitySlider_, &QSlider::valueChanged, this, [this](int opacity) {
        for (auto* panel : maps_) panel->setRadarOpacity(opacity);
    });
    auto* warningOpacityRow = new QHBoxLayout();
    warningOpacityRow->setSpacing(8);
    auto* warningOpacityLabel = new QLabel(QStringLiteral("Warning opacity"), controlBody);
    warningOpacityLabel->setObjectName(QStringLiteral("section"));
    warningOpacityRow->addWidget(warningOpacityLabel);
    warningOpacitySlider_ = new QSlider(Qt::Horizontal, controlBody);
    warningOpacitySlider_->setObjectName(QStringLiteral("warningOpacitySlider"));
    warningOpacitySlider_->setRange(20, 100);
    warningOpacitySlider_->setValue(90);
    warningOpacitySlider_->setToolTip(
        QStringLiteral("Warning polygon opacity. Lower it when polygons hide the echo."));
    warningOpacityRow->addWidget(warningOpacitySlider_, 1);
    displayGroup->addLayout(warningOpacityRow);
    connect(warningOpacitySlider_, &QSlider::valueChanged, this, [this](int opacity) {
        for (auto* panel : maps_) panel->setWarningOpacity(opacity);
    });
    warningsOnTopCheck_ = new QCheckBox(QStringLiteral("Warnings above echo"), controlBody);
    warningsOnTopCheck_->setObjectName(QStringLiteral("warningsOnTopCheck"));
    warningsOnTopCheck_->setChecked(true);
    warningsOnTopCheck_->setToolTip(
        QStringLiteral("When off, radar echo paints over warning polygons (useful for debris-ball inspection)."));
    displayGroup->addWidget(warningsOnTopCheck_);
    connect(warningsOnTopCheck_, &QCheckBox::toggled, this, [this](bool onTop) {
        for (auto* panel : maps_) panel->setWarningsOnTop(onTop);
    });
    auto* paletteRow = new QHBoxLayout();
    paletteRow->setSpacing(4);
    paletteCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 13);
    paletteCombo_->addItems({QStringLiteral("Capped palette"), QStringLiteral("Native operational palette"),
                             QStringLiteral("Color-safe palette"), QStringLiteral("Custom palette")});
    paletteRow->addWidget(paletteCombo_, 1);
    connect(paletteCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        for (auto* panel : maps_) panel->setPalette(static_cast<RadarMapCanvas::PaletteKind>(index));
    });
    auto* paletteButton = new QToolButton(controlBody);
    paletteButton->setObjectName(QStringLiteral("paletteButton"));
    paletteButton->setText(QStringLiteral("Palette…"));
    paletteButton->setToolTip(QStringLiteral("Import a value,color palette text file or a GRLevelX color table (.pal)"));
    paletteButton->setMinimumWidth(0);
    paletteButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(paletteButton, &QToolButton::clicked, this, &MainWindow::importCustomPalette);
    paletteRow->addWidget(paletteButton);
    displayGroup->addLayout(paletteRow);
    palettePreview_ = new PalettePreview(controlBody);
    displayGroup->addWidget(palettePreview_);
    connect(paletteCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { refreshPalettePreview(); });
    belowThresholdCheck_ = new QCheckBox(QStringLiteral("Below threshold"), controlBody);
    belowThresholdCheck_->setObjectName(QStringLiteral("belowThresholdCheck"));
    displayGroup->addWidget(belowThresholdCheck_);
    connect(belowThresholdCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setBelowThresholdVisible(visible);
    });
    trailCheck_ = new QCheckBox(QStringLiteral("Storm trails (max-REF track)"), controlBody);
    trailCheck_->setObjectName(QStringLiteral("trailCheck"));
    trailCheck_->setChecked(true);
    trailCheck_->setToolTip(QStringLiteral("One honest point per volume: strongest reflectivity object, fading with age"));
    displayGroup->addWidget(trailCheck_);
    connect(trailCheck_, &QCheckBox::toggled, this, [this](bool visible) {
        for (auto* panel : maps_) panel->setStormTrailVisible(visible);
    });
    smoothingCheck_ = new QCheckBox(QStringLiteral("Smooth echo (display only)"), controlBody);
    smoothingCheck_->setObjectName(QStringLiteral("smoothingCheck"));
    smoothingCheck_->setChecked(false);
    smoothingCheck_->setToolTip(QStringLiteral("Display-only azimuth overlap to hide gate gaps. Gates stay honest when off."));
    displayGroup->addWidget(smoothingCheck_);
    connect(smoothingCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        for (auto* panel : maps_) panel->setDisplaySmoothing(enabled);
    });
    scanDiagnosticsLabel_ = new QLabel(QStringLiteral("Scan: —"), controlBody);
    scanDiagnosticsLabel_->setObjectName(QStringLiteral("layerSub"));
    scanDiagnosticsLabel_->setWordWrap(true);
    scanDiagnosticsLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* scanRow = new QHBoxLayout();
    scanRow->addWidget(scanDiagnosticsLabel_, 1);
    auto* scanDetailsButton = new QToolButton(controlBody);
    scanDetailsButton->setText(QStringLiteral("Details"));
    scanDetailsButton->setToolTip(QStringLiteral("Per-tilt table plus VAD wind profile for the active volume"));
    connect(scanDetailsButton, &QToolButton::clicked, this, [this] { showScanDiagnostics(); });
    scanRow->addWidget(scanDetailsButton);
    auto* soundingButton = new QToolButton(controlBody);
    soundingButton->setText(QStringLiteral("Sounding"));
    soundingButton->setToolTip(QStringLiteral("RAOB hodograph plus sounding SRH ground truth and freezing level"));
    connect(soundingButton, &QToolButton::clicked, this, [this] { showSoundingDialog(); });
    scanRow->addWidget(soundingButton);
    displayGroup->addLayout(scanRow);
    displayPageLayout->addSpacing(2);

    // Rainfall (estimate). A history product, not a measurement: the block
    // names the relation it used, leads with its peak, then the window it
    // actually covered, then the quality flag with the dominant caveat.
    // Nothing here is allowed to read as observed rainfall — that framing is
    // enforced by the three text builders, which are unit-tested.
    auto* rainfallGroup = makeGroup(displayPageLayout, QStringLiteral("Rainfall (estimate)"),
                                    QStringLiteral("rainfall"));
    auto* rainfallRelationRow = new QHBoxLayout();
    auto* rainfallRelationCaption = new QLabel(QStringLiteral("Relation"), controlBody);
    rainfallRelationRow->addWidget(rainfallRelationCaption);
    rainfallRelationCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 9);
    rainfallRelationCombo_->setObjectName(QStringLiteral("rainfallRelationCombo"));
    rainfallRelationCombo_->addItem(QStringLiteral("Z-R"),
                                    static_cast<int>(RainfallRelation::MarshallPalmer));
    rainfallRelationCombo_->addItem(QStringLiteral("R(Z,ZDR)"),
                                    static_cast<int>(RainfallRelation::Zdr));
    rainfallRelationCombo_->addItem(QStringLiteral("R(KDP)"),
                                    static_cast<int>(RainfallRelation::Kdp));
    rainfallRelationCombo_->setToolTip(
        QStringLiteral("Rain-rate relation for the estimate. A dual-pol relation needs its moment "
                       "on the newest volume's lowest reflectivity tilt; when that tilt does not "
                       "carry it the block says so and never falls back to Z-R."));
    rainfallRelationRow->addWidget(rainfallRelationCombo_, 1);
    rainfallGroup->addLayout(rainfallRelationRow);
    connect(rainfallRelationCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](const int index) {
                if (!rainfallRelationCombo_) return;
                const auto relation = static_cast<RainfallRelation>(
                    rainfallRelationCombo_->itemData(index).toInt());
                if (relation == rainfallRelation_) return;
                rainfallRelation_ = relation;
                // Drop the previous relation's grid before the new pass lands:
                // a Z-R number under an R(KDP) heading would be a lie this
                // block is not allowed to tell.
                rainfallLatest_ = {};
                rainfallLatest_.grid.summary.relation = relation;
                scheduleRainfallEstimate();
                refreshRainfallLabels();
                populateRainfallDialog();
            });
    rainfallEstimateLabel_ = new QLabel(QStringLiteral("Z-R estimate — no radar selected"), controlBody);
    rainfallEstimateLabel_->setObjectName(QStringLiteral("rainfallEstimateLabel"));
    rainfallEstimateLabel_->setWordWrap(true);
    rainfallEstimateLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rainfallGroup->addWidget(rainfallEstimateLabel_);
    rainfallCoverageLabel_ = new QLabel(QString{}, controlBody);
    rainfallCoverageLabel_->setObjectName(QStringLiteral("rainfallCoverageLabel"));
    rainfallCoverageLabel_->setWordWrap(true);
    rainfallCoverageLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rainfallGroup->addWidget(rainfallCoverageLabel_);
    rainfallQualityLabel_ = new QLabel(QString{}, controlBody);
    rainfallQualityLabel_->setObjectName(QStringLiteral("rainfallQualityLabel"));
    rainfallQualityLabel_->setWordWrap(true);
    rainfallQualityLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rainfallGroup->addWidget(rainfallQualityLabel_);
    auto* rainfallRow = new QHBoxLayout();
    rainfallRow->addStretch(1);
    rainfallDetailsButton_ = new QToolButton(controlBody);
    rainfallDetailsButton_->setObjectName(QStringLiteral("rainfallDetailsButton"));
    rainfallDetailsButton_->setText(QStringLiteral("Details"));
    rainfallDetailsButton_->setToolTip(
        QStringLiteral("Window, coverage, peak gate and the per-flag provenance counts behind the estimate"));
    connect(rainfallDetailsButton_, &QToolButton::clicked, this, &MainWindow::showRainfallDetails);
    rainfallRow->addWidget(rainfallDetailsButton_);
    rainfallGroup->addLayout(rainfallRow);
    displayPageLayout->addSpacing(2);

    // Alert tuning lives next to the inbox it governs, on the Alerts tab.
    auto* notifyCaption = new QLabel(QStringLiteral("Notify me about new items"), controlBody);
    notifyCaption->setObjectName(QStringLiteral("groupCaption"));
    alertsGroup->addWidget(notifyCaption);
    alertsGroup->addWidget(proximityFilterCheck_);
    alertsGroup->addLayout(proximityRow);
    auto* severityRow = new QHBoxLayout();
    auto* severityLabel = new QLabel(QStringLiteral("Minimum severity"), controlBody);
    severityCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 11);
    severityCombo_->setObjectName(QStringLiteral("severityCombo"));
    severityCombo_->addItem(QStringLiteral("Minor (advisories + above)"), 0);
    severityCombo_->addItem(QStringLiteral("Moderate (watches + above)"), 1);
    severityCombo_->addItem(QStringLiteral("Severe (warnings only, default)"), 2);
    severityCombo_->addItem(QStringLiteral("Extreme (tornado / extreme wind only)"), 3);
    severityCombo_->setToolTip(QStringLiteral("Warnings below this NWS severity never notify"));
    severityRow->addWidget(severityLabel);
    severityRow->addWidget(severityCombo_, 1);
    alertsGroup->addLayout(severityRow);
    auto* ageRow = new QHBoxLayout();
    auto* ageLabel = new QLabel(QStringLiteral("Only if issued within"), controlBody);
    ageLabel->setToolTip(QStringLiteral("Older warnings are logged silently"));
    ageSpin_ = new QSpinBox(controlBody);
    ageSpin_->setObjectName(QStringLiteral("ageSpin"));
    ageSpin_->setRange(0, 1440);
    ageSpin_->setSuffix(QStringLiteral(" min"));
    ageSpin_->setSingleStep(5);
    ageSpin_->setSpecialValueText(QStringLiteral("any age"));
    ageSpin_->setMinimumWidth(0);
    ageSpin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ageRow->addWidget(ageLabel);
    ageRow->addWidget(ageSpin_, 1);
    alertsGroup->addLayout(ageRow);
    soundCheck_ = new QCheckBox(QStringLiteral("Sound"), controlBody);
    soundCheck_->setObjectName(QStringLiteral("soundCheck"));
    alertsGroup->addWidget(soundCheck_);
    trayCheck_ = new QCheckBox(QStringLiteral("Tray notification"), controlBody);
    trayCheck_->setObjectName(QStringLiteral("trayCheck"));
    alertsGroup->addWidget(trayCheck_);
    connect(severityCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { pushAlertDockToCenter(); });
    connect(ageSpin_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this] { pushAlertDockToCenter(); });
    connect(soundCheck_, &QCheckBox::toggled, this, [this] { pushAlertDockToCenter(); });
    connect(trayCheck_, &QCheckBox::toggled, this, [this] { pushAlertDockToCenter(); });

    velocityModeCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 13);
    velocityModeCombo_->setObjectName(QStringLiteral("velocityModeCombo"));
    velocityModeCombo_->addItems({QStringLiteral("Native velocity"), QStringLiteral("Dealiased velocity"),
                                  QStringLiteral("Storm-relative velocity")});
    velocityModeCombo_->setToolTip(QStringLiteral("Native: as sent. Dealiased: unfolds folding past Nyquist. Storm-relative: subtracts storm motion."));
    velocityBoxLayout->addWidget(velocityModeCombo_);
    nyquistSpin_ = new QDoubleSpinBox(controlBody);
    nyquistSpin_->setRange(1.0, 80.0);
    nyquistSpin_->setValue(25.0);
    nyquistSpin_->setSuffix(QStringLiteral(" m/s Nyq"));
    nyquistSpin_->setDecimals(1);
    nyquistSpin_->setToolTip(QStringLiteral("Nyquist velocity used by optional dealiasing"));
    velocityBoxLayout->addWidget(nyquistSpin_);
    stormDirectionSpin_ = new QDoubleSpinBox(controlBody);
    stormDirectionSpin_->setRange(0.0, 359.9);
    stormDirectionSpin_->setSuffix(QStringLiteral(" deg motion"));
    stormDirectionSpin_->setDecimals(1);
    stormDirectionSpin_->setToolTip(QStringLiteral("Direction toward which the storm is moving"));
    velocityBoxLayout->addWidget(stormDirectionSpin_);
    stormSpeedSpin_ = new QDoubleSpinBox(controlBody);
    stormSpeedSpin_->setRange(0.0, 80.0);
    stormSpeedSpin_->setSuffix(QStringLiteral(" m/s storm"));
    stormSpeedSpin_->setDecimals(1);
    velocityBoxLayout->addWidget(stormSpeedSpin_);
    const auto applyVelocitySettings = [this] {
        map_->setVelocityProcessing({
            static_cast<VelocityProcessingMode>(velocityModeCombo_->currentIndex()),
            nyquistSpin_->value(), stormDirectionSpin_->value(), stormSpeedSpin_->value(),
        });
        updateVelocityControls();
    };
    connect(velocityModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [applyVelocitySettings](int) { applyVelocitySettings(); });
    connect(nyquistSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [applyVelocitySettings](double) { applyVelocitySettings(); });
    connect(stormDirectionSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [applyVelocitySettings](double) { applyVelocitySettings(); });
    connect(stormSpeedSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [applyVelocitySettings](double) { applyVelocitySettings(); });

    auto* viewGroup = makeGroup(displayPageLayout, QStringLiteral("View"), QStringLiteral("view"));
    panelLayoutCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 5);
    panelLayoutCombo_->setObjectName(QStringLiteral("panelLayoutCombo"));
    panelLayoutCombo_->addItems({QStringLiteral("1x1"), QStringLiteral("1x2"),
                                 QStringLiteral("2x1"), QStringLiteral("2x2")});
    panelLayoutCombo_->setToolTip(QStringLiteral("Radar panel layout"));
    viewGroup->addWidget(panelLayoutCombo_);
    connect(panelLayoutCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &MainWindow::setPanelLayout);
    auto* presetRow = new QHBoxLayout();
    presetsCombo_ = makeShrinkableCombo(new QComboBox(controlBody), 13);
    presetsCombo_->setObjectName(QStringLiteral("presetsCombo"));
    presetsCombo_->setToolTip(QStringLiteral("Named panel layout preset (built-in + user-saved)"));
    savePresetButton_ = new QToolButton(controlBody);
    savePresetButton_->setObjectName(QStringLiteral("savePresetButton"));
    savePresetButton_->setText(QStringLiteral("Save"));
    savePresetButton_->setToolTip(QStringLiteral("Capture the current layout + per-panel products as a new preset"));
    savePresetButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    presetRow->addWidget(presetsCombo_, 1);
    presetRow->addWidget(savePresetButton_);
    viewGroup->addLayout(presetRow);
    connect(presetsCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](const int index) {
                if (index < 0) return;
                const auto name = presetsCombo_->itemData(index).toString();
                if (name.isEmpty()) return;
                applyLayoutPreset(name);
            });
    connect(savePresetButton_, &QToolButton::clicked, this, &MainWindow::saveCurrentAsPreset);
    rebuildPresetsCombo();
    auto* panelHint = new QLabel(QStringLiteral("Click a panel to work on it."), controlBody);
    panelHint->setObjectName(QStringLiteral("groupCaption"));
    panelHint->setWordWrap(true);
    panelHint->setToolTip(QStringLiteral("Click a panel to work on it. Product, tilt, and tools follow. "
                                         "Double-click a panel to fill the window."));
    viewGroup->addWidget(panelHint);
    auto* viewButtonsRow = new QHBoxLayout();
    maximizePanelButton_ = new QToolButton(controlBody);
    maximizePanelButton_->setObjectName(QStringLiteral("maximizePanelButton"));
    maximizePanelButton_->setText(QStringLiteral("Maximize panel"));
    maximizePanelButton_->setCheckable(true);
    maximizePanelButton_->setToolTip(QStringLiteral("Fill the window with the active panel (double-click also works)"));
    maximizePanelButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    maximizePanelButton_->setMinimumHeight(28);
    viewButtonsRow->addWidget(maximizePanelButton_, 1);
    dataSaverButton_ = new QToolButton(controlBody);
    dataSaverButton_->setObjectName(QStringLiteral("dataSaverButton"));
    dataSaverButton_->setText(QStringLiteral("Data-saver"));
    dataSaverButton_->setToolTip(QStringLiteral("One-click chase preset: 2 parallel chunks, 4-frame history, "
                                                "2-minute overlay refresh. For flaky cellular."));
    dataSaverButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    dataSaverButton_->setMinimumHeight(28);
    viewButtonsRow->addWidget(dataSaverButton_, 1);
    viewGroup->addLayout(viewButtonsRow);
    connect(maximizePanelButton_, &QToolButton::toggled, this, [this](bool) { togglePanelMaximized(); });
    connect(dataSaverButton_, &QToolButton::clicked, this, &MainWindow::applyDataSaverPreset);

    auto* navigationGrid = new QGridLayout();
    navigationGrid->setSpacing(4);
    navigationGrid->setColumnStretch(0, 1);
    navigationGrid->setColumnStretch(1, 1);
    navigationGrid->setColumnStretch(2, 1);
    int navigationPosition = 0;
    const auto addViewButton = [controlBody, navigationGrid,
                                &navigationPosition](const QString& text, const QString& tip) {
        auto* button = new QToolButton(controlBody);
        button->setText(text);
        button->setToolTip(tip);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        button->setMinimumHeight(28);
        navigationGrid->addWidget(button, navigationPosition / 3, navigationPosition % 3);
        ++navigationPosition;
        return button;
    };
    auto* nationalButton = addViewButton(QStringLiteral("Home"), QStringLiteral("National view"));
    auto* recenterButton = addViewButton(QStringLiteral("Recenter"), QStringLiteral("Center selected radar (R)"));
    auto* zoomOutButton = addViewButton(QStringLiteral("Zoom -"), QStringLiteral("Zoom out (-)"));
    auto* zoomInButton = addViewButton(QStringLiteral("Zoom +"), QStringLiteral("Zoom in (+)"));
    connect(nationalButton, &QToolButton::clicked, this, [this] { map_->showNationalView(); });
    connect(recenterButton, &QToolButton::clicked, this, [this] { map_->recenterSelected(); });
    connect(zoomOutButton, &QToolButton::clicked, this, [this] { map_->zoomOut(); });
    connect(zoomInButton, &QToolButton::clicked, this, [this] { map_->zoomIn(); });
    auto* settingsButton = addViewButton(QStringLiteral("Settings"),
                                         QStringLiteral("Operational and chase settings"));
    connect(settingsButton, &QToolButton::clicked, this, &MainWindow::showSettingsDialog);
    viewGroup->addLayout(navigationGrid);

    auto* toolsGroup = makeGroup(displayPageLayout, QStringLiteral("Tools"), QStringLiteral("tools"));
    auto* toolsGrid = new QGridLayout();
    toolsGrid->setSpacing(4);
    int toolsPosition = 0;
    const auto addToolButton = [controlBody, toolsGrid,
                                &toolsPosition](const QString& text, const QString& tip) {
        auto* button = new QToolButton(controlBody);
        button->setText(text);
        button->setToolTip(tip);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        toolsGrid->addWidget(button, toolsPosition / 2, toolsPosition % 2);
        ++toolsPosition;
        return button;
    };
    measureButton_ = addToolButton(QStringLiteral("Measure"),
                                      QStringLiteral("Measure distance and bearing (Esc cancels)"));
    measureButton_->setCheckable(true);
    measureButton_->setAccessibleName(QStringLiteral("Measure distance"));
    connect(measureButton_, &QToolButton::toggled, this, [this](bool enabled) {
        if (enabled && crossSectionButton_) crossSectionButton_->setChecked(false);
        map_->setMeasureMode(enabled);
    });
    crossSectionButton_ = addToolButton(QStringLiteral("Cross-section"),
                                       QStringLiteral("Draw a vertical cross-section — stays open beside live radar (Esc cancels)"));
    crossSectionButton_->setObjectName(QStringLiteral("crossSectionButton"));
    crossSectionButton_->setCheckable(true);
    connect(crossSectionButton_, &QToolButton::toggled, this, [this](bool enabled) {
        if (enabled) measureButton_->setChecked(false);
        map_->setCrossSectionMode(enabled);
    });
    toolsGroup->addLayout(toolsGrid);
    // One stretch per tab page, so each tab's groups pack to the top.
    radarPageLayout->addStretch(1);
    layersPageLayout->addStretch(1);
    displayPageLayout->addStretch(1);
    alertsPageLayout->addStretch(1);
    controlScroll->setWidget(controlBody);
    controlDock_->setWidget(controlScroll);
    addDockWidget(Qt::LeftDockWidgetArea, controlDock_);
    // Two-column chip/layer rows need ~320 px; without this the dock opens
    // at the bare minimum and clips them.
    resizeDocks({controlDock_}, {324}, Qt::Horizontal);

    playbackDock_ = new QDockWidget(QStringLiteral("PLAYBACK"), this);
    playbackDock_->setObjectName(QStringLiteral("playbackDock"));
    playbackDock_->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetClosable |
                               QDockWidget::DockWidgetFloatable);
    playbackDock_->setAccessibleName(QStringLiteral("Playback and archive"));
    playbackDock_->setAccessibleDescription(
        QStringLiteral("Timeline transport, export, and archive loading."));
    auto* playbackBody = new QWidget(playbackDock_);
    playbackBody->setObjectName(QStringLiteral("dockBody"));
    auto* playbackLayout = new QVBoxLayout(playbackBody);
    playbackLayout->setContentsMargins(8, 6, 8, 7);
    playbackLayout->setSpacing(4);
    // Filmstrip above the transport row: one block per loaded volume, red
    // ticks for warning onsets, amber caps for bookmarks.
    timelineStrip_ = new TimelineStrip(playbackBody);
    playbackLayout->addWidget(timelineStrip_);
    connect(timelineStrip_, &TimelineStrip::frameSelected, this, [this](int index) {
        const auto session = activeSession();
        if (!session) return;
        stopAnimation();
        session->followLatest = index >= static_cast<int>(session->history.size()) - 1 &&
                                followLatestButton_->isChecked();
        showFrame(index);
    });
    connect(timelineStrip_, &TimelineStrip::bookmarkToggled, this, [this](const QString& volumeId) {
        const auto session = activeSession();
        if (!session || volumeId.isEmpty()) return;
        if (session->bookmarks.contains(volumeId)) session->bookmarks.remove(volumeId);
        else session->bookmarks.insert(volumeId);
        QSettings().setValue(QStringLiteral("bookmarks/") + session->radarId,
                             session->bookmarks.values());
        refreshTimelineStrip();
    });
    auto* transportRow = new QHBoxLayout();
    transportRow->setContentsMargins(0, 0, 0, 0);
    transportRow->setSpacing(4);
    previousButton_ = new QToolButton(playbackBody);
    previousButton_->setObjectName(QStringLiteral("previousFrameButton"));
    previousButton_->setText(QStringLiteral("Previous"));
    previousButton_->setToolTip(QStringLiteral("Previous frame (Left arrow)"));
    transportRow->addWidget(previousButton_);
    playButton_ = new QToolButton(playbackBody);
    playButton_->setObjectName(QStringLiteral("playButton"));
    playButton_->setText(QStringLiteral("Play"));
    playButton_->setToolTip(QStringLiteral("Play / pause timeline loop (Space)"));
    playButton_->setCheckable(true);
    transportRow->addWidget(playButton_);
    nextButton_ = new QToolButton(playbackBody);
    nextButton_->setObjectName(QStringLiteral("nextFrameButton"));
    nextButton_->setText(QStringLiteral("Next"));
    nextButton_->setToolTip(QStringLiteral("Next frame (Right arrow)"));
    transportRow->addWidget(nextButton_);
    followLatestButton_ = new QToolButton(playbackBody);
    followLatestButton_->setObjectName(QStringLiteral("followLatestButton"));
    followLatestButton_->setText(QStringLiteral("Latest"));
    followLatestButton_->setCheckable(true);
    followLatestButton_->setChecked(true);
    followLatestButton_->setToolTip(QStringLiteral("Follow the newest volume (L) — SCAN shows its age"));
    transportRow->addWidget(followLatestButton_);
    frameSlider_ = new QSlider(Qt::Horizontal, playbackBody);
    frameSlider_->setObjectName(QStringLiteral("frameSlider"));
    frameSlider_->setRange(0, 0);
    frameSlider_->installEventFilter(this);
    transportRow->addWidget(frameSlider_, 1);
    speedCombo_ = new QComboBox(playbackBody);
    speedCombo_->setObjectName(QStringLiteral("speedCombo"));
    speedCombo_->addItem(QStringLiteral("0.5x"), 2000);
    speedCombo_->addItem(QStringLiteral("1x"), 1000);
    speedCombo_->addItem(QStringLiteral("2x"), 500);
    speedCombo_->addItem(QStringLiteral("4x"), 250);
    speedCombo_->addItem(QStringLiteral("8x"), 125);
    speedCombo_->addItem(QStringLiteral("16x"), 62);
    speedCombo_->setCurrentIndex(2);
    transportRow->addWidget(speedCombo_);
    timeJumpEdit_ = new QDateTimeEdit(playbackBody);
    timeJumpEdit_->setObjectName(QStringLiteral("timeJumpEdit"));
    timeJumpEdit_->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm"));
    timeJumpEdit_->setCalendarPopup(true);
    timeJumpEdit_->setToolTip(QStringLiteral("Jump to the closest loaded frame at this time (UTC)"));
    timeJumpEdit_->setSpecialValueText(QStringLiteral("(jump to time)"));
    timeJumpEdit_->setMinimumDateTime(QDateTime(QDate(2000, 1, 1), QTime(0, 0)));
    timeJumpEdit_->setDateTime(QDateTime(QDate(2000, 1, 1), QTime(0, 0)));
    timeJumpEdit_->setMaximumDateTime(QDateTime::currentDateTimeUtc().addYears(1));
    transportRow->addWidget(timeJumpEdit_);
    playbackLayout->addLayout(transportRow);

    auto* detailsRow = new QHBoxLayout();
    detailsRow->setContentsMargins(0, 0, 0, 0);
    detailsRow->setSpacing(4);
    frameLabel_ = new QLabel(QStringLiteral("No scan loaded — pick a station"), playbackBody);
    frameLabel_->setObjectName(QStringLiteral("frameLabel"));
    frameLabel_->setMinimumWidth(0);
    frameLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    frameLabel_->setFont(monoFont);
    detailsRow->addWidget(frameLabel_, 1);
    auto* snapshotButton = new QToolButton(playbackBody);
    snapshotButton->setObjectName(QStringLiteral("snapshotButton"));
    snapshotButton->setText(QStringLiteral("Snapshot"));
    connect(snapshotButton, &QToolButton::clicked, this, &MainWindow::exportSnapshot);
    detailsRow->addWidget(snapshotButton);
    auto* timelineButton = new QToolButton(playbackBody);
    timelineButton->setObjectName(QStringLiteral("timelineButton"));
    timelineButton->setText(QStringLiteral("Timeline GIF"));
    timelineButton->setToolTip(QStringLiteral("Export loaded frames as GIF (cancellable, with progress)"));
    connect(timelineButton, &QToolButton::clicked, this, &MainWindow::exportTimelineAnimation);
    detailsRow->addWidget(timelineButton);
    auto* mp4Button = new QToolButton(playbackBody);
    mp4Button->setObjectName(QStringLiteral("timelineMp4Button"));
    mp4Button->setText(QStringLiteral("Timeline MP4"));
    mp4Button->setToolTip(QStringLiteral("Record the timeline as MP4 video (realtime window capture)"));
    connect(mp4Button, &QToolButton::clicked, this, &MainWindow::exportTimelineMp4);
    detailsRow->addWidget(mp4Button);
    playbackLayout->addLayout(detailsRow);
    auto* archiveRow = new QHBoxLayout();
    archiveRow->setContentsMargins(0, 0, 0, 0);
    archiveRow->setSpacing(4);
    auto* archiveLabel = new QLabel(QStringLiteral("OFFLINE / ARCHIVE"), playbackBody);
    archiveLabel->setObjectName(QStringLiteral("section"));
    archiveRow->addWidget(archiveLabel);
    archiveRow->addStretch(1);
    openArchiveFilesButton_ = new QToolButton(playbackBody);
    openArchiveFilesButton_->setObjectName(QStringLiteral("openArchiveFilesButton"));
    openArchiveFilesButton_->setText(QStringLiteral("L2 files…"));
    openArchiveFilesButton_->setToolTip(QStringLiteral("Load local NOAA Archive-II Level II files for the selected radar"));
    connect(openArchiveFilesButton_, &QToolButton::clicked, this, &MainWindow::openArchiveFiles);
    archiveRow->addWidget(openArchiveFilesButton_);
    openArchiveFolderButton_ = new QToolButton(playbackBody);
    openArchiveFolderButton_->setObjectName(QStringLiteral("openArchiveFolderButton"));
    openArchiveFolderButton_->setText(QStringLiteral("L2 folder…"));
    openArchiveFolderButton_->setToolTip(QStringLiteral("Load all Archive-II Level II files in a local folder"));
    connect(openArchiveFolderButton_, &QToolButton::clicked, this, &MainWindow::openArchiveFolder);
    archiveRow->addWidget(openArchiveFolderButton_);
    awsArchiveButton_ = new QToolButton(playbackBody);
    awsArchiveButton_->setObjectName(QStringLiteral("awsArchiveButton"));
    awsArchiveButton_->setText(QStringLiteral("AWS archive…"));
    awsArchiveButton_->setToolTip(QStringLiteral("Load historical Level II volumes from the public NOAA/Unidata AWS archive"));
    connect(awsArchiveButton_, &QToolButton::clicked, this, &MainWindow::openAwsArchive);
    archiveRow->addWidget(awsArchiveButton_);
    playbackLayout->addLayout(archiveRow);
    overlayStatusLabel_ = new QLabel(playbackBody);
    overlayStatusLabel_->setObjectName(QStringLiteral("section"));
    overlayStatusLabel_->hide();
    playbackDock_->setWidget(playbackBody);
    addDockWidget(Qt::BottomDockWidgetArea, playbackDock_);
    // No second resizeDocks here: an earlier 272 px call silently undid the
    // 324 px set above (and the comment explaining why), clipping the
    // two-column chip and layer rows that need the room.

    auto* status = statusBar();
    unifiedStatusLabel_ = new QLabel(QStringLiteral("Waiting for radar services"));
    unifiedStatusLabel_->setObjectName(QStringLiteral("unifiedStatusLabel"));
    unifiedStatusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    unifiedStatusLabel_->setMinimumWidth(0);
    unifiedStatusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    unifiedStatusLabel_->setFont(monoFont);
    status->addWidget(unifiedStatusLabel_, 1);
    loadingProgress_ = new QProgressBar();
    loadingProgress_->setTextVisible(false);
    loadingProgress_->setFixedWidth(130);
    loadingProgress_->hide();
    status->addPermanentWidget(loadingProgress_);
    retryButton_ = new QToolButton();
    retryButton_->setText(QStringLiteral("Retry"));
    retryButton_->hide();
    status->addPermanentWidget(retryButton_);
    cancelButton_ = new QToolButton();
    cancelButton_->setText(QStringLiteral("Cancel"));
    cancelButton_->hide();
    status->addPermanentWidget(cancelButton_);
    // The status bar narrows and widens as the permanent widgets come and go,
    // so the elision has to be recomputed, not computed once at build time.
    status->installEventFilter(this);

    setupMenus();
    updateUnifiedStatus();
    updatePlaybackControls();
}

void MainWindow::rebuildStationPicker() {
    if (!stationCombo_) return;
    const QSignalBlocker blocker(stationCombo_);
    stationCombo_->clear();
    QSet<QString> added;
    const auto appendRadar = [this, &added](const QString& radarId) {
        if (radarId.isEmpty() || added.contains(radarId)) return;
        const auto row = model_->rowForRadar(radarId);
        if (row < 0) return;
        const auto& site = model_->siteAt(row);
        const auto label = QStringLiteral("%1%2 — %3 [%4]")
                               .arg(favoriteRadarIds_.contains(radarId) ? QStringLiteral("★ ") : QString{},
                                    radarId, QString::fromStdString(site.name),
                                    QString::fromStdString(site.owner));
        stationCombo_->addItem(label, radarId);
        added.insert(radarId);
    };
    auto favorites = favoriteRadarIds_.values();
    std::sort(favorites.begin(), favorites.end());
    for (const auto& radarId : favorites) appendRadar(radarId);
    for (const auto& radarId : recentRadarIds_) appendRadar(radarId);
    for (int row = 0; row < model_->rowCount(); ++row) {
        appendRadar(model_->index(row, 0).data(RadarListModel::RadarIdRole).toString());
    }
    if (auto* completer = stationCombo_->completer()) {
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
        completer->setCompletionMode(QCompleter::PopupCompletion);
    }
    const auto current = stationCombo_->findData(selectedRadarId_);
    if (current >= 0) {
        stationCombo_->setCurrentIndex(current);
        stationCombo_->lineEdit()->setCursorPosition(0);
        stationCombo_->lineEdit()->deselect();
    }
}

void MainWindow::updateStationSummary() {
    const auto row = model_->rowForRadar(selectedRadarId_);
    if (row < 0) {
        stationSummaryLabel_->setText(QStringLiteral("Radar details unavailable"));
        return;
    }
    const auto& site = model_->siteAt(row);
    const auto summary = QStringLiteral("%1 · %2 · %3 m")
                             .arg(QString::fromStdString(site.name),
                                  QString::fromStdString(site.owner))
                             .arg(site.antennaElevationMeters, 0, 'f', 0);
    stationSummaryLabel_->setText(summary);
    stationSummaryLabel_->setToolTip(summary);
    const QSignalBlocker blocker(favoriteButton_);
    const auto favorite = favoriteRadarIds_.contains(selectedRadarId_);
    favoriteButton_->setChecked(favorite);
    favoriteButton_->setText(favorite ? QStringLiteral("★") : QStringLiteral("☆"));
}

void MainWindow::applyUnifiedStatusElision() {
    if (!unifiedStatusLabel_ || unifiedStatusFullText_.isEmpty()) return;
    // QLabel hard-clips at the widget edge with no ellipsis, so the GLM tail
    // was routinely cut mid-word beside the permanent widgets. Elide to the
    // real available width, recomputed whenever the status bar resizes (window
    // resize, or the progress/retry/cancel widgets appearing).
    const auto available = std::max(120, unifiedStatusLabel_->width());
    QFont statusFont = unifiedStatusLabel_->font();
    statusFont.setPointSizeF(std::max(7.0, statusFont.pointSizeF() - 1.0));
    unifiedStatusLabel_->setText(
        QFontMetrics(statusFont).elidedText(unifiedStatusFullText_, Qt::ElideRight, available));
}

void MainWindow::updateUnifiedStatus() {
    if (!unifiedStatusLabel_) return;
    unifiedStatusFullText_ =
        QStringLiteral("Radar: %1    |    NWS/SPC: %2    |    GLM: %3")
            .arg(radarStatus_, overlayStatus_, lightningStatus_);
    unifiedStatusLabel_->setToolTip(unifiedStatusFullText_);
    applyUnifiedStatusElision();
    if (glmStatusNote_) {
        if (!cappedweather::glmL2ReaderAvailable()) {
            glmStatusNote_->setText(QStringLiteral("GLM disabled (netCDF-C unavailable)"));
            glmStatusNote_->setProperty("notice", true);
            glmStatusNote_->setVisible(true);
        } else if (lightningStatus_.startsWith(QStringLiteral("GLM disabled"))) {
            glmStatusNote_->setText(lightningStatus_);
            glmStatusNote_->setProperty("notice", true);
            glmStatusNote_->setVisible(true);
        } else {
            glmStatusNote_->setVisible(false);
            glmStatusNote_->setProperty("notice", false);
        }
    }
}

QString MainWindow::selectedRadarId() const {
    return selectedRadarId_;
}

std::shared_ptr<MainWindow::RadarSession> MainWindow::sessionFor(const QString& radarId, const bool create) {
    if (radarId.isEmpty()) return {};
    const auto existing = radarSessions_.find(radarId);
    if (existing != radarSessions_.end()) return existing.value();
    if (!create) return {};
    auto session = std::make_shared<RadarSession>();
    session->radarId = radarId;
    for (const auto& bookmarked :
         QSettings().value(QStringLiteral("bookmarks/") + radarId).toStringList())
        session->bookmarks.insert(bookmarked);
    radarSessions_.insert(radarId, session);
    return session;
}

std::shared_ptr<MainWindow::RadarSession> MainWindow::activeSession() const {
    return radarSessions_.value(selectedRadarId_);
}

int MainWindow::panelIndex(const RadarMapCanvas* map) const {
    return maps_.indexOf(const_cast<RadarMapCanvas*>(map));
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    const auto session = activeSession();
    if (watched == frameSlider_ && event->type() == QEvent::MouseButtonPress &&
        session && session->history.size() < 2) {
        ensureHistoryLoaded(false);
    }
    if (watched == statusBar() && event->type() == QEvent::Resize) {
        applyUnifiedStatusElision();
    }
    if (warningList_ && watched == warningList_->viewport() && event->type() == QEvent::Leave) {
        if (map_) map_->setHighlightedWarning(-1);
    }
    if (event->type() == QEvent::MouseButtonDblClick) {
        for (auto* panel : maps_) {
            if (watched == panel) {
                // Double-clicking the pinned detail card expands it instead
                // of maximizing the panel; everywhere else keeps the old
                // maximize gesture.
                const auto* mouse = static_cast<const QMouseEvent*>(event);
                if (panel->pinnedCardContains(mouse->position())) {
                    panel->togglePinnedCardExpanded();
                    return true;
                }
                activateMap(panel);
                if (maximizePanelButton_) maximizePanelButton_->toggle();
                else togglePanelMaximized();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (emptyStateHint_ && emptyStateHint_->isVisible()) {
        const auto* parent = emptyStateHint_->parentWidget();
        if (parent) {
            const auto hintWidth = std::min(560, parent->width() - 40);
            emptyStateHint_->adjustSize();
            const auto hintHeight = std::max(64, emptyStateHint_->sizeHint().height());
            emptyStateHint_->setGeometry(
                (parent->width() - hintWidth) / 2,
                (parent->height() - hintHeight) / 2,
                hintWidth,
                hintHeight);
        }
    }
    if (offlineBanner_ && offlineBanner_->isVisible()) {
        const auto* parent = offlineBanner_->parentWidget();
        if (parent) {
            const auto bannerWidth = std::min(460, parent->width() - 40);
            offlineBanner_->setGeometry(
                (parent->width() - bannerWidth) / 2, 10,
                bannerWidth, offlineBanner_->sizeHint().height());
            offlineBanner_->raise();
        }
    }
}

void MainWindow::radarSelected(const QModelIndex& index) {
    if (emptyStateHint_) emptyStateHint_->hide();
    if (!index.isValid()) {
        return;
    }
    const auto radarId = index.data(RadarListModel::RadarIdRole).toString();
    if (radarId == selectedRadarId_ &&
        std::all_of(maps_.cbegin(), maps_.cend(), [&radarId](const RadarMapCanvas* panel) {
            return panel->radarId() == radarId;
        })) {
        map_->recenterSelected();
        return;
    }
    selectedRadarId_ = radarId;
    while (panelRadarIds_.size() < maps_.size()) panelRadarIds_.push_back({});
    for (auto& panelRadarId : panelRadarIds_) panelRadarId = radarId;
    const auto existed = radarSessions_.contains(radarId);
    const auto session = sessionFor(radarId);
    lastVolumeTime_ = {};
    lastArrivalTime_ = {};
    consecutiveFailures_ = 0;
    updateOfflineBanner();
    setRadarHealth(RadarHealthState::Stale, QStringLiteral("Loading %1...").arg(radarId));
    recentRadarIds_.removeAll(radarId);
    recentRadarIds_.prepend(radarId);
    while (recentRadarIds_.size() > 8) recentRadarIds_.removeLast();
    QSettings settings;
    settings.setValue(QStringLiteral("recentRadars"), recentRadarIds_);
    settings.setValue(QStringLiteral("lastRadar"), radarId);
    for (int panel = 0; panel < maps_.size(); ++panel)
        settings.setValue(QStringLiteral("panels/radar%1").arg(panel), radarId);
    rebuildStationPicker();
    stopAnimation();
    session->followLatest = true;
    followLatestButton_->setChecked(true);
    updateProductAvailability();
    updatePlaybackControls();
    for (auto* panel : maps_) {
        panel->setSelectedRadar(radarId);
        panel->setLoading(session->history.empty(), QStringLiteral("Loading %1 radar data").arg(radarId));
        panel->setVolumeQuality(0, 0, 0);
    }
    updatePanelAttribution();
    const auto contextRow = model_->rowForRadar(radarId);
    if (contextRow >= 0) {
        const auto& site = model_->siteAt(contextRow);
        if (site.latitude && site.longitude) {
            placefileSource_->setContext(*site.latitude, *site.longitude);
            if (alertCenter_) {
                const GeographicCoordinate coord{*site.latitude, *site.longitude};
                alertCenter_->setSelectedRadar(coord);
            }
            // Surface stations follow the radar: refresh the METAR region so
            // the markers stay local instead of stuck on the last site.
            metarSource_->setRegion(*site.latitude, *site.longitude, 3.0);
            metarSource_->refresh();
            // Model context follows the radar too: same box, latest run.
            hrrrSource_->setRegion(*site.latitude, *site.longitude, 3.0);
            hrrrSource_->refresh();
        }
    }
    pushProximityFilterToCanvases();
    loadingProgress_->setRange(0, 0);
    loadingProgress_->show();
    cancelButton_->show();
    retryButton_->hide();
    tiltCombo_->clear();
    tiltCombo_->addItem(QStringLiteral("Waiting for decoded tilts"));
    tiltCombo_->setEnabled(false);
    radarStatus_ = QStringLiteral("%1 loading latest complete volume").arg(radarId);
    updateStationSummary();
    updateUnifiedStatus();
    if (!existed) clearDownloadedFor(radarId);
    // The readout follows the selection: a radar with a cached window shows its
    // estimate immediately, a fresh one says how many volumes it still needs.
    scheduleRainfallEstimate();
    session->requestActive = true;
    requestLatestFor(radarId);
    if (!session->history.empty()) {
        session->frameIndex = static_cast<int>(session->history.size()) - 1;
        showFrame(session->frameIndex);
    }
}

void MainWindow::requestSelectedRadar() {
    if (selectedRadarId_.isEmpty()) return;
    if (const auto session = sessionFor(selectedRadarId_)) session->requestActive = true;
    requestLatestFor(selectedRadarId_);
}






















MainWindow::ScanAgeState MainWindow::ScanAgeState::fromFrame(const cappedweather::RadarFrame& frame,
                                                             const DecodedChunk* const shownChunk) {
    ScanAgeState state;
    state.scanTimeUtc = frame.dataTime;
    state.volumeId = frame.volumeId;
    // The caller passes the chunk it actually paints: a resident frame's own
    // chunk, or the one frameChunk() faulted back from a spill. Null means the
    // volume is on disk and unreadable, so the ray count stays unknown and the
    // pattern must not be resurrected from the frame's metadata.
    state.rayCount = shownChunk ? static_cast<int>(shownChunk->rays.size()) : -1;
    state.volumeCoveragePattern =
        shownChunk ? static_cast<int>(shownChunk->volumeCoveragePattern) : 0;
    return state;
}





















void MainWindow::setupMenus() {
    auto* fileMenu = menuBar()->addMenu(QStringLiteral("&File"));
    auto* snapshotAction = fileMenu->addAction(QStringLiteral("Export snapshot…"));
    snapshotAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    connect(snapshotAction, &QAction::triggered, this, &MainWindow::exportSnapshot);
    auto* gifAction = fileMenu->addAction(QStringLiteral("Export timeline GIF…"));
    connect(gifAction, &QAction::triggered, this, &MainWindow::exportTimelineAnimation);
    auto* mp4Action = fileMenu->addAction(QStringLiteral("Record timeline MP4…"));
    connect(mp4Action, &QAction::triggered, this, &MainWindow::exportTimelineMp4);
    auto* webmAction = fileMenu->addAction(QStringLiteral("Export timeline WebM…"));
    connect(webmAction, &QAction::triggered, this, &MainWindow::exportTimelineWebM);
    auto* kmlAction = fileMenu->addAction(QStringLiteral("Export frame KML (GIS)…"));
    connect(kmlAction, &QAction::triggered, this, &MainWindow::exportFrameKml);
    auto* caseExportAction = fileMenu->addAction(QStringLiteral("Export case-pack…"));
    connect(caseExportAction, &QAction::triggered, this, &MainWindow::exportCasePack);
    auto* caseImportAction = fileMenu->addAction(QStringLiteral("Import case-pack…"));
    connect(caseImportAction, &QAction::triggered, this, &MainWindow::importCasePack);
    auto* packAction = fileMenu->addAction(QStringLiteral("Download offline map pack…"));
    connect(packAction, &QAction::triggered, this, &MainWindow::downloadOfflinePack);
    fileMenu->addSeparator();
    auto* settingsAction = fileMenu->addAction(QStringLiteral("Settings…"));
    connect(settingsAction, &QAction::triggered, this, &MainWindow::showSettingsDialog);
    auto* viewMenu = menuBar()->addMenu(QStringLiteral("&View"));
    auto* controlAct = viewMenu->addAction(QStringLiteral("Radar controls dock"));
    controlAct->setCheckable(true);
    controlAct->setChecked(controlDock_ && controlDock_->isVisible());
    connect(controlAct, &QAction::toggled, this, [this](bool visible) {
        if (controlDock_) controlDock_->setVisible(visible);
    });
    connect(controlDock_, &QDockWidget::visibilityChanged, controlAct, &QAction::setChecked);
    auto* playbackAct = viewMenu->addAction(QStringLiteral("Playback dock"));
    playbackAct->setCheckable(true);
    playbackAct->setChecked(playbackDock_ && playbackDock_->isVisible());
    connect(playbackAct, &QAction::toggled, this, [this](bool visible) {
        if (playbackDock_) playbackDock_->setVisible(visible);
    });
    connect(playbackDock_, &QDockWidget::visibilityChanged, playbackAct, &QAction::setChecked);
    viewMenu->addSeparator();
    auto* maxAct = viewMenu->addAction(QStringLiteral("Maximize active panel"));
    maxAct->setShortcut(QKeySequence(Qt::Key_F11));
    maxAct->setCheckable(true);
    connect(maxAct, &QAction::toggled, this, [this](bool checked) {
        if (maximizePanelButton_) maximizePanelButton_->setChecked(checked);
        else togglePanelMaximized();
    });
    connect(this, &MainWindow::destroyed, maxAct, &QObject::deleteLater);
    auto* helpMenu = menuBar()->addMenu(QStringLiteral("&Help"));
    auto* paletteAction = helpMenu->addAction(QStringLiteral("Command palette…"));
    paletteAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    connect(paletteAction, &QAction::triggered, this, &MainWindow::showCommandPalette);
    auto* shortcutsAction = helpMenu->addAction(QStringLiteral("Keyboard shortcuts…"));
    shortcutsAction->setShortcuts({QKeySequence(Qt::Key_F1), QKeySequence(QStringLiteral("?"))});
    connect(shortcutsAction, &QAction::triggered, this, [this] {
        auto* dialog = new ShortcutHelpDialog(this);
        dialog->setModal(false);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    auto* aboutAction = helpMenu->addAction(QStringLiteral("About CappedWeather…"));
    connect(aboutAction, &QAction::triggered, this, &MainWindow::showAboutDialog);
    auto* updateAction = helpMenu->addAction(QStringLiteral("Check for updates…"));
    connect(updateAction, &QAction::triggered, this, &MainWindow::checkForUpdates);
}

void MainWindow::showCommandPalette() {
    auto* palette = new CommandPalette(this);
    QVector<CommandPalette::Entry> entries;
    auto actions = std::make_shared<std::vector<std::function<void()>>>();
    const auto addEntry = [&entries, &actions](QString title, QString detail,
                                               std::function<void()> action) {
        entries.push_back({std::move(title), std::move(detail)});
        actions->push_back(std::move(action));
    };
    // Radars first: the most common palette trip is jumping stations.
    if (model_) {
        for (const auto& site : model_->sites()) {
            const auto id = QString::fromStdString(site.id);
            const auto name = QString::fromStdString(site.name);
            addEntry(QStringLiteral("Radar %1").arg(id),
                     name.isEmpty() ? QStringLiteral("Jump to radar")
                                    : QStringLiteral("Jump to radar (%1)").arg(name),
                     [this, id] {
                         const auto row = model_ ? model_->rowForRadar(id) : -1;
                         if (row >= 0) radarSelected(model_->index(row, 0));
                     });
        }
    }
    for (int product = 0; product < productCombo_->count(); ++product) {
        const auto kind =
            static_cast<ProductKind>(productCombo_->itemData(product).toInt());
        addEntry(QStringLiteral("Product: %1").arg(productCombo_->itemText(product)),
                 QStringLiteral("%1 — switch the active panel").arg(productShortBlurb(kind)),
                 [this, product] { productCombo_->setCurrentIndex(product); });
    }
    for (int layout = 0; layout < panelLayoutCombo_->count(); ++layout) {
        addEntry(QStringLiteral("Layout: %1").arg(panelLayoutCombo_->itemText(layout)),
                 QStringLiteral("Rearrange panels"),
                 [this, layout] { setPanelLayout(layout); });
    }
    addEntry(QStringLiteral("Go: national view"), QStringLiteral("Zoom out to CONUS"),
             [this] { map_->showNationalView(); });
    addEntry(QStringLiteral("Go: recenter on radar"), QStringLiteral("Shortcut R"),
             [this] { map_->recenterSelected(); });
    addEntry(QStringLiteral("Timeline: play / pause"), QStringLiteral("Shortcut Space"),
             [this] { playButton_->toggle(); });
    addEntry(QStringLiteral("Timeline: follow latest"), QStringLiteral("Shortcut L"),
             [this] { followLatestButton_->setChecked(true); });
    addEntry(QStringLiteral("Timeline: bookmark this frame"), QStringLiteral("Shortcut B"),
             [this] { toggleFrameBookmark(); });
    addEntry(QStringLiteral("View: maximize active panel"), QStringLiteral("Shortcut F11"),
             [this] {
                 if (maximizePanelButton_) maximizePanelButton_->toggle();
                 else togglePanelMaximized();
             });
    addEntry(QStringLiteral("View: data-saver preset"), QStringLiteral("Flaky-cellular chase mode"),
             [this] { applyDataSaverPreset(); });
    addEntry(QStringLiteral("Analysis: rainfall estimate details"),
             QStringLiteral("Relation, window, coverage and provenance flags"),
             [this] { showRainfallDetails(); });
    addEntry(QStringLiteral("Export: snapshot PNG"), QStringLiteral("Shortcut Ctrl+S"),
             [this] { exportSnapshot(); });
    addEntry(QStringLiteral("Export: timeline GIF"), QStringLiteral("Cancellable, with progress"),
             [this] { exportTimelineAnimation(); });
    addEntry(QStringLiteral("Export: timeline MP4"), QStringLiteral("Realtime recording, sharing-friendly"),
             [this] { exportTimelineMp4(); });
    addEntry(QStringLiteral("Export: timeline WebM"), QStringLiteral("Frame-exact VP9 via ffmpeg"),
             [this] { exportTimelineWebM(); });
    addEntry(QStringLiteral("Export: frame KML"), QStringLiteral("PNG plus GroundOverlay for GIS"),
             [this] { exportFrameKml(); });
    addEntry(QStringLiteral("Export: case-pack"), QStringLiteral("Share this case as one file"),
             [this] { exportCasePack(); });
    addEntry(QStringLiteral("Import: case-pack"), QStringLiteral("Reproduce a shared case exactly"),
             [this] { importCasePack(); });
    addEntry(QStringLiteral("Offline: download map pack"), QStringLiteral("Cache basemap for no-signal chasing"),
             [this] { downloadOfflinePack(); });
    addEntry(QStringLiteral("Open: settings"), QStringLiteral("Network, chase, alerts, history"),
             [this] { showSettingsDialog(); });
    addEntry(QStringLiteral("Help: check for updates"), QStringLiteral("Compare against the latest release"),
             [this] { checkForUpdates(); });
    palette->setEntries(std::move(entries));
    connect(palette, &CommandPalette::entryChosen, this,
            [actions](int index) {
                if (index >= 0 && index < static_cast<int>(actions->size())) (*actions)[index]();
            });
    palette->show();
}

void MainWindow::showAboutDialog() {
    QMessageBox::about(
        this, QStringLiteral("About CappedWeather"),
        QStringLiteral("CappedWeather %1\n"
                       "Copyright (C) 2026 Mikifrfr\n\n"
                       "This program is free software: you can redistribute it and/or modify "
                       "it under the terms of the GNU Affero General Public License as published by "
                       "the Free Software Foundation, either version 3 of the License, or "
                       "(at your option) any later version.\n\n"
                       "This program is distributed in the hope that it will be useful, "
                       "but WITHOUT ANY WARRANTY.\n\n"
                       "Source: https://github.com/Mikifrfr/CappedWeather\n"
                       "License: see LICENSE file.")
            .arg(QStringLiteral(CAPPEDWEATHER_VERSION)));
}

void MainWindow::checkForUpdates() {
    runUpdateCheck(false);
}

void MainWindow::runUpdateCheck(const bool silent) {
    // Discovery only: one async metadata fetch, then a plain dialog. No
    // downloading, no installs. Concurrent triggers while pending are
    // ignored so double-clicks never stack queries. Silent mode (weekly
    // auto-check) only surfaces newer builds on the status bar.
    if (updateCheckPending_ || !updateChecker_) return;
    updateCheckPending_ = true;
    if (!silent) statusBar()->showMessage(QStringLiteral("Checking for updates…"), 10000);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(updateChecker_, &UpdateChecker::finished, this,
                          [this, connection, silent](const UpdateResult& result) {
                              QObject::disconnect(*connection);
                              updateCheckPending_ = false;
                              QSettings settings;
                              settings.setValue(
                                  QStringLiteral("network/lastUpdateCheck"),
                                  QDateTime::currentDateTimeUtc().toSecsSinceEpoch());
                              if (silent) {
                                  if (result.state == UpdateState::Newer) {
                                      statusBar()->showMessage(
                                          QStringLiteral("CappedWeather %1 is available — see Help "
                                                         "→ Check for updates.")
                                              .arg(result.latestText),
                                          15000);
                                  }
                                  return;
                              }
                              QMessageBox dialog(this);
                              dialog.setWindowTitle(QStringLiteral("Check for updates"));
                              const bool canOpen = result.pageUrl.isValid();
                              const QString openLabel = QStringLiteral("Open releases page");
                              switch (result.state) {
                                  case UpdateState::Newer:
                                  case UpdateState::UnknownCurrent:
                                  case UpdateState::NoReleaseInfo: {
                                      dialog.setText(result.detail);
                                      if (canOpen) {
                                          auto* open = dialog.addButton(
                                              openLabel, QMessageBox::AcceptRole);
                                          Q_UNUSED(open);
                                      }
                                      dialog.addButton(QMessageBox::Close);
                                      dialog.exec();
                                      if (dialog.clickedButton() &&
                                          dialog.clickedButton()->text() == openLabel &&
                                          result.pageUrl.isValid()) {
                                          QDesktopServices::openUrl(result.pageUrl);
                                      }
                                      break;
                                  }
                                  case UpdateState::Current:
                                      dialog.setText(result.detail);
                                      dialog.addButton(QMessageBox::Close);
                                      dialog.exec();
                                      break;
                                  case UpdateState::NetworkError:
                                  case UpdateState::Malformed: {
                                      dialog.setText(result.detail +
                                                     QStringLiteral("\nCheck again shortly."));
                                      auto* retry = dialog.addButton(QStringLiteral("Retry"),
                                                                     QMessageBox::AcceptRole);
                                      dialog.addButton(QMessageBox::Close);
                                      dialog.exec();
                                      if (dialog.clickedButton() == retry) checkForUpdates();
                                      break;
                                  }
                              }
                          });
    updateChecker_->check();
}











































void MainWindow::prepareArchiveCase(const int requestedFrames) {
    stopAnimation();
    followLatestButton_->setChecked(false);
    cancelFor(selectedRadarId_);
    archiveSource_->cancel();
    maximumHistoryFrames_ = std::max(maximumHistoryFrames_, std::clamp(requestedFrames, 2, 32));
    if (const auto session = activeSession()) {
        session->pendingVolumeId.clear();
        session->pendingVolume = {};
        session->pendingChunkCount = 0;
        session->pendingFailedChunks = 0;
        session->pendingDecodeTasks = 0;
        session->pendingVolumeNetworkReady = false;
        session->derivingVolumeIds.clear();
        session->history.clear();
        session->frameIndex = -1;
        session->followLatest = false;
        session->requestActive = false;
        session->historyRequested = false;
        session->historyLoadStarted = false;
        session->playWhenHistoryReady = false;
    }
    // History was wiped for the incoming archive: clear the readout rather than
    // leaving the previous case's estimate on screen.
    scheduleRainfallEstimate();
    updatePlaybackControls();
}

void MainWindow::openArchiveFiles() {
    if (selectedRadarId_.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Level II archive"),
                                 QStringLiteral("Select a radar before loading its Archive-II files."));
        return;
    }
    auto paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("Open NOAA Archive-II Level II files"), {},
        QStringLiteral("NEXRAD Level II (*_V03 *_V04 *_V05 *_V06 *_V07 *_V08);;All files (*.*)"));
    if (paths.isEmpty()) return;
    std::sort(paths.begin(), paths.end());
    if (paths.size() > 32) paths = paths.sliced(paths.size() - 32);
    prepareArchiveCase(paths.size());
    archiveSource_->loadFiles(selectedRadarId_, paths);
}

void MainWindow::openArchiveFolder() {
    if (selectedRadarId_.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Level II archive"),
                                 QStringLiteral("Select a radar before loading an Archive-II folder."));
        return;
    }
    const auto path = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Open NOAA Archive-II Level II folder"));
    if (path.isEmpty()) return;
    const QDir directory(path);
    QStringList paths;
    for (const auto& file : directory.entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Name))
        paths.push_back(file.absoluteFilePath());
    if (paths.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Level II archive"),
                                 QStringLiteral("The selected folder contains no files."));
        return;
    }
    if (paths.size() > 32) paths = paths.sliced(paths.size() - 32);
    prepareArchiveCase(paths.size());
    archiveSource_->loadFiles(selectedRadarId_, paths);
}

void MainWindow::openAwsArchive() {
    if (selectedRadarId_.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("AWS Level II archive"),
                                 QStringLiteral("Select a radar before choosing an archive window."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Public AWS Level II archive"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* note = new QLabel(
        QStringLiteral("Load NOAA/Unidata public Archive-II volumes for %1. Times are UTC.")
            .arg(selectedRadarId_), &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* form = new QFormLayout();
    auto* start = new QDateTimeEdit(QDateTime::currentDateTimeUtc().addSecs(-6 * 3600), &dialog);
    start->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'"));
    start->setCalendarPopup(true);
    auto* end = new QDateTimeEdit(QDateTime::currentDateTimeUtc(), &dialog);
    end->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'"));
    end->setCalendarPopup(true);
    auto* maximum = new QSpinBox(&dialog);
    maximum->setRange(1, 32);
    maximum->setValue(24);
    maximum->setToolTip(QStringLiteral(
        "Matching volumes are evenly sampled into the in-memory case timeline (up to 32 frames)"));
    form->addRow(QStringLiteral("Start"), start);
    form->addRow(QStringLiteral("End"), end);
    form->addRow(QStringLiteral("Maximum volumes"), maximum);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    const auto startUtc = start->dateTime().toUTC();
    const auto endUtc = end->dateTime().toUTC();
    if (startUtc > endUtc) {
        QMessageBox::warning(this, QStringLiteral("AWS Level II archive"),
                             QStringLiteral("The start time must not be after the end time."));
        return;
    }
    prepareArchiveCase(maximum->value());
    archiveSource_->requestAws(selectedRadarId_, startUtc, endUtc, maximum->value());
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveSettings();
    QMainWindow::closeEvent(event);
}

void MainWindow::setRadarHealth(RadarHealthState state, const QString& tooltip) {
    if (radarHealthState_ == state && (tooltip.isEmpty() || (healthDot_ && healthDot_->toolTip() == tooltip))) return;
    radarHealthState_ = state;
    if (!healthDot_ || !healthLabel_) return;
    QString color;
    QString text;
    switch (state) {
        case RadarHealthState::Online:  color = QStringLiteral("#6fbf5a"); text = QStringLiteral("Online");  break;
        case RadarHealthState::Stale:   color = QStringLiteral("#e0c14a"); text = QStringLiteral("Stale");   break;
        case RadarHealthState::Offline: color = QStringLiteral("#d96d6d"); text = QStringLiteral("Offline"); break;
        case RadarHealthState::Unknown: default: color = QStringLiteral("#7d838c"); text = QStringLiteral("Unknown"); break;
    }
    // Border tracks the active theme; a hardcoded Classic grey ring was left
    // behind on the Squall theme after a live switch.
    const auto ring = theme_ == AppTheme::Prototype ? QStringLiteral("#39424f")
                                                    : QStringLiteral("#3f444d");
    healthDot_->setStyleSheet(QStringLiteral(
        "background-color: %1; border: 1px solid %2; border-radius: 6px;").arg(color, ring));
    healthLabel_->setText(text);
    if (!tooltip.isEmpty()) {
        healthDot_->setToolTip(tooltip);
        healthLabel_->setToolTip(tooltip);
    }
}

RadarHealthState MainWindow::classifyHealth() const {
    if (selectedRadarId_.isEmpty()) return RadarHealthState::Unknown;
    if (radarStatus_.contains(QStringLiteral("error"), Qt::CaseInsensitive)) return RadarHealthState::Offline;
    const auto now = QDateTime::currentDateTimeUtc();
    // Arrival recency answers "is the pipeline delivering". Grading on data
    // age alone punished healthy radars: a fresh NEXRAD volume is routinely
    // 5-10 min old at completion (scan + S3 upload + poll + download), so
    // live stations flipped Stale/Offline on every slow volume. NEXRAD
    // cadence is 4-10 min, so 15 min without any arrival means the feed, not
    // the clock, is the problem. But arrival alone is not enough either: a
    // dead feed's first backfill arrives "now" carrying days-old data, so
    // Online also requires the data itself to be fresh (30 min bound leaves
    // 2x margin over the slowest healthy pipeline).
    const auto arrivalAge =
        lastArrivalTime_.isValid() ? lastArrivalTime_.secsTo(now) : std::numeric_limits<qint64>::max();
    const auto dataAge =
        lastVolumeTime_.isValid() ? lastVolumeTime_.secsTo(now) : std::numeric_limits<qint64>::max();
    if (arrivalAge <= 900 && dataAge <= 1800) return RadarHealthState::Online;
    if (dataAge == std::numeric_limits<qint64>::max()) return RadarHealthState::Stale;
    if (dataAge <= 300) return RadarHealthState::Online;     // <= 5 min
    if (dataAge <= 900) return RadarHealthState::Stale;      // 5-15 min
    return RadarHealthState::Offline;
}

QString healthAgeText(const qint64 seconds) {
    const auto age = std::max<qint64>(0, seconds);
    if (age < 60) return QStringLiteral("%1s").arg(age);
    if (age < 3600) return QStringLiteral("%1m").arg(age / 60);
    return QStringLiteral("%1h %2m").arg(age / 3600).arg((age % 3600) / 60);
}

void MainWindow::recomputeRadarHealth() {
    // The dot answers "is data flowing"; the tooltip says how old the data
    // behind it is, so a station serving old-but-arriving volumes reads
    // Online with an honest age instead of a confusing Offline.
    QString tip;
    if (lastVolumeTime_.isValid()) {
        const auto now = QDateTime::currentDateTimeUtc();
        tip = QStringLiteral("Latest scan %1 ago").arg(healthAgeText(lastVolumeTime_.secsTo(now)));
        if (lastArrivalTime_.isValid())
            tip += QStringLiteral(" · received %1 ago")
                       .arg(healthAgeText(lastArrivalTime_.secsTo(now)));
    }
    setRadarHealth(classifyHealth(), tip);
    // The SCAN age block counts up on this same 30 s tick (no disk I/O:
    // refreshScanAgeLabel re-renders from the showFrame() snapshot).
    refreshScanAgeLabel();
}

bool MainWindow::isOperaRadar(const QString& radarId) const {
    if (!model_ || radarId.isEmpty()) return false;
    const auto row = model_->rowForRadar(radarId);
    if (row < 0) return false;
    return model_->siteAt(row).dataSource == "opera";
}

void MainWindow::requestLatestFor(const QString& radarId) {
    if (isOperaRadar(radarId)) operaSource_->requestLatest(radarId);
    else source_->requestLatest(radarId);
}

void MainWindow::requestRecentFor(const QString& radarId, const int volumeCount) {
    if (isOperaRadar(radarId)) operaSource_->requestRecent(radarId, volumeCount);
    else source_->requestRecent(radarId, volumeCount);
}

void MainWindow::cancelFor(const QString& radarId) {
    if (isOperaRadar(radarId)) operaSource_->cancel(radarId);
    else source_->cancel(radarId);
}

void MainWindow::clearDownloadedFor(const QString& radarId) {
    if (isOperaRadar(radarId)) operaSource_->clearDownloaded(radarId);
    else source_->clearDownloaded(radarId);
}

void MainWindow::updatePanelAttribution() {
    static const QString operaCredit =
        QStringLiteral("OPERA data CC BY 4.0 EUMETNET");
    for (auto* panel : maps_) {
        panel->setSupplementalAttribution(isOperaRadar(panel->radarId()) ? operaCredit
                                                                         : QString{});
    }
}

void MainWindow::pushProximityFilterToCanvases() {    if (!proximityFilterCheck_ || !proximityFilterRadius_) return;
    std::optional<QPointF> anchor;
    if (proximityFilterCheck_->isChecked()) {
        if (chaseMode_) {
            anchor = QPointF(chaseLongitude_, chaseLatitude_);
        } else if (!selectedRadarId_.isEmpty()) {
            const auto row = model_->rowForRadar(selectedRadarId_);
            if (row >= 0) {
                const auto& site = model_->siteAt(row);
                if (site.latitude && site.longitude) {
                    anchor = QPointF(*site.longitude, *site.latitude);
                }
            }
        }
    }
    const auto radius = proximityFilterRadius_->value();
    for (auto* panel : maps_) panel->setProximityFilter(anchor, radius);
    // The sidebar owns the geo filter for both display and alerting now.
    if (alertCenter_) {
        AlertConfig cfg = alertCenter_->config();
        cfg.geographicFilterEnabled = proximityFilterCheck_->isChecked();
        cfg.geographicFilterRadiusKm = radius;
        alertCenter_->setConfig(cfg);
    }
}

QVector<LayoutPreset> MainWindow::builtInPresets() const {
    QVector<LayoutPreset> presets;
    {
        LayoutPreset p;
        p.name = QStringLiteral("Chase 1x1");
        p.layoutIndex = 0; // 1x1
        p.product[0] = static_cast<int>(ProductKind::Reflectivity);
        p.tilt[0] = -1;
        p.builtIn = true;
        presets.push_back(p);
    }
    {
        LayoutPreset p;
        p.name = QStringLiteral("Analysis 2x2 dual-pol");
        p.layoutIndex = 3; // 2x2
        p.product[0] = static_cast<int>(ProductKind::Reflectivity);
        p.product[1] = static_cast<int>(ProductKind::Velocity);
        p.product[2] = static_cast<int>(ProductKind::CorrelationCoefficient);
        p.product[3] = static_cast<int>(ProductKind::DifferentialReflectivity);
        for (int i = 0; i < 4; ++i) p.tilt[i] = -1;
        p.builtIn = true;
        presets.push_back(p);
    }
    {
        LayoutPreset p;
        p.name = QStringLiteral("Lightning scout 1x2");
        p.layoutIndex = 1; // 1x2
        p.product[0] = static_cast<int>(ProductKind::Reflectivity);
        p.product[1] = static_cast<int>(ProductKind::Reflectivity);
        p.tilt[0] = -1;
        p.tilt[1] = -1;
        p.builtIn = true;
        presets.push_back(p);
    }
    return presets;
}

LayoutPreset MainWindow::presetByName(const QString& name) const {
    for (const auto& p : builtInPresets()) {
        if (p.name == name) return p;
    }
    QSettings settings;
    settings.beginGroup(QStringLiteral("presets/") + name);
    LayoutPreset p;
    p.name = name;
    p.layoutIndex = std::clamp(settings.value(QStringLiteral("layout"), 0).toInt(), 0, 3);
    for (int i = 0; i < 4; ++i) {
        p.product[i] = std::clamp(
            settings.value(QStringLiteral("panel%1/product").arg(i),
                           static_cast<int>(ProductKind::Reflectivity)).toInt(),
            0, static_cast<int>(kProductCount) - 1);
        p.tilt[i] = settings.value(QStringLiteral("panel%1/tilt").arg(i), -1).toInt();
    }
    settings.endGroup();
    p.builtIn = false;
    return p;
}

void MainWindow::rebuildPresetsCombo() {
    if (!presetsCombo_) return;
    const QSignalBlocker blocker(presetsCombo_);
    presetsCombo_->clear();
    presetsCombo_->addItem(QStringLiteral("(none)"), QString());
    for (const auto& p : builtInPresets()) {
        presetsCombo_->addItem(p.name, p.name);
    }
    QSettings settings;
    settings.beginGroup(QStringLiteral("presets"));
    const auto userPresets = settings.childGroups();
    settings.endGroup();
    QStringList userNames;
    for (const auto& g : userPresets) userNames.push_back(g);
    userNames.sort();
    for (const auto& name : userNames) {
        presetsCombo_->addItem(QStringLiteral("★ %1").arg(name), name);
    }
}

void MainWindow::applyLayoutPreset(const QString& name) {
    if (name.isEmpty()) return;
    const auto preset = presetByName(name);
    // 1. Switch the layout
    if (panelLayoutCombo_ && panelLayoutCombo_->currentIndex() != preset.layoutIndex) {
        const QSignalBlocker blocker(panelLayoutCombo_);
        panelLayoutCombo_->setCurrentIndex(preset.layoutIndex);
    }
    setPanelLayout(preset.layoutIndex);
    // 2. Apply per-panel product + tilt without changing radar sessions
    for (int i = 0; i < maps_.size(); ++i) {
        auto* panel = maps_.at(i);
        panel->setProduct(static_cast<ProductKind>(preset.product[i]));
        if (preset.tilt[i] > 0) panel->setElevationFilter(preset.tilt[i]);
        else panel->setElevationFilter(std::nullopt);
    }
    if (map_) {
        activateMap(map_);
        rebuildTiltCombo();
    }
    saveSettings();
}

void MainWindow::saveCurrentAsPreset() {
    bool ok = false;
    const auto suggested = QStringLiteral("My preset %1")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("HHmm")));
    const auto name = QInputDialog::getText(this, QStringLiteral("Save layout preset"),
                                            QStringLiteral("Preset name:"), QLineEdit::Normal,
                                            suggested, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (name == QStringLiteral("(none)")) return;
    for (const auto& p : builtInPresets()) {
        if (p.name.compare(name, Qt::CaseInsensitive) == 0) {
            QMessageBox::warning(this, QStringLiteral("Preset name"),
                                 QStringLiteral("'%1' is a built-in preset name; pick another.").arg(name));
            return;
        }
    }
    QSettings settings;
    settings.beginGroup(QStringLiteral("presets/") + name);
    settings.setValue(QStringLiteral("layout"),
                      panelLayoutCombo_ ? panelLayoutCombo_->currentIndex() : 0);
    for (int i = 0; i < maps_.size() && i < 4; ++i) {
        const auto* panel = maps_.at(i);
        settings.setValue(QStringLiteral("panel%1/product").arg(i), static_cast<int>(panel->product()));
        settings.setValue(QStringLiteral("panel%1/tilt").arg(i), panel->elevationFilter().value_or(-1));
    }
    settings.endGroup();
    rebuildPresetsCombo();
    // Re-select the saved preset by name.
    for (int i = 0; i < presetsCombo_->count(); ++i) {
        if (presetsCombo_->itemData(i).toString() == name) {
            const QSignalBlocker blocker(presetsCombo_);
            presetsCombo_->setCurrentIndex(i);
            break;
        }
    }
}

} // namespace cappedweather
