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

void MainWindow::exportSnapshot() {
    const auto defaultName = QStringLiteral("%1-%2-%3.png")
                                 .arg(selectedRadarId_, QString::fromUtf8(productDescriptor(map_->product()).shortName.data()),
                                      QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("Export map snapshot"), defaultName,
                                                   QStringLiteral("PNG image (*.png)"));
    if (path.isEmpty()) return;
    const auto image = map_->grab();
    if (!image.save(path, "PNG")) {
        QMessageBox::warning(this, QStringLiteral("Export failed"), QStringLiteral("Could not write %1").arg(path));
        return;
    }
    // GIS sidecar: the grab corners match the panel bounds exactly, so the
    // six-line world file georeferences the PNG (baked-in legend included).
    const auto bounds = map_->visibleLonLatBounds();
    QString worldError;
    const auto world = bounds.valid
                           ? frameWorldFile(bounds.north, bounds.south, bounds.east, bounds.west,
                                            image.width(), image.height(), &worldError)
                           : QString{};
    if (world.isEmpty()) {
        statusBar()->showMessage(
            QStringLiteral("Snapshot exported (no world file: %1)")
                .arg(bounds.valid ? worldError : QStringLiteral("map view not ready")),
            5000);
        return;
    }
    QFile worldFile(QFileInfo(path).dir().filePath(QFileInfo(path).completeBaseName() +
                                                   QStringLiteral(".pgw")));
    if (!worldFile.open(QIODevice::WriteOnly | QIODevice::Text) ||
        worldFile.write(world.toUtf8()) != world.toUtf8().size()) {
        statusBar()->showMessage(
            QStringLiteral("Snapshot exported (world file failed: %1)").arg(worldFile.errorString()),
            5000);
        return;
    }
    statusBar()->showMessage(QStringLiteral("Snapshot exported with world file"), 5000);
}

void MainWindow::exportTimelineAnimation() {
    const auto session = activeSession();
    if (!session || session->history.empty()) return;
    const auto defaultName = QStringLiteral("%1-%2-timeline.gif")
                                 .arg(selectedRadarId_, QString::fromUtf8(productDescriptor(map_->product()).shortName.data()));
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("Export timeline animation"),
                                                   defaultName, QStringLiteral("Animated GIF (*.gif)"));
    if (path.isEmpty()) return;
    const auto previousIndex = session->frameIndex;
    const auto total = static_cast<int>(session->history.size());
    QProgressDialog progress(QStringLiteral("Rendering %1 frames…").arg(total), QStringLiteral("Cancel"),
                             0, total, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setValue(0);
    QVector<QImage> frames;
    frames.reserve(static_cast<qsizetype>(total));
    for (int index = 0; index < total; ++index) {
        if (progress.wasCanceled()) {
            showFrame(previousIndex);
            statusBar()->showMessage(QStringLiteral("Timeline export cancelled"), 4000);
            return;
        }
        showFrame(index);
        progress.setValue(index + 1);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        frames.push_back(map_->grab().toImage());
    }
    progress.setValue(total);
    showFrame(previousIndex);
    QString error;
    const auto delay = std::max(5, speedCombo_->currentData().toInt() / 10);
    if (!writeAnimatedGif(path, frames, delay, &error)) {
        QMessageBox::warning(this, QStringLiteral("Export failed"), error);
        return;
    }
    statusBar()->showMessage(QStringLiteral("Animated timeline exported to %1").arg(path), 5000);
}

