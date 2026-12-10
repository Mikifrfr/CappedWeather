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

void MainWindow::sourceStatusChanged(const QString& radarId, const QString& status) {
    model_->setStatus(radarId, status);
    const auto session = sessionFor(radarId, false);
    if (session && (status == QStringLiteral("no data") || status == QStringLiteral("no complete volume") ||
                    status == QStringLiteral("up to date") || status == QStringLiteral("history loaded") ||
                    status.startsWith(QStringLiteral("received ")))) session->requestActive = false;
    if (radarId == selectedRadarId()) {
        radarStatus_ = QStringLiteral("%1 %2").arg(radarId, status);
        statusLabel_->setText(radarStatus_);
        updateStationSummary();
        updateUnifiedStatus();
        if (status == QStringLiteral("no data") || status == QStringLiteral("no complete volume")) {
            for (auto* panel : maps_) if (panel->radarId() == radarId) panel->setLoading(false);
            loadingProgress_->hide();
            cancelButton_->hide();
        }
    }
}

void MainWindow::sourceFailed(const QString& radarId, const QString& message) {
    if (radarId == QStringLiteral("CATALOG")) {
        radarStatus_ = QStringLiteral("Live catalog unavailable (%1); using embedded Level II radar list")
                           .arg(message);
        updateUnifiedStatus();
        return;
    }
    model_->setStatus(radarId, QStringLiteral("error"));
    if (const auto session = sessionFor(radarId, false)) session->requestActive = false;
    if (radarId == selectedRadarId()) {
        radarStatus_ = QStringLiteral("%1 error: %2").arg(radarId, message);
        updateStationSummary();
        updateUnifiedStatus();
        for (auto* panel : maps_) if (panel->radarId() == radarId) panel->setLoading(false);
        loadingProgress_->hide();
        cancelButton_->hide();
        retryButton_->show();
        setRadarHealth(RadarHealthState::Offline,
                       QStringLiteral("Last fetch failed: %1").arg(message));
        ++consecutiveFailures_;
        updateOfflineBanner();
    }
}

void MainWindow::catalogReceived(const QByteArray& data) {
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        radarStatus_ = QStringLiteral("Official radar catalog unavailable; using real offline catalog");
        updateUnifiedStatus();
        return;
    }

    std::vector<RadarSite> sites;
    const auto features = document.object().value(QStringLiteral("features")).toArray();
    for (const auto& value : features) {
        const auto feature = value.toObject();
        const auto properties = feature.value(QStringLiteral("properties")).toObject();
        const auto stationType = properties.value(QStringLiteral("stationType")).toString();
        if (stationType != QStringLiteral("WSR-88D") && stationType != QStringLiteral("TDWR")) {
            continue;
        }

        const auto id = properties.value(QStringLiteral("id")).toString();
        const auto geometry = feature.value(QStringLiteral("geometry")).toObject();
        const auto coordinates = geometry.value(QStringLiteral("coordinates")).toArray();
        const auto elevation = properties.value(QStringLiteral("elevation")).toObject().value(QStringLiteral("value"));
        if (id.size() != 4 || coordinates.size() < 2 || !elevation.isDouble()) {
            continue;
        }

        sites.push_back({
            id.toStdString(),
            properties.value(QStringLiteral("name")).toString().toStdString(),
            stationType.toStdString(),
            coordinates.at(1).toDouble(),
            coordinates.at(0).toDouble(),
            elevation.toDouble(),
        });
    }

    if (sites.empty()) {
        radarStatus_ = QStringLiteral("Official radar catalog empty; using real offline catalog");
        updateUnifiedStatus();
        return;
    }

    // The NWS feed carries no European sites; keep the OPERA catalog.
    for (const auto& site : RadarCatalog::operaSites()) sites.push_back(site);
    model_->replaceSites(std::move(sites));
    for (auto* panel : maps_) panel->setSites(model_->sites());
    rebuildStationPicker();
    radarStatus_ = QStringLiteral("Official NWS radar catalog loaded");
    updateUnifiedStatus();
    if (chaseMode_) {
        selectNearestChaseRadar();
        return;
    }
    auto row = model_->rowForRadar(selectedRadarId_);
    if (row < 0 && model_->rowCount() > 0) {
        row = 0;
    }
    if (row >= 0) {
        radarSelected(model_->index(row, 0));
    }
}

void MainWindow::volumeStarted(const QString& radarId, const QString& volumeId, const int chunkCount) {
    const auto session = sessionFor(radarId);
    session->pendingVolumeId = volumeId;
    session->pendingVolume = {};
    session->pendingVolume.radarId = radarId.toStdString();
    session->pendingChunkCount = chunkCount;
    session->pendingFailedChunks = 0;
    session->pendingDecodeTasks = 0;
    session->pendingDecodedChunks = 0;
    session->pendingPartialRays = 0;
    session->pendingVolumeNetworkReady = false;

    for (auto* panel : maps_) {
        if (panel->radarId() == radarId && session->history.empty())
            panel->setLoading(true, QStringLiteral("Downloading and decoding %1").arg(radarId));
    }
    if (radarId != selectedRadarId()) return;
    loadingProgress_->setRange(0, std::max(1, chunkCount));
    loadingProgress_->setValue(0);
    loadingProgress_->show();
    cancelButton_->show();
    radarStatus_ = QStringLiteral("%1 assembling %2 real volume chunks").arg(radarId).arg(chunkCount);
    updateUnifiedStatus();
}