void MainWindow::exportTimelineMp4() {
#if defined(CAPPEDWEATHER_HAS_MULTIMEDIA)
    const auto session = activeSession();
    if (!session || session->history.empty()) return;
    auto* windowHandle = window()->windowHandle();
    if (!windowHandle) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("The window is not ready for capture yet."));
        return;
    }
    const auto defaultName = QStringLiteral("%1-%2-timeline.mp4")
                                 .arg(selectedRadarId_, QString::fromUtf8(productDescriptor(map_->product()).shortName.data()));
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("Record timeline video"),
                                                   defaultName, QStringLiteral("MP4 video (*.mp4)"));
    if (path.isEmpty()) return;
    // Realtime window capture through the platform backend (MediaFoundation
    // on Windows): each frame holds on screen for the playback interval
    // while the recorder runs. Frame-exact output stays the GIF path's job —
    // this is the sharing-friendly recording. WebM/VP9 is not guaranteed by
    // any platform backend, so MP4/H.264 is the portable target.
    QWindowCapture capture;
    capture.setWindow(windowHandle);
    QMediaCaptureSession captureSession;
    captureSession.setWindowCapture(&capture);
    QMediaRecorder recorder;
    recorder.setMediaFormat(QMediaFormat(QMediaFormat::MPEG4));
    recorder.setQuality(QMediaRecorder::HighQuality);
    recorder.setOutputLocation(QUrl::fromLocalFile(path));
    captureSession.setRecorder(&recorder);
    const auto previousIndex = session->frameIndex;
    const auto total = static_cast<int>(session->history.size());
    const auto holdMs = std::max(400, speedCombo_->currentData().toInt());
    QProgressDialog progress(QStringLiteral("Recording %1 frames…").arg(total), QStringLiteral("Cancel"),
                             0, total, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setValue(0);
    capture.start();
    recorder.record();
    for (int index = 0; index < total; ++index) {
        if (progress.wasCanceled() ||
            recorder.recorderState() == QMediaRecorder::StoppedState) {
            break;
        }
        showFrame(index);
        progress.setValue(index + 1);
        QEventLoop wait;
        QTimer::singleShot(holdMs, &wait, &QEventLoop::quit);
        wait.exec(QEventLoop::ExcludeUserInputEvents);
    }
    recorder.stop();
    capture.stop();
    progress.setValue(total);
    showFrame(previousIndex);
    if (recorder.error() != QMediaRecorder::NoError) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Recorder error: %1").arg(recorder.errorString()));
        return;
    }
    statusBar()->showMessage(QStringLiteral("Timeline video recorded to %1").arg(path), 5000);
#else
    QMessageBox::information(
        this, QStringLiteral("Timeline MP4"),
        QStringLiteral("Video export needs a CappedWeather build with Qt Multimedia. "
                       "Timeline GIF works in every build."));
#endif
}

void MainWindow::exportTimelineWebM() {
    const auto session = activeSession();
    if (!session || session->history.empty()) return;
    const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        QMessageBox::information(
            this, QStringLiteral("Timeline WebM"),
            QStringLiteral("WebM export pipes frames through ffmpeg, which was not found on PATH. "
                           "Install ffmpeg (https://ffmpeg.org/download.html) and retry. "
                           "Timeline GIF works without it."));
        return;
    }
    const auto defaultName = QStringLiteral("%1-%2-timeline.webm")
                                 .arg(selectedRadarId_, QString::fromUtf8(productDescriptor(map_->product()).shortName.data()));
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("Export timeline WebM"),
                                                   defaultName, QStringLiteral("WebM video (*.webm)"));
    if (path.isEmpty()) return;
    // Same frame timing as the GIF path: centisecond delay from the playback
    // speed, converted to a pipe framerate.
    const auto delayCs = std::max(5, speedCombo_->currentData().toInt() / 10);
    const auto frameRate = 100.0 / static_cast<double>(delayCs);
    QProcess encoder;
    encoder.setProgram(ffmpeg);
    encoder.setArguments({QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("image2pipe"),
                          QStringLiteral("-framerate"), QString::number(frameRate),
                          QStringLiteral("-i"), QStringLiteral("-"),
                          QStringLiteral("-c:v"), QStringLiteral("libvpx-vp9"),
                          QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
                          QStringLiteral("-crf"), QStringLiteral("28"),
                          QStringLiteral("-b:v"), QStringLiteral("0"), path});
    encoder.start();
    if (!encoder.waitForStarted(10000)) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Could not start ffmpeg: %1").arg(encoder.errorString()));
        return;
    }
    const auto previousIndex = session->frameIndex;
    const auto total = static_cast<int>(session->history.size());
    QProgressDialog progress(QStringLiteral("Encoding %1 frames…").arg(total), QStringLiteral("Cancel"),
                             0, total, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setValue(0);
    bool failed = false;
    QString failure;
    for (int index = 0; index < total; ++index) {
        if (progress.wasCanceled()) {
            encoder.kill();
            failed = true;
            failure = QStringLiteral("Timeline export cancelled");
            break;
        }
        showFrame(index);
        progress.setValue(index + 1);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        if (!map_->grab().toImage().save(&buffer, "PNG")) {
            encoder.kill();
            failed = true;
            failure = QStringLiteral("Could not grab frame %1").arg(index + 1);
            break;
        }
        // The pipe can accept fewer bytes than offered: loop until the whole
        // PNG is queued, or fail closed instead of a truncated frame stream.
        qint64 queued = 0;
        while (queued < png.size()) {
            const qint64 accepted = encoder.write(png.constData() + queued, png.size() - queued);
            if (accepted < 0) break;
            queued += accepted;
            if (queued < png.size() && !encoder.waitForBytesWritten(10000)) break;
        }
        if (queued != png.size()) {
            encoder.kill();
            failed = true;
            failure = QStringLiteral("ffmpeg pipe broke at frame %1: %2").arg(index + 1).arg(
                encoder.errorString());
            break;
        }
    }
    encoder.closeWriteChannel();
    if (!failed && !encoder.waitForFinished(60000)) {
        encoder.kill();
        failed = true;
        failure = QStringLiteral("ffmpeg did not finish: %1").arg(encoder.errorString());
    }
    progress.setValue(total);
    showFrame(previousIndex);
    if (failed || encoder.exitStatus() != QProcess::NormalExit || encoder.exitCode() != 0) {
        QFile::remove(path);
        if (failed && failure == QStringLiteral("Timeline export cancelled")) {
            statusBar()->showMessage(failure, 4000);
        } else {
            const auto details = QString::fromUtf8(encoder.readAllStandardError()).trimmed();
            QMessageBox::warning(this, QStringLiteral("Export failed"),
                                 failed ? failure
                                        : QStringLiteral("ffmpeg failed (exit %1)%2")
                                              .arg(encoder.exitCode())
                                              .arg(details.isEmpty() ? QString{}
                                                                     : QStringLiteral(": %1").arg(
                                                                           details.left(300))));
        }
        return;
    }
    statusBar()->showMessage(QStringLiteral("Timeline WebM exported to %1").arg(path), 5000);
}

QString MainWindow::frameGroundOverlayKml(const QString& name, const QString& pngHref, double north,
                                         double south, double east, double west, QString* error) {
    if (error) error->clear();
    const auto fail = [error](const QString& message) {
        if (error) *error = message;
        return QString{};
    };
    if (name.isEmpty() || pngHref.isEmpty()) return fail(QStringLiteral("Overlay needs a name and image"));
    for (const double edge : {north, south, east, west}) {
        if (!std::isfinite(edge)) return fail(QStringLiteral("Map bounds are not finite yet"));
    }
    if (!(north > south)) return fail(QStringLiteral("Map bounds are flipped north/south"));
    if (!(east > west)) {
        // Antimeridian wrap: a single LatLonBox cannot express it, and a
        // flipped box would silently mirror the image. No output instead.
        return fail(QStringLiteral("Map view crosses the antimeridian"));
    }
    const auto xml = [](QString raw) { return raw.replace(QLatin1Char('&'), QStringLiteral("&amp;"))
                                                     .replace(QLatin1Char('<'), QStringLiteral("&lt;"))
                                                     .replace(QLatin1Char('>'), QStringLiteral("&gt;")); };
    return QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                          "<kml xmlns=\"http://www.opengis.net/kml/2.2\">\n"
                          "<GroundOverlay>\n"
                          "<name>%1</name>\n"
                          "<Icon><href>%2</href></Icon>\n"
                          "<LatLonBox><north>%3</north><south>%4</south>"
                          "<east>%5</east><west>%6</west><rotation>0</rotation></LatLonBox>\n"
                          "</GroundOverlay>\n"
                          "</kml>\n")
        .arg(xml(name), xml(pngHref))
        .arg(north, 0, 'f', 6)
        .arg(south, 0, 'f', 6)
        .arg(east, 0, 'f', 6)
        .arg(west, 0, 'f', 6);
}