void MainWindow::volumeProgress(const QString& radarId, const QString& volumeId, const int completed,
                                const int total, const int decoded, const int failed) {
    const auto session = sessionFor(radarId, false);
    if (!session || volumeId != session->pendingVolumeId) return;
    session->pendingFailedChunks = failed;
    for (auto* panel : maps_) {
        if (panel->radarId() == radarId)
            panel->setLoading(completed < total,
                              QStringLiteral("%1  %2/%3 chunks").arg(radarId).arg(completed).arg(total));
    }
    if (radarId != selectedRadarId()) return;
    loadingProgress_->setRange(0, std::max(1, total));
    loadingProgress_->setValue(completed);
    radarStatus_ = QStringLiteral("%1 volume chunks %2/%3 · %4 decoded%5")
                       .arg(radarId).arg(completed).arg(total).arg(decoded)
                       .arg(failed > 0 ? QStringLiteral(" · %1 unavailable").arg(failed) : QString{});
    updateUnifiedStatus();
}

void MainWindow::chunkDecoded(const QString& radarId, const QString& volumeId, const QString&,
                              std::shared_ptr<DecodedChunk> decoded, const QDateTime&) {
    const auto session = sessionFor(radarId, false);
    if (!session || !decoded || volumeId != session->pendingVolumeId) return;
    acceptDecodedChunk(radarId, volumeId, std::move(decoded));
}

void MainWindow::volumeReady(const QString& radarId, const QString& volumeId, const int chunkCount,
                             const int failedChunks, const QDateTime& receivedAt, const bool live) {
    const auto session = sessionFor(radarId, false);
    if (!session || volumeId != session->pendingVolumeId) return;
    session->pendingVolumeNetworkReady = true;
    session->pendingReadyVolumeId = volumeId;
    session->pendingReadyChunkCount = chunkCount;
    session->pendingReadyFailedChunks = failedChunks;
    session->pendingReadyReceivedAt = receivedAt;
    if (session->pendingDecodeTasks > 0) {
        if (radarId == selectedRadarId()) {
            radarStatus_ = QStringLiteral("%1 decoding %2 radar chunk%3 in background")
                               .arg(radarId).arg(session->pendingDecodeTasks)
                               .arg(session->pendingDecodeTasks == 1 ? QString{} : QStringLiteral("s"));
            updateUnifiedStatus();
        }
        return;
    }
    session->pendingVolumeNetworkReady = false;
    // First paint happens HERE, on the base volume: Echo Tops / VIL used to
    // run serially before anything reached the screen, so every load paid
    // the full derive cost up front. Derive now runs on a copy in the
    // background and swaps into the published frame when it lands; panels
    // showing REF/VEL never wait for products they aren't viewing.
    auto volume = std::make_shared<DecodedChunk>(std::move(session->pendingVolume));
    double radarElevationMeters = 0.0;
    const auto radarRow = model_->rowForRadar(radarId);
    if (radarRow >= 0) radarElevationMeters = model_->siteAt(radarRow).antennaElevationMeters;
    finalizeVolumeReady(radarId, volumeId, chunkCount, failedChunks, receivedAt, volume, live);
    // Derive only pays off for multi-tilt reflectivity volumes; single-tilt
    // TDWR/SCAN pieces can never grow Echo Tops, so skip the copy entirely.
    const bool multiTilt = chunkSupportsDerivedProducts(*volume);
    if (!multiTilt || session->derivingVolumeIds.contains(volumeId)) return;
    session->derivingVolumeIds.insert(volumeId);
    const QPointer<MainWindow> guard(this);
    const double cappiHeightM = cappiHeightM_;
    QThreadPool::globalInstance()->start(
        [guard, volume, radarId, volumeId, radarElevationMeters, cappiHeightM] {
            // Deep copy on the pool thread (never on the GUI thread), then
            // derive in place. The published base frame stays immutable and
            // readable the whole time.
            auto derived = std::make_shared<DecodedChunk>(*volume);
            appendDerivedProducts(*derived, radarElevationMeters, cappiHeightM);
            if (!guard) return;
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, radarId, volumeId, derived, cappiHeightM] {
                    if (guard) guard->swapDerivedVolume(radarId, volumeId, derived, cappiHeightM);
                },
                Qt::QueuedConnection);
        });
    if (radarId == selectedRadarId()) {
        radarStatus_ = QStringLiteral("%1 latest · derived products (ET/VIL/CREF/CAPPI) in background").arg(radarId);
        updateUnifiedStatus();
    }
}