QString MainWindow::swathPlacemarksKml(const std::vector<HailSwath>& swaths, QString* error) {
    if (error) error->clear();
    QString placemarks;
    for (const auto& swath : swaths) {
        const auto ring = hailSwathHull(swath);
        if (ring.size() < 3) continue;
        // KML color is aabbggrr; tier tints match the map swath colors.
        const QString color = swath.maxTier >= 3   ? QStringLiteral("c8c850ff")
                              : swath.maxTier == 2 ? QStringLiteral("c8ffe040")
                                                   : QStringLiteral("c8dcb478");
        QString coords;
        for (const auto& [lat, lon] : ring) {
            if (!std::isfinite(lat) || !std::isfinite(lon)) continue;
            coords += QStringLiteral("%1,%2,0 ").arg(lon, 0, 'f', 5).arg(lat, 0, 'f', 5);
        }
        // Close the ring for strict parsers.
        if (!ring.empty())
            coords += QStringLiteral("%1,%2,0 ").arg(ring.front().second, 0, 'f', 5)
                          .arg(ring.front().first, 0, 'f', 5);
        if (coords.isEmpty()) continue;
        placemarks += QStringLiteral("<Placemark><name>HAIL SWATH T%1</name>"
                                     "<description>Guidance footprint of persisted hail cores, "
                                     "never a forecast or size.</description>"
                                     "<Style><LineStyle><color>%2</color><width>2</width></LineStyle>"
                                     "<PolyStyle><color>%2</color></PolyStyle></Style>"
                                     "<Polygon><outerBoundaryIs><LinearRing><coordinates>%3"
                                     "</coordinates></LinearRing></outerBoundaryIs></Polygon>"
                                     "</Placemark>\n")
                          .arg(swath.maxTier)
                          .arg(color, coords);
    }
    return placemarks;
}

QString MainWindow::frameWorldFile(const double north, const double south, const double east,
                                  const double west, const int imageWidth, const int imageHeight,
                                  QString* error) {
    if (error) error->clear();
    const auto fail = [error](const QString& message) {
        if (error) *error = message;
        return QString{};
    };
    for (const double edge : {north, south, east, west}) {
        if (!std::isfinite(edge)) return fail(QStringLiteral("Map bounds are not finite yet"));
    }
    if (imageWidth <= 0 || imageHeight <= 0)
        return fail(QStringLiteral("Snapshot has no pixels yet"));
    if (!(north > south)) return fail(QStringLiteral("Map bounds are flipped north/south"));
    if (!(east > west)) return fail(QStringLiteral("Map view crosses the antimeridian"));
    // Pixel-center convention: the top-left pixel's center sits half a pixel
    // inside the corner, and latitude steps negative going down rows.
    const double pixelWidth = (east - west) / static_cast<double>(imageWidth);
    const double pixelHeight = -(north - south) / static_cast<double>(imageHeight);
    return QStringLiteral("%1\n0\n0\n%2\n%3\n%4\n")
        .arg(pixelWidth, 0, 'f', 10)
        .arg(pixelHeight, 0, 'f', 10)
        .arg(west + pixelWidth / 2.0, 0, 'f', 10)
        .arg(north + pixelHeight / 2.0, 0, 'f', 10);
}

void MainWindow::exportFrameKml() {
    if (!map_) return;
    const auto bounds = map_->visibleLonLatBounds();
    QString boundsError;
    if (!bounds.valid) boundsError = QStringLiteral("Map view is not ready for export yet");
    const auto defaultName = QStringLiteral("%1-%2-frame")
                                 .arg(selectedRadarId_, QString::fromUtf8(productDescriptor(map_->product()).shortName.data()));
    const auto kmlPath = QFileDialog::getSaveFileName(this, QStringLiteral("Export frame for GIS"),
                                                      defaultName, QStringLiteral("KML (*.kml)"));
    if (kmlPath.isEmpty()) return;
    if (!bounds.valid) {
        QMessageBox::warning(this, QStringLiteral("Export failed"), boundsError);
        return;
    }
    const auto pngPath = QFileInfo(kmlPath).dir().filePath(
        QFileInfo(kmlPath).completeBaseName() + QStringLiteral(".png"));
    const auto frame = map_->grab();
    if (!frame.save(pngPath, "PNG")) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Could not write %1").arg(pngPath));
        return;
    }
    // Same world-file sidecar as snapshots, so the KML image doubles as a
    // standalone GIS raster. A failed sidecar warns but keeps the KML.
    QString worldError;
    const auto world = frameWorldFile(bounds.north, bounds.south, bounds.east, bounds.west,
                                      frame.width(), frame.height(), &worldError);
    QString worldNote;
    if (world.isEmpty()) {
        worldNote = QStringLiteral(" (no world file: %1)").arg(worldError);
    } else {
        QFile worldFile(QFileInfo(kmlPath).dir().filePath(
            QFileInfo(kmlPath).completeBaseName() + QStringLiteral(".pgw")));
        if (!worldFile.open(QIODevice::WriteOnly | QIODevice::Text) ||
            worldFile.write(world.toUtf8()) != world.toUtf8().size()) {
            worldNote = QStringLiteral(" (world file failed: %1)").arg(worldFile.errorString());
        } else {
            worldNote = QStringLiteral(" + world file");
        }
    }
    const auto overlayName = QStringLiteral("%1 %2 %3")
                                 .arg(selectedRadarId_,
                                      QString::fromUtf8(productDescriptor(map_->product()).shortName.data()),
                                      QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    QString kmlError;
    auto kml = frameGroundOverlayKml(overlayName, QFileInfo(pngPath).fileName(), bounds.north,
                                     bounds.south, bounds.east, bounds.west, &kmlError);
    if (kml.isEmpty()) {
        QFile::remove(pngPath);
        QMessageBox::warning(this, QStringLiteral("Export failed"), kmlError);
        return;
    }
    // Hail-swath vectors ride the same KML so GIS gets footprints plus raster.
    QString swathError;
    const auto placemarks = swathPlacemarksKml(map_->hailSwaths(), &swathError);
    if (!swathError.isEmpty()) {
        QFile::remove(pngPath);
        QMessageBox::warning(this, QStringLiteral("Export failed"), swathError);
        return;
    }
    if (!placemarks.isEmpty()) kml.replace(QStringLiteral("</kml>"), placemarks + QStringLiteral("</kml>"));
    QFile file(kmlPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text) || file.write(kml.toUtf8()) != kml.toUtf8().size()) {
        QFile::remove(pngPath);
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Could not write %1").arg(kmlPath));
        return;
    }
    statusBar()->showMessage(QStringLiteral("Frame exported for GIS: %1 + image%2").arg(kmlPath, worldNote), 5000);
}

void MainWindow::exportCasePack() {
    const auto session = activeSession();
    const QString radar = selectedRadarId();
    if (!session || session->history.empty() || radar.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Export case-pack"),
                                 QStringLiteral("Load a radar volume first, then pack the case."));
        return;
    }
    if (!zipAvailable()) {
        QMessageBox::information(this, QStringLiteral("Export case-pack"),
                                 QStringLiteral("Case-packs need a CappedWeather build with zlib. "
                                                "This build decoded without it."));
        return;
    }
    const auto packPath = QFileDialog::getSaveFileName(this, QStringLiteral("Export case-pack"),
                                                       QStringLiteral("%1-case.cwcase").arg(radar),
                                                       QStringLiteral("Case-pack (*.cwcase)"));
    if (packPath.isEmpty()) return;
    QTemporaryDir staging;
    if (!staging.isValid()) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Could not stage the case-pack"));
        return;
    }
    const auto total = static_cast<int>(session->history.size());
    QProgressDialog progress(QStringLiteral("Packing %1 volumes…").arg(total), QStringLiteral("Cancel"),
                             0, total, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setValue(0);
    CaseManifest manifest;
    manifest.radarId = radar;
    manifest.frameIndex = session->frameIndex;
    manifest.exportedAt = QDateTime::currentDateTimeUtc();
    QVector<QPair<QString, QString>> entries;
    const auto sanitize = [](const QString& raw) {
        QString safe;
        for (const auto ch : raw)
            safe.push_back(ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_') ||
                                   ch == QLatin1Char('.')
                               ? ch
                               : QLatin1Char('_'));
        if (safe.isEmpty()) safe = QStringLiteral("volume");
        return safe;
    };
    for (int i = 0; i < total; ++i) {
        if (progress.wasCanceled()) {
            statusBar()->showMessage(QStringLiteral("Case-pack export cancelled"), 4000);
            return;
        }
        const auto& frame = session->history.at(static_cast<std::size_t>(i));
        const QString zipName =
            QStringLiteral("volumes/%1.cwdv").arg(sanitize(frame.volumeId));
        const QString staged = staging.filePath(zipName);
        QDir().mkpath(QFileInfo(staged).absolutePath());
        bool staged_ok = false;
        if (frame.chunk) {
            staged_ok = spillVolume(*frame.chunk, staged.toStdString());
        } else if (!frame.spilledPath.isEmpty()) {
            staged_ok = QFile::copy(frame.spilledPath, staged);
        }
        if (!staged_ok) {
            QMessageBox::warning(
                this, QStringLiteral("Export failed"),
                QStringLiteral("Could not stage volume %1: it is neither resident nor on disk.")
                    .arg(frame.volumeId));
            return;
        }
        CaseFrame packed;
        packed.volumeId = frame.volumeId;
        packed.dataTime = frame.dataTime;
        packed.chunkCount = frame.chunkCount;
        packed.failedChunks = frame.failedChunks;
        packed.file = zipName;
        manifest.frames.push_back(packed);
        entries.push_back({zipName, staged});
        progress.setValue(i + 1);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }
    for (auto* panel : maps_) {
        CasePanelState state;
        state.radarId = panel->radarId();
        state.product = static_cast<int>(panel->product());
        const auto tilt = panel->elevationFilter();
        state.tilt = tilt ? *tilt : -1;
        manifest.panels.push_back(state);
    }
    int placefileNumber = 0;
    for (const auto& source : placefileSource_->sourceUrls()) {
        const QUrl url(source);
        if (url.isLocalFile()) {
            const QString local = url.toLocalFile();
            if (QFileInfo(local).size() > 2 * 1024 * 1024) continue;  // same 2 MiB guard
            const QString zipName =
                QStringLiteral("placefiles/%1.txt").arg(placefileNumber++);
            const QString staged = staging.filePath(zipName);
            QDir().mkpath(QFileInfo(staged).absolutePath());
            if (!QFile::copy(local, staged)) continue;
            manifest.placefileFiles.push_back(zipName);
            entries.push_back({zipName, staged});
        } else if (url.isValid() && (url.scheme() == QStringLiteral("http") ||
                                     url.scheme() == QStringLiteral("https"))) {
            manifest.placefileUrls.push_back(source);
        }
    }
    QFile manifestFile(staging.filePath(QStringLiteral("manifest.json")));
    if (!manifestFile.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        manifestFile.write(writeCaseManifest(manifest)) <= 0) {
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QStringLiteral("Could not write the case manifest"));
        return;
    }
    manifestFile.close();
    entries.push_front({QStringLiteral("manifest.json"), manifestFile.fileName()});
    progress.setValue(total);
    QString zipError;
    if (!zipPackFiles(entries, packPath, &zipError)) {
        QMessageBox::warning(this, QStringLiteral("Export failed"), zipError);
        return;
    }
    statusBar()->showMessage(
        QStringLiteral("Case-pack exported: %1 volumes for %2").arg(total).arg(radar), 5000);
}