void MainWindow::swapDerivedVolume(const QString& radarId, const QString& volumeId,
                                   std::shared_ptr<DecodedChunk> derived,
                                   const double cappiHeightM) {
    const auto session = sessionFor(radarId, false);
    if (!session) return;
    session->derivingVolumeIds.remove(volumeId);
    if (!derived) return;
    const auto it = std::find_if(session->history.begin(), session->history.end(),
                                 [&volumeId](const RadarFrame& frame) {
                                     return frame.volumeId == volumeId;
                                 });
    // Evicted while deriving (history cap) or superseded: nothing to swap.
    if (it == session->history.end()) return;
    if (it->chunk) {
        it->chunk = std::move(derived);
        it->cappiHeightM = cappiHeightM;
        // A derived volume is a superset (ET/VIL/CREF/CAPPI land in it), so the
        // cached availability mask has to move with it or CAPPI would stay
        // disabled after it finished deriving.
        it->availableProducts = availableProductMask(*it->chunk);
        it->productsKnown = true;
    } else if (!it->spilledPath.isEmpty()) {
        // Frame spilled mid-derive: persist the derived superset over the
        // base spill so a later scrub still gets ET/VIL. Tag the altitude
        // only when the spill lands: a failed write must not mark stale
        // base data as fresh.
        if (!spillVolumeAtomically(*derived, it->spilledPath, true)) return;
        it->cappiHeightM = cappiHeightM;
        // The mask describes the derived superset, not the base spill it
        // replaced, so refresh it here too — no chunk needed, it is derived
        // from the same rays the spill just serialised.
        it->availableProducts = availableProductMask(*derived);
        it->productsKnown = true;
        return;
    } else {
        return;
    }
    if (radarId == selectedRadarId() &&
        session->frameIndex >= 0 &&
        session->frameIndex < static_cast<int>(session->history.size()) &&
        session->history.at(static_cast<std::size_t>(session->frameIndex)).volumeId == volumeId) {
        // Refreshes chips (ET18/VIL enable now), tilt grid, badges, strip.
        showFrame(session->frameIndex);
    } else {
        for (auto* panel : maps_) {
            if (panel->radarId() != radarId) continue;
            panel->setDecodedChunk(it->chunk, it->dataTime);
        }
    }
}

std::shared_ptr<DecodedChunk> MainWindow::frameChunk(RadarSession& session,
                                                      const std::size_t index) {
    return sessionFrameChunk(session, index, maximumHistoryFrames_);
}

void MainWindow::enforceSpillBudget(RadarSession& session,
                                    const int excludeIndex) {
    enforceSessionSpillBudget(session, maximumHistoryFrames_, excludeIndex);
}

void MainWindow::scheduleSpillPrefetch() {
    // Every panel's session, not just the active one: mixed US+EU layouts
    // scrub each radar independently. Job keys dedupe shared sessions.
    QSet<QString> warmed;
    const auto warm = [&](const std::shared_ptr<RadarSession>& session) {
        if (!session || session->radarId.isEmpty() || warmed.contains(session->radarId)) return;
        warmed.insert(session->radarId);
        prefetchSessionSpills(session);
    };
    warm(activeSession());
    for (auto* panel : maps_) warm(sessionFor(panel->radarId(), false));
    // A scrub storm can leave finished keys behind if sessions were
    // replaced mid-flight; keep the set bounded.
    while (spillPrefetchInFlight_.size() > 32) spillPrefetchInFlight_.erase(spillPrefetchInFlight_.begin());
}

void MainWindow::prefetchSessionSpills(const std::shared_ptr<RadarSession>& session) {
    if (!session || session->history.empty() || session->frameIndex < 0) return;
    // Closest neighbours first; two is enough to cover scrub/next-playback
    // without stacking volume-sized reads on field hardware.
    const auto indexes = SessionPrefetcher::pickSpillIndexes(*session, session->frameIndex, 2);
    if (indexes.empty()) return;
    const QPointer<MainWindow> guard(this);
    const QString radarId = session->radarId;
    const int maxFrames = maximumHistoryFrames_;
    for (const int index : indexes) {
        if (index < 0 || index >= static_cast<int>(session->history.size())) continue;
        const auto& frame = session->history.at(static_cast<std::size_t>(index));
        if (frame.chunk || frame.spilledPath.isEmpty()) continue;
        const QString volumeId = frame.volumeId;
        const QString path = frame.spilledPath;
        const QString jobKey = radarId + QLatin1Char('/') + volumeId;
        if (spillPrefetchInFlight_.contains(jobKey)) continue;
        spillPrefetchInFlight_.insert(jobKey);
        QThreadPool::globalInstance()->start([guard, radarId, volumeId, path, jobKey, maxFrames] {
            auto loaded = loadSpilledVolume(path.toStdString());
            if (!guard) return;
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, radarId, volumeId, loaded, jobKey, maxFrames] {
                    if (!guard) return;
                    guard->spillPrefetchInFlight_.remove(jobKey);
                    if (!loaded) return;  // unreadable: scrub path clears it
                    const auto live = guard->sessionFor(radarId, false);
                    if (!live) return;
                    if (installPrefetchedChunk(*live, volumeId, loaded, maxFrames)) {
                        // The installed volume is only useful if a panel is
                        // parked on it. Repaint through the normal path when
                        // so; otherwise it sits in RAM for the next scrub.
                        bool shown = false;
                        for (auto* panel : guard->maps_) {
                            const auto panelSession = guard->sessionFor(panel->radarId(), false);
                            if (panelSession != live || panelSession->frameIndex < 0 ||
                                panelSession->frameIndex >=
                                    static_cast<int>(panelSession->history.size()))
                                continue;
                            if (panelSession->history.at(static_cast<std::size_t>(
                                    panelSession->frameIndex)).volumeId == volumeId) {
                                shown = true;
                                break;
                            }
                        }
                        const auto active = guard->activeSession();
                        if (shown && active && active->frameIndex >= 0)
                            guard->showFrame(active->frameIndex);
                    }
                },
                Qt::QueuedConnection);
        });
    }
}