void MainWindow::importCasePack() {
    if (!zipAvailable()) {
        QMessageBox::information(this, QStringLiteral("Import case-pack"),
                                 QStringLiteral("Case-packs need a CappedWeather build with zlib. "
                                                "This build decoded without it."));
        return;
    }
    const auto packPath = QFileDialog::getOpenFileName(this, QStringLiteral("Import case-pack"), {},
                                                       QStringLiteral("Case-pack (*.cwcase)"));
    if (packPath.isEmpty()) return;
    QTemporaryDir unpacked;
    if (!unpacked.isValid()) {
        QMessageBox::warning(this, QStringLiteral("Import failed"),
                             QStringLiteral("Could not stage the case-pack"));
        return;
    }
    QString zipError;
    const auto names = zipExtractFiles(packPath, unpacked.path(), &zipError);
    if (names.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Import failed"),
                             zipError.isEmpty() ? QStringLiteral("Empty case-pack") : zipError);
        return;
    }
    if (!names.contains(QStringLiteral("manifest.json"))) {
        QMessageBox::warning(this, QStringLiteral("Import failed"),
                             QStringLiteral("Case-pack has no manifest"));
        return;
    }
    QFile manifestFile(unpacked.filePath(QStringLiteral("manifest.json")));
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, QStringLiteral("Import failed"), manifestFile.errorString());
        return;
    }
    QString manifestError;
    const auto manifest = parseCaseManifest(manifestFile.readAll(), &manifestError);
    if (!manifest) {
        QMessageBox::warning(this, QStringLiteral("Import failed"), manifestError);
        return;
    }
    for (const auto& frame : manifest->frames) {
        if (!names.contains(frame.file)) {
            QMessageBox::warning(this, QStringLiteral("Import failed"),
                                 QStringLiteral("Case-pack is missing %1").arg(frame.file));
            return;
        }
    }
    const QString radar = manifest->radarId;
    auto session = sessionFor(radar);
    if (!session) return;
    if (!session->history.empty()) {
        const auto answer = QMessageBox::question(
            this, QStringLiteral("Import case-pack"),
            QStringLiteral("Replace the %1 history (%2 volumes) with the packed case (%3 volumes)?")
                .arg(radar)
                .arg(session->history.size())
                .arg(manifest->frames.size()));
        if (answer != QMessageBox::Yes) return;
        for (const auto& frame : session->history) {
            if (!frame.spilledPath.isEmpty()) QFile::remove(frame.spilledPath);
        }
    }
    // Session rebuild is shared with the unit test (populateImportedSession):
    // volumes stage through the spill path and validate before the session
    // is touched, so a bad pack leaves the live history alone.
    session->radarId = radar;
    QString populateError;
    if (!populateImportedSession(*session, *manifest, unpacked.path(), &populateError)) {
        QMessageBox::warning(this, QStringLiteral("Import failed"), populateError);
        return;
    }
    for (int i = 0; i < static_cast<int>(manifest->panels.size()) && i < maps_.size(); ++i) {
        const auto& state = manifest->panels.at(i);
        auto* panel = maps_.at(i);
        if (!state.radarId.isEmpty()) panel->setSelectedRadar(state.radarId);
        if (state.product >= 0 && state.product < static_cast<int>(productDescriptors().size()))
            panel->setProduct(static_cast<ProductKind>(state.product));
        panel->setElevationFilter(state.tilt >= 0 ? std::optional<int>(state.tilt) : std::nullopt);
    }
    for (const auto& file : manifest->placefileFiles) {
        QString placefileError;
        placefileSource_->addLocalFile(unpacked.filePath(file), &placefileError);
    }
    for (const auto& source : manifest->placefileUrls) {
        const QUrl url(source);
        if (url.isValid()) {
            QString urlError;
            placefileSource_->addUrl(url, &urlError);
        }
    }
    if (radar == selectedRadarId_) {
        updateProductAvailability();
        rebuildTiltCombo();
        showFrame(session->frameIndex);
    }
    statusBar()->showMessage(
        QStringLiteral("Case-pack imported: %1 volumes for %2").arg(session->history.size()).arg(radar),
        5000);
}