void MainWindow::finalizeVolumeReady(const QString& radarId, const QString& volumeId,
                                     const int chunkCount, const int failedChunks,
                                     const QDateTime& receivedAt,
                                     std::shared_ptr<DecodedChunk> volume, const bool live) {
    const auto session = sessionFor(radarId, false);
    if (!session) return;
    const auto isCurrentVolume = volumeId == session->pendingVolumeId;
    const auto followLatest = session->history.empty() || session->followLatest;
    const auto selectedVolume = session->frameIndex >= 0 &&
                                session->frameIndex < static_cast<int>(session->history.size())
                                    ? session->history.at(static_cast<std::size_t>(session->frameIndex)).volumeId
                                    : QString{};
    const auto duplicate = std::find_if(session->history.begin(), session->history.end(), [&volumeId](const RadarFrame& frame) {
        return frame.volumeId == volumeId;
    });
    if (duplicate == session->history.end()) {
        session->history.push_back({volumeId, std::move(volume), receivedAt, chunkCount, failedChunks});
        // Cache the product mask at install time. Availability is queried once per
        // displayed frame, and the frame may already be spilled by then, so the
        // answer has to survive without the chunk resident.
        if (const auto& installed = session->history.back().chunk) {
            session->history.back().availableProducts = availableProductMask(*installed);
            session->history.back().productsKnown = true;
        }
    } else {
        // Already published (e.g. a late duplicate delivery): the frame in
        // history wins, refresh the display and stop. Never showFrame() for
        // a radar that isn't selected — that would paint another session's
        // frame over the user's timeline position.
        if (isCurrentVolume) session->pendingVolumeId.clear();
        if (radarId == selectedRadarId() && session->frameIndex >= 0) showFrame(session->frameIndex);
        return;
    }
    std::sort(session->history.begin(), session->history.end(), [](const RadarFrame& left, const RadarFrame& right) {
        return left.dataTime == right.dataTime ? left.volumeId < right.volumeId
                                               : left.dataTime < right.dataTime;
    });
    // Oldest frames spill to disk instead of being dropped, so the timeline
    // outgrows RAM without losing volumes.
    enforceSpillBudget(*session);
    if (isCurrentVolume) session->pendingVolumeId.clear();
    for (auto* panel : maps_) if (panel->radarId() == radarId) panel->setLoading(false);
    if (followLatest) {
        session->frameIndex = static_cast<int>(session->history.size()) - 1;
    } else {
        const auto selected = std::find_if(session->history.begin(), session->history.end(), [&selectedVolume](const RadarFrame& frame) {
            return frame.volumeId == selectedVolume;
        });
        session->frameIndex = selected == session->history.end() ? 0
            : static_cast<int>(std::distance(session->history.begin(), selected));
    }
    if (radarId == selectedRadarId()) {
        if (isCurrentVolume) {
            loadingProgress_->hide();
            cancelButton_->hide();
            retryButton_->hide();
        }
        updatePlaybackControls();
        showFrame(session->frameIndex);
    } else if (!session->history.empty()) {
        const auto chunk = frameChunk(*session, static_cast<std::size_t>(session->frameIndex));
        if (chunk) {
            const auto& frame = session->history.at(static_cast<std::size_t>(session->frameIndex));
            for (auto* panel : maps_) if (panel->radarId() == radarId) {
                panel->setDecodedChunk(chunk, frame.dataTime);
                panel->setVolumeQuality(std::max(0, frame.chunkCount - frame.failedChunks),
                                        frame.chunkCount, frame.failedChunks,
                                        chunk->rejectedMessages, chunk->rejectedBlocks);
            }
        }
    }
    if (!session->requestActive) {
        radarStatus_ = QStringLiteral("%1 · %2 real volume%3 · %4")
                           .arg(radarId).arg(session->history.size())
                           .arg(session->history.size() == 1 ? QString{} : QStringLiteral("s"))
                           .arg(failedChunks == 0 ? QStringLiteral("complete")
                                                  : QStringLiteral("partial: %1 chunk%2 unavailable")
                                                        .arg(failedChunks)
                                                        .arg(failedChunks == 1 ? QString{} : QStringLiteral("s")));
    }
    if (radarId == selectedRadarId()) {
        updateStationSummary();
        updateUnifiedStatus();
    }
    // A volume landed in this session: the active radar's Z-R window changed.
    // Signature-guarded and one worker at a time, so this is free for
    // background radars in mixed layouts.
    if (radarId == selectedRadarId_) scheduleRainfallEstimate();
    if (session->historyRequested && !session->historyLoadStarted) {
        QTimer::singleShot(0, this, [this, radarId] {
            const auto current = sessionFor(radarId, false);
            if (!current || !current->historyRequested || current->historyLoadStarted) return;
            current->historyLoadStarted = true;
            current->requestActive = true;
            if (radarId == selectedRadarId_) {
                radarStatus_ = QStringLiteral("%1 loading timeline history").arg(radarId);
                updateUnifiedStatus();
            }
            requestRecentFor(radarId, historyVolumeCount_);
        });
    }
    if (radarId == selectedRadarId() && session->playWhenHistoryReady && session->history.size() >= 2) {
        session->playWhenHistoryReady = false;
        QTimer::singleShot(0, this, [this] { playButton_->setChecked(true); });
    }
    if (radarId == selectedRadarId_) {
        // Health tracks the live pipeline only: archive case loads carry
        // days-old timestamps and must not paint the station Offline, and
        // backfilled history older than the newest frame must not move the
        // arrival clock either.
        if (live && (!lastVolumeTime_.isValid() || receivedAt > lastVolumeTime_)) {
            lastVolumeTime_ = receivedAt;
            lastArrivalTime_ = QDateTime::currentDateTimeUtc();
        }
        recomputeRadarHealth();
        consecutiveFailures_ = 0;
        updateOfflineBanner();
    }
}

void MainWindow::acceptDecodedChunk(const QString& radarId, const QString& volumeId,
                                    std::shared_ptr<DecodedChunk> decoded) {
    const auto session = sessionFor(radarId, false);
    if (!session || !decoded || volumeId != session->pendingVolumeId) return;
    session->pendingVolume.messageCount += decoded->messageCount;
    // All chunks of one volume come from one format, so the last chunk's
    // sentinel convention is the volume's. Dropping it left every assembled
    // volume at Unknown, where a coverage gap reads as a dry gate downstream.
    session->pendingVolume.momentEncoding = decoded->momentEncoding;
    session->pendingVolume.rejectedMessages += decoded->rejectedMessages;
    session->pendingVolume.rejectedBlocks += decoded->rejectedBlocks;
    // Fold the Volume Coverage Pattern the same way the archive decoder folds
    // it: first non-zero value wins, disagreement collapses to 0 + the
    // conflicting flag. Copying the counters without this loses the pattern
    // on the live feed, which is the path the SCAN block renders.
    mergeVolumeCoveragePattern(session->pendingVolume, *decoded);
    session->pendingVolume.rays.insert(session->pendingVolume.rays.end(),
                                       std::make_move_iterator(decoded->rays.begin()),
                                       std::make_move_iterator(decoded->rays.end()));
    ++session->pendingDecodedChunks;
    session->pendingDecodeTasks = std::max(0, session->pendingDecodeTasks - 1);
    // Progressive first paint: sweep the map as chunks land instead of
    // holding a spinner for the whole volume. First glimpse at 500 rays,
    // then every 4000 more. Snapshots are deep copies, but each step fires
    // at most once per volume and the copy is a few ms against seconds of
    // downloads. Guarded to follow-latest so scrubbing the timeline never
    // gets clobbered by a still-downloading volume.
    const auto rays = session->pendingVolume.rays.size();
    const bool firstGlimpse = session->pendingPartialRays == 0 && rays >= 500;
    const bool nextStep = session->pendingPartialRays > 0 &&
                          rays >= session->pendingPartialRays + 4000;
    if ((firstGlimpse || nextStep) &&
        (session->history.empty() || session->followLatest)) {
        session->pendingPartialRays = rays;
        auto snapshot = std::make_shared<DecodedChunk>(session->pendingVolume);
        for (auto* panel : maps_) {
            if (panel->radarId() != radarId) continue;
            panel->setDecodedChunk(snapshot, {});
            panel->setVolumeQuality(session->pendingDecodedChunks,
                                    std::max(session->pendingChunkCount, session->pendingDecodedChunks),
                                    -1, session->pendingVolume.rejectedMessages,
                                    session->pendingVolume.rejectedBlocks);
        }
    }
    if (session->pendingVolumeNetworkReady && session->pendingDecodeTasks == 0) {
        volumeReady(radarId, session->pendingReadyVolumeId, session->pendingReadyChunkCount,
                    session->pendingReadyFailedChunks, session->pendingReadyReceivedAt);
    }
}

void MainWindow::ensureHistoryLoaded(const bool playWhenReady) {
    const auto session = activeSession();
    if (!session) return;
    if (playWhenReady) session->playWhenHistoryReady = true;
    if (session->history.size() >= 2) {
        if (playWhenReady && !playButton_->isChecked()) playButton_->setChecked(true);
        return;
    }
    session->historyRequested = true;
    radarStatus_ = QStringLiteral("%1 timeline history requested").arg(selectedRadarId_);
    updateUnifiedStatus();
    if (session->requestActive || session->historyLoadStarted || selectedRadarId_.isEmpty()) return;
    session->historyLoadStarted = true;
    session->requestActive = true;
    requestRecentFor(selectedRadarId_, historyVolumeCount_);
}