void MainWindow::downloadOfflinePack() {
    double latitude = 35.0;
    double longitude = -97.0;
    QString centerName = QStringLiteral("Southern Plains");
    if (model_) {
        const auto row = model_->rowForRadar(selectedRadarId_);
        if (row >= 0) {
            const auto& site = model_->siteAt(row);
            if (site.latitude && site.longitude) {
                latitude = *site.latitude;
                longitude = *site.longitude;
                centerName = selectedRadarId_;
            }
        }
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Download offline map pack"));
    dialog.setModal(true);
    auto* layout = new QVBoxLayout(&dialog);
    auto* centerLabel = new QLabel(
        QStringLiteral("Center: %1 (%2, %3). Tiles land in the shared map cache, "
                       "so the chase works with no signal.")
            .arg(centerName)
            .arg(latitude, 0, 'f', 2)
            .arg(longitude, 0, 'f', 2),
        &dialog);
    centerLabel->setWordWrap(true);
    layout->addWidget(centerLabel);
    auto* form = new QFormLayout();
    auto* halfSpin = new QDoubleSpinBox(&dialog);
    halfSpin->setRange(0.5, 8.0);
    halfSpin->setSingleStep(0.5);
    halfSpin->setValue(2.0);
    halfSpin->setSuffix(QStringLiteral("°"));
    form->addRow(QStringLiteral("Half-size"), halfSpin);
    auto* minZoomSpin = new QSpinBox(&dialog);
    minZoomSpin->setRange(0, 12);
    minZoomSpin->setValue(4);
    form->addRow(QStringLiteral("Min zoom"), minZoomSpin);
    auto* maxZoomSpin = new QSpinBox(&dialog);
    maxZoomSpin->setRange(0, 14);
    maxZoomSpin->setValue(8);
    form->addRow(QStringLiteral("Max zoom"), maxZoomSpin);
    layout->addLayout(form);
    auto* estimateLabel = new QLabel(&dialog);
    estimateLabel->setWordWrap(true);
    estimateLabel->setObjectName(QStringLiteral("groupCaption"));
    layout->addWidget(estimateLabel);
    const auto refreshEstimate = [&] {
        const auto plan = planOfflinePack(latitude, longitude, halfSpin->value(),
                                          minZoomSpin->value(), maxZoomSpin->value());
        if (!plan.error.isEmpty()) {
            estimateLabel->setText(plan.error);
            return plan;
        }
        estimateLabel->setText(
            QStringLiteral("%1 tiles, ~%2 MB. Roads stay readable offline to zoom %3.")
                .arg(plan.tiles.size())
                .arg(plan.estimatedBytes / 1048576.0, 0, 'f', 1)
                .arg(plan.maxZoom));
        return plan;
    };
    connect(halfSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog,
            [&](double) { refreshEstimate(); });
    connect(minZoomSpin, qOverload<int>(&QSpinBox::valueChanged), &dialog,
            [&](int) { refreshEstimate(); });
    connect(maxZoomSpin, qOverload<int>(&QSpinBox::valueChanged), &dialog,
            [&](int) { refreshEstimate(); });
    refreshEstimate();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Download"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const auto plan =
        planOfflinePack(latitude, longitude, halfSpin->value(), minZoomSpin->value(),
                        maxZoomSpin->value());
    if (!plan.error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Offline map pack"), plan.error);
        return;
    }
    QProgressDialog progress(QStringLiteral("Caching %1 tiles…").arg(plan.tiles.size()),
                             QStringLiteral("Cancel"), 0,
                             static_cast<int>(plan.tiles.size()) * plan.urlsPerTile, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setValue(0);
    // Local event loop: the packer is async, but this flow is modal like
    // the GIF/WebM exports. The packer outlives the loop via deleteLater.
    QEventLoop wait;
    QString packMessage;
    bool packOk = false;
    auto* packer = new OfflinePacker(this);
    connect(packer, &OfflinePacker::progressed, &progress,
            [&](int done, int) { progress.setValue(done); });
    connect(packer, &OfflinePacker::finished, &wait,
            [&](bool ok, const QString& message) {
                packOk = ok;
                packMessage = message;
                progress.setValue(progress.maximum());
                packer->deleteLater();
                wait.quit();
            });
    connect(&progress, &QProgressDialog::canceled, packer, &OfflinePacker::cancel);
    packer->start(plan);
    wait.exec(QEventLoop::ExcludeUserInputEvents);
    if (packOk) {
        statusBar()->showMessage(QStringLiteral("Offline maps: %1").arg(packMessage), 8000);
    } else if (packMessage != QStringLiteral("Offline pack cancelled")) {
        QMessageBox::warning(this, QStringLiteral("Offline map pack"), packMessage);
    } else {
        statusBar()->showMessage(packMessage, 4000);
    }
}

void MainWindow::openLocalPlacefile() {
    const auto paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("Open GR placefile"), {},
        QStringLiteral("GR placefiles (*.txt *.placefile *.shp);;Shapefiles (*.shp);;Text files (*.txt);;All files (*.*)"));
    if (paths.isEmpty()) return;
    QStringList failures;
    for (const auto& path : paths) {
        QString error;
        if (!placefileSource_->addLocalFile(path, &error))
            failures.push_back(QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), error));
    }
    clearPlacefilesButton_->setEnabled(placefileSource_->sourceCount() > 0);
    if (!failures.isEmpty())
        QMessageBox::warning(this, QStringLiteral("Placefile import"), failures.join(QLatin1Char('\n')));
}