void MainWindow::rebuildTiltCombo() {
    struct TiltSummary {
        int number = 0;
        double angleTotal = 0.0;
        int rayCount = 0;
    };
    const auto previousElevation = map_->elevationFilter().value_or(-1);
    if (isDerivedProduct(map_->product())) {
        const QSignalBlocker blocker(tiltCombo_);
        tiltCombo_->clear();
        tiltCombo_->addItem(QStringLiteral("All tilts (volume derived)"));
        tiltCombo_->setEnabled(false);
        tiltValueButton_->setToolTip(
            QStringLiteral("Derived products blend every tilt; no single-tilt view"));
        map_->setElevationFilter(std::nullopt);
        rebuildTiltGrid();
        return;
    }
    std::vector<TiltSummary> tilts;
    const auto session = activeSession();
    if (!session || session->frameIndex < 0 ||
        session->frameIndex >= static_cast<int>(session->history.size())) {
        tiltCombo_->clear();
        tiltCombo_->addItem(QStringLiteral("Waiting for decoded tilts"));
        tiltCombo_->setEnabled(false);
        tiltValueButton_->setToolTip(
            QStringLiteral("Pick a radar and load a volume first; tilts list here"));
        map_->setElevationFilter(std::nullopt);
        rebuildTiltGrid();
        return;
    }
    const auto& frame = session->history.at(
        static_cast<std::size_t>(session->frameIndex));
    // Resident-only: showFrame() runs this per playback tick, so never fault a
    // spilled volume here. Keep the previous tilt list until the prefetcher
    // installs the chunk and re-enters showFrame().
    const auto currentChunk = frame.chunk;
    if (!currentChunk) {
        prefetchSessionSpills(session);
        return;
    }
    const auto& currentVolume = *currentChunk;
    const auto product = map_->product();
    for (const auto& ray : currentVolume.rays) {
        if (!ray.has(product)) continue;
        auto existing = std::find_if(tilts.begin(), tilts.end(), [&ray](const TiltSummary& tilt) {
            return tilt.number == ray.elevationNumber;
        });
        if (existing == tilts.end()) {
            tilts.push_back({ray.elevationNumber, ray.elevationDegrees, 1});
        } else {
            existing->angleTotal += ray.elevationDegrees;
            ++existing->rayCount;
        }
    }
    std::sort(tilts.begin(), tilts.end(), [](const TiltSummary& left, const TiltSummary& right) {
        return left.number < right.number;
    });
    QHash<int, int> scansPerAngle;
    for (const auto& tilt : tilts) {
        const auto angleTenths = static_cast<int>(std::round(
            tilt.angleTotal / std::max(tilt.rayCount, 1) * 10.0));
        ++scansPerAngle[angleTenths];
    }
    QHash<int, int> scanIndex;
    const QSignalBlocker blocker(tiltCombo_);
    tiltCombo_->clear();
    int selectedIndex = -1;
    for (const auto& tilt : tilts) {
        const auto meanAngle = tilt.angleTotal / std::max(tilt.rayCount, 1);
        const auto angleTenths = static_cast<int>(std::round(meanAngle * 10.0));
        const auto scan = ++scanIndex[angleTenths];
        const auto suffix = scansPerAngle.value(angleTenths) > 1
                                ? QStringLiteral(" · scan %1/%2")
                                      .arg(scan).arg(scansPerAngle.value(angleTenths))
                                : QString{};
        tiltCombo_->addItem(QStringLiteral("%1° · tilt %2%3")
                                .arg(meanAngle, 0, 'f', 1).arg(tilt.number).arg(suffix),
                            tilt.number);
        if (tilt.number == previousElevation) selectedIndex = tiltCombo_->count() - 1;
    }
    tiltCombo_->setEnabled(!tilts.empty());
    tiltValueButton_->setToolTip(!tilts.empty()
                                     ? QStringLiteral("Click for the full tilt list (PgUp/PgDn steps)")
                                     : QStringLiteral("This volume carries no tilts for the product"));
    if (!tilts.empty()) {
        if (selectedIndex < 0) selectedIndex = 0;
        tiltCombo_->setCurrentIndex(selectedIndex);
        map_->setElevationFilter(tiltCombo_->itemData(selectedIndex).toInt());
    } else {
        map_->setElevationFilter(std::nullopt);
    }
    rebuildTiltGrid();
}

QString MainWindow::rainfallEstimateLine(const RainfallSummary& summary) {
    // Never a bare number: the product name travels with every value, an
    // unscorable window says so instead of showing 0.0 mm (which would read as
    // a measured dry spell), and a relation whose input the newest volume does
    // not carry says "unavailable" instead of printing another relation's
    // number or quietly falling back to Z-R.
    const auto relation = QString::fromLatin1(rainfallRelationName(summary.relation));
    if (!summary.relationUnavailableReason.empty() || !summary.valid ||
        summary.quality == RainfallQuality::Invalid)
        return QStringLiteral("%1 estimate — unavailable").arg(relation);
    return QStringLiteral("%1 estimate — peak %2 mm")
        .arg(relation, QString::number(summary.maximumMillimeters, 'f', 1));
}

QString MainWindow::rainfallCoverageLine(const RainfallSummary& summary) {
    if (!summary.relationUnavailableReason.empty())
        return QStringLiteral(
            "No window scored — this relation's input is missing from the newest volume");
    if (!summary.valid || summary.quality == RainfallQuality::Invalid)
        return QStringLiteral("No window scored");
    return QStringLiteral("%1 credited of %2 window · %3 volumes")
        .arg(rainfallMinutesText(summary.coveredSeconds), rainfallMinutesText(summary.windowSeconds))
        .arg(summary.sampleCount);
}

QString MainWindow::rainfallQualityLine(const RainfallSummary& summary) {
    // Quality flag plus its dominant caveat, never just a colour or a word.
    // An unavailable relation is not a quality downgrade and not a caveat: it is
    // the reason the pass produced nothing at all, so it prints verbatim and
    // outranks every caveat below.
    // Priority inside Marginal: a clamped gap shortens credited time first,
    // then the guard's blind spots, then rays missing an interval, then a short
    // window. The pop-out carries the full per-flag table either way.
    if (!summary.relationUnavailableReason.empty())
        return QString::fromStdString(summary.relationUnavailableReason);
    switch (summary.quality) {
        case RainfallQuality::Invalid: {
            QString reason = QStringLiteral("no usable reflectivity geometry");
            if (summary.sampleCount < 2) {
                reason = QStringLiteral("fewer than 2 usable volumes");
            } else if (!(summary.windowSeconds > 0.0)) {
                reason = QStringLiteral("no time span between volumes");
            } else if (!(summary.coveredSeconds > 0.0)) {
                reason = QStringLiteral("no credited integration time");
            }
            return QStringLiteral("Quality: Invalid — %1").arg(reason);
        }
        case RainfallQuality::Poor: {
            const auto share = summary.windowSeconds > 0.0
                                   ? summary.coveredSeconds / summary.windowSeconds
                                   : 0.0;
            if (share < 0.5) {
                return QStringLiteral("Quality: Poor — only %1% of the window covered")
                    .arg(qRound(100.0 * share));
            }
            const auto excluded =
                summary.clutterSuspectGateCount + summary.nonMeteorologicalGateCount;
            return QStringLiteral("Quality: Poor — clutter or non-meteorological echo on %1 of echo gates")
                .arg(rainfallFlagShareText(excluded, summary));
        }
        case RainfallQuality::Marginal: {
            if (summary.gapClampedIntervalCount > 0) {
                return QStringLiteral("Quality: Marginal — %1 gap-clamped interval%2 (missing volumes)")
                    .arg(summary.gapClampedIntervalCount)
                    .arg(summary.gapClampedIntervalCount == 1 ? QString{}
                                                              : QStringLiteral("s"));
            }
            if (summary.noVerticalCheckGateCount > 0) {
                return QStringLiteral(
                           "Quality: Marginal — %1 gates (%2 of echo gates) where the column guard could not run")
                    .arg(summary.noVerticalCheckGateCount)
                    .arg(rainfallFlagShareText(summary.noVerticalCheckGateCount, summary));
            }
            if (summary.incompleteGateCount > 0) {
                return QStringLiteral(
                           "Quality: Marginal — %1 gates (%2 of echo gates) missing at least one volume")
                    .arg(summary.incompleteGateCount)
                    .arg(rainfallFlagShareText(summary.incompleteGateCount, summary));
            }
            return QStringLiteral("Quality: Marginal — %1 volumes, a short window")
                .arg(summary.sampleCount);
        }
        case RainfallQuality::Good:
            break;
    }
    // Good is only reached with no gap, no blind spot and no missing ray, so the
    // only thing left to state is whether the whole span was credited.
    const auto fullyCredited = summary.windowSeconds > 0.0 &&
                               summary.coveredSeconds >= summary.windowSeconds - 0.5;
    const auto coverage = fullyCredited
                              ? QStringLiteral("window fully credited")
                              : QStringLiteral("%1% of the window credited")
                                    .arg(qRound(100.0 * summary.coveredSeconds /
                                                std::max(1e-9, summary.windowSeconds)));
    return QStringLiteral("Quality: Good — %1, guard ran where it mattered").arg(coverage);
}

QString MainWindow::scanAgeLabelText(const QDateTime& scanTimeUtc, const int rayCount,
                                     const qint64 ageSeconds, const int volumeCoveragePattern) {
    // One-line forwarder: the policy (wording, clamp, VCP-token rule, em dash)
    // lives in app/scan_age.cpp, this symbol stays because the UI suite pins it.
    return cappedweather::scanAgeText(scanTimeUtc, rayCount, ageSeconds, volumeCoveragePattern)
        .label;
}

void MainWindow::renderScanAgeBlock(QLabel* const label, const ScanAgeState& state,
                                    const qint64 ageSeconds) {
    if (!label) return;
    // One call produces both the wording and the stale flag, so the amber tint
    // can never describe a different age than the text does.
    const auto text = cappedweather::scanAgeText(state.scanTimeUtc, state.rayCount, ageSeconds,
                                                 state.volumeCoveragePattern);
    label->setText(text.label);
    // Amber when stale, default palette otherwise. Never green: the block
    // reports scan age, not liveness.
    label->setStyleSheet(text.stale ? QStringLiteral("color: #e0c14a;") : QString{});
}

void MainWindow::refreshScanAgeLabel() {
    if (!frameLabel_ || !scanAgeState_.scanTimeUtc.isValid()) return;
    const auto session = activeSession();
    if (!session || session->history.empty()) return;
    const auto ageSeconds =
        std::max<qint64>(0, scanAgeState_.scanTimeUtc.secsTo(QDateTime::currentDateTimeUtc()));
    renderScanAgeBlock(frameLabel_, scanAgeState_, ageSeconds);
    const auto isLatest = session->frameIndex == static_cast<int>(session->history.size()) - 1;
    frameLabel_->setToolTip(
        QStringLiteral("Volume %1 · frame %2 of %3\n%4\n%5")
            .arg(scanAgeState_.volumeId.isEmpty() ? QStringLiteral("—") : scanAgeState_.volumeId)
            .arg(session->frameIndex + 1)
            .arg(session->history.size())
            .arg(scanAgeState_.scanTimeUtc.toLocalTime().toString(
                QStringLiteral("yyyy-MM-dd HH:mm:ss t")))
            .arg(session->followLatest && isLatest
                     ? QStringLiteral("Following the newest volume (L)")
                     : QStringLiteral("Not following — press L for the newest volume")));
}

void MainWindow::scheduleRainfallEstimate() {
    // Cheap by design: showFrame(), volume installs, selection changes and
    // archive loads all funnel here, so the only cost is a signature compare.
    // A resident/spilled swap does not change the signature because a spilled
    // frame is still scored — it is faulted in on the worker, by path. The
    // relation is part of the signature: R(KDP) and Z-R over the same window
    // are different products, not the same one re-rendered.
    const auto session = activeSession();
    QString signature = QString::number(static_cast<int>(rainfallRelation_));
    if (!session) {
        signature += QStringLiteral("|no-session");
    } else if (session->history.empty()) {
        signature += QStringLiteral("|%1|empty").arg(session->radarId);
    } else {
        signature += QStringLiteral("|%1|%2|%3")
                         .arg(session->radarId)
                         .arg(session->history.size())
                         .arg(session->history.back().volumeId);
    }
    if (signature == rainfallSignature_) return;
    rainfallSignature_ = signature;
    if (rainfallInFlight_) {
        rainfallDirty_ = true;  // one job at a time; re-run when it lands
        return;
    }
    startRainfallCompute();
}