void MainWindow::addPlacefileUrl() {
    bool accepted = false;
    const auto text = QInputDialog::getText(
        this, QStringLiteral("Add placefile URL"),
        QStringLiteral("HTTP(S) URL (refresh cadence is read from the placefile):"),
        QLineEdit::Normal, {}, &accepted).trimmed();
    if (!accepted || text.isEmpty()) return;
    QString error;
    const QUrl url = QUrl::fromUserInput(text);
    if (!placefileSource_->addUrl(url, &error)) {
        QMessageBox::warning(this, QStringLiteral("Placefile URL"), error);
        return;
    }
    if (!placefileUrlContainsCredentials(url)) {
        const auto stored = url.adjusted(QUrl::NormalizePathSegments | QUrl::RemoveUserInfo |
                                         QUrl::RemoveFragment).toString();
        if (!remotePlacefileUrls_.contains(stored)) remotePlacefileUrls_.push_back(stored);
        QSettings().setValue(QStringLiteral("placefiles/urls"), remotePlacefileUrls_);
    } else {
        statusBar()->showMessage(
            QStringLiteral("Credential-bearing placefile URL added for this session only"), 6000);
    }
    clearPlacefilesButton_->setEnabled(true);
}

void MainWindow::clearPlacefiles() {
    placefileSource_->clear();
    remotePlacefileUrls_.clear();
    QSettings().remove(QStringLiteral("placefiles/urls"));
    clearPlacefilesButton_->setEnabled(false);
}

} // namespace cappedweather