void MainWindow::startRainfallCompute() {
    const auto session = activeSession();
    if (!session || session->history.size() < 2) {
        const auto relation = rainfallRelation_;
        rainfallLatest_ = {};
        rainfallLatest_.grid.summary.relation = relation;
        rainfallJobRadarId_.clear();
        refreshRainfallLabels();
        return;
    }
    // Antenna altitude is part of the beam-height guard: without it the guard
    // would judge beam heights from sea level for a mountain site.
    double radarElevationMeters = 0.0;
    if (model_) {
        const auto row = model_->rowForRadar(session->radarId);
        if (row >= 0) radarElevationMeters = model_->siteAt(row).antennaElevationMeters;
    }
    const auto frames = std::make_shared<std::vector<RainfallFrameSnapshot>>(
        rainfallFrameSnapshot(*session, 40));
    const QString radarId = session->radarId;
    // Snapshot the relation on the GUI thread: the worker must score the
    // product the block is showing, not whatever the combo says when it lands.
    RainfallConfig rainfallConfig;
    rainfallConfig.relation = rainfallRelation_;
    const QPointer<MainWindow> guard(this);
    rainfallJobRadarId_ = radarId;
    rainfallInFlight_ = true;
    QThreadPool::globalInstance()->start([guard, frames, radarElevationMeters, radarId,
                                          rainfallConfig] {
        // Volume-sized work: one column pass per volume. Off the GUI thread so
        // playback and scrubbing never wait on it.
        auto result = std::make_shared<RainfallHistoryResult>(
            accumulateRainfallHistory(*frames, radarElevationMeters, rainfallConfig));
        if (!guard) return;
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, result] {
                if (!guard) return;
                guard->applyRainfallEstimate(std::move(*result));
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::applyRainfallEstimate(RainfallHistoryResult result) {
    rainfallInFlight_ = false;
    const auto session = activeSession();
    const auto currentRadarId = session ? session->radarId : QString{};
    if (rainfallJobRadarId_ != currentRadarId) {
        // The selection moved while this window was integrating: the grid
        // belongs to a radar the user is no longer looking at. Drop it and
        // score the current window instead of painting a stale number.
        rainfallDirty_ = false;
        startRainfallCompute();
        return;
    }
    if (result.grid.summary.relation != rainfallRelation_) {
        // The relation changed while this grid was integrating: it describes a
        // product the block no longer offers. Drop it and score the new one
        // rather than printing Z-R under an R(KDP) heading.
        rainfallDirty_ = false;
        startRainfallCompute();
        return;
    }
    rainfallLatest_ = std::move(result);
    refreshRainfallLabels();
    populateRainfallDialog();
    if (rainfallDirty_) {
        rainfallDirty_ = false;
        startRainfallCompute();
    }
}

void MainWindow::refreshRainfallLabels() {
    if (!rainfallEstimateLabel_ || !rainfallCoverageLabel_ || !rainfallQualityLabel_) return;
    const auto session = activeSession();
    const auto& grid = rainfallLatest_.grid;
    const auto& summary = grid.summary;
    const auto selectedRelation = QString::fromLatin1(rainfallRelationName(rainfallRelation_));
    QString estimate;
    QString coverage;
    QString quality;
    if (!session) {
        estimate = QStringLiteral("%1 estimate — no radar selected").arg(selectedRelation);
        coverage = QStringLiteral("Pick a station to score the volumes it holds.");
    } else if (session->history.size() < 2) {
        estimate = QStringLiteral("%1 estimate — %2 of 2 volumes loaded")
                       .arg(selectedRelation)
                       .arg(session->history.size());
        coverage = QStringLiteral("Needs two volumes with scan times before it can integrate.");
    } else if ((!rainfallLatest_.radarId.isEmpty() && rainfallLatest_.radarId != session->radarId) ||
               (summary.sampleCount == 0 && rainfallInFlight_)) {
        // Either the previous grid belongs to another radar or this window has
        // not been scored yet: say so instead of leaving a foreign number up.
        estimate = QStringLiteral("%1 estimate — scoring %2 volumes…")
                       .arg(selectedRelation)
                       .arg(session->history.size());
        coverage = QStringLiteral("Window and coverage land when the pass finishes.");
    } else {
        estimate = rainfallEstimateLine(summary);
        coverage = rainfallCoverageLine(summary);
        quality = rainfallQualityLine(summary);
    }
    rainfallEstimateLabel_->setText(estimate);
    rainfallEstimateLabel_->setToolTip(
        QStringLiteral("%1 relation on the lowest tilt of each volume in the window. The newest "
                       "volume is not credited (left hold), so this is a lower-bound estimate, "
                       "never an observed rainfall total.")
            .arg(selectedRelation));
    rainfallCoverageLabel_->setText(coverage);
    rainfallQualityLabel_->setText(quality);
    rainfallQualityLabel_->setVisible(!quality.isEmpty());
    // No enable/disable on Details: the pop-out is where the reason ("needs two
    // volumes with scan times") is spelled out, so hiding the button would hide
    // the answer instead of giving it.
}

} // namespace cappedweather
