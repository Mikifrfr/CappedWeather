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

void MainWindow::showSettingsDialog() {
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("CappedWeather Settings"));
    auto* layout = new QVBoxLayout(&dialog);
    // 23 form rows plus the alerts group box overflowed a short dialog and
    // pushed OK/Cancel off-screen at any non-default text size. Put the body
    // in a scroll area and cap the height so the button box always stays put.
    auto* settingsScroll = new QScrollArea(&dialog);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setFrameShape(QFrame::NoFrame);
    auto* settingsBody = new QWidget(settingsScroll);
    auto* bodyLayout = new QVBoxLayout(settingsBody);
    bodyLayout->setContentsMargins(0, 0, 8, 0);
    // Grouped sections instead of one 23-row flat form: the flat list made
    // related knobs (all six GLM rows, all seven network rows) blur together.
    const auto makeSection = [&dialog, bodyLayout](const QString& title) {
        auto* group = new QGroupBox(title, &dialog);
        auto* sectionForm = new QFormLayout(group);
        bodyLayout->addWidget(group);
        return sectionForm;
    };
    auto* displayForm = makeSection(QStringLiteral("Display"));
    auto* chaseForm = makeSection(QStringLiteral("Chase"));
    auto* timelineForm = makeSection(QStringLiteral("Timeline"));
    auto* networkForm = makeSection(QStringLiteral("Network"));
    auto* glmForm = makeSection(QStringLiteral("Lightning (GLM)"));
    auto* cacheForm = makeSection(QStringLiteral("Map cache"));
    auto* basemapForm = makeSection(QStringLiteral("Basemap"));
    auto* themeCombo = new QComboBox(&dialog);
    themeCombo->addItem(appThemeName(AppTheme::Classic), static_cast<int>(AppTheme::Classic));
    themeCombo->addItem(appThemeName(AppTheme::Prototype), static_cast<int>(AppTheme::Prototype));
    themeCombo->setCurrentIndex(themeCombo->findData(static_cast<int>(theme_)));
    themeCombo->setToolTip(QStringLiteral("Switch the application identity live. Squall is the redesign prototype."));
    auto* fontScale = new QSpinBox(&dialog);
    fontScale->setRange(80, 150);
    fontScale->setSuffix(QStringLiteral(" %"));
    fontScale->setSingleStep(5);
    fontScale->setValue(static_cast<int>(std::round(fontScale_ * 100.0)));
    fontScale->setToolTip(QStringLiteral(
        "Scales map HUD text and UI type live, no restart. Theme-pinned chrome (dock titles, badges, tabs) stays fixed."));
    auto* chaseCheck = new QCheckBox(QStringLiteral("Select the nearest radar to the chase position"), &dialog);
    chaseCheck->setChecked(chaseMode_);
    auto* latitude = new QDoubleSpinBox(&dialog);
    latitude->setRange(-90.0, 90.0);
    latitude->setDecimals(5);
    latitude->setValue(chaseLatitude_);
    auto* longitude = new QDoubleSpinBox(&dialog);
    longitude->setRange(-180.0, 180.0);
    longitude->setDecimals(5);
    longitude->setValue(chaseLongitude_);
    auto* detectButton = new QPushButton(QStringLiteral("Detect from IP"), &dialog);
    detectButton->setToolTip(QStringLiteral("Coarse: query a public IP geolocation service and populate the chase coords"));
    auto* chaseRow = new QHBoxLayout();
    chaseRow->addWidget(detectButton);
    chaseRow->addStretch(1);
    auto* frames = new QSpinBox(&dialog);
    frames->setRange(2, 32);
    frames->setValue(maximumHistoryFrames_);
    frames->setToolTip(QStringLiteral("Volumes kept in memory for looping. Above ~24 uses significant RAM."));
    auto* volumes = new QSpinBox(&dialog);
    volumes->setRange(2, 16);
    volumes->setValue(historyVolumeCount_);
    volumes->setToolTip(QStringLiteral("How many past volumes to fetch for the timeline."));
    auto* contact = new QLineEdit(QSettings().value(QStringLiteral("network/contact")).toString(), &dialog);
    contact->setPlaceholderText(QStringLiteral("Email or project URL for public-service requests"));
    auto* synchronize = new QCheckBox(QStringLiteral("Link pan and zoom across radar panels"), &dialog);
    synchronize->setChecked(synchronizePanels_);
    auto* parallelChunks = new QSpinBox(&dialog);
    parallelChunks->setRange(1, 16);
    parallelChunks->setValue(QSettings().value(QStringLiteral("network/parallelChunks"), 10).toInt());
    auto* timeout = new QSpinBox(&dialog);
    timeout->setRange(5, 120);
    timeout->setSuffix(QStringLiteral(" s"));
    timeout->setValue(QSettings().value(QStringLiteral("network/timeoutSeconds"), 30).toInt());
    auto* retries = new QSpinBox(&dialog);
    retries->setRange(0, 5);
    retries->setValue(QSettings().value(QStringLiteral("network/retries"), 2).toInt());
    auto* backoff = new QSpinBox(&dialog);
    backoff->setRange(100, 5000);
    backoff->setSingleStep(100);
    backoff->setSuffix(QStringLiteral(" ms"));
    backoff->setValue(QSettings().value(QStringLiteral("network/retryBackoffMs"), 250).toInt());
    auto* radarRefresh = new QSpinBox(&dialog);
    radarRefresh->setRange(30, 600);
    radarRefresh->setSuffix(QStringLiteral(" s"));
    radarRefresh->setValue(QSettings().value(QStringLiteral("network/radarRefreshSeconds"), 60).toInt());
    auto* overlayRefresh = new QSpinBox(&dialog);
    overlayRefresh->setRange(30, 600);
    overlayRefresh->setSuffix(QStringLiteral(" s"));
    overlayRefresh->setValue(QSettings().value(QStringLiteral("network/overlayRefreshSeconds"), 60).toInt());
    auto* lightningRefresh = new QSpinBox(&dialog);
    lightningRefresh->setRange(10, 300);
    lightningRefresh->setSuffix(QStringLiteral(" s"));
    lightningRefresh->setValue(QSettings().value(QStringLiteral("lightning/refreshSeconds"), 20).toInt());
    auto* lightningBackfill = new QSpinBox(&dialog);
    lightningBackfill->setRange(13, 60);
    lightningBackfill->setSuffix(QStringLiteral(" min"));
    lightningBackfill->setValue(QSettings().value(QStringLiteral("lightning/backfillMinutes"), 18).toInt());
    lightningBackfill->setToolTip(QStringLiteral("How much GLM history to pull on first start (minutes)"));
    auto* lightningCell = new QDoubleSpinBox(&dialog);
    lightningCell->setRange(0.05, 1.0);
    lightningCell->setSingleStep(0.05);
    lightningCell->setDecimals(2);
    lightningCell->setSuffix(QStringLiteral(" deg"));
    lightningCell->setValue(QSettings().value(QStringLiteral("lightning/cellSizeDeg"), 0.25).toDouble());
    lightningCell->setToolTip(QStringLiteral("Spatial binning size for the flash-rate grid (degrees lat/lon)"));
    auto* lightningRate = new QDoubleSpinBox(&dialog);
    lightningRate->setRange(1.0, 100.0);
    lightningRate->setSuffix(QStringLiteral(" flashes/min"));
    lightningRate->setValue(QSettings().value(QStringLiteral("lightning/minFlashRate"), 12.0).toDouble());
    lightningRate->setToolTip(QStringLiteral("Cells below this flash rate are not eligible for jump detection"));
    auto* lightningSigma = new QDoubleSpinBox(&dialog);
    lightningSigma->setRange(1.0, 10.0);
    lightningSigma->setSingleStep(0.25);
    lightningSigma->setSuffix(QStringLiteral(" sigma"));
    lightningSigma->setValue(QSettings().value(QStringLiteral("lightning/sigmaThreshold"), 2.0).toDouble());
    lightningSigma->setToolTip(QStringLiteral("Sigma threshold for a flash-rate change to count as a jump"));
    auto* lightningWindow = new QDoubleSpinBox(&dialog);
    lightningWindow->setRange(5.0, 30.0);
    lightningWindow->setSuffix(QStringLiteral(" min"));
    lightningWindow->setValue(QSettings().value(QStringLiteral("lightning/sigmaWindowMinutes"), 10.0).toDouble());
    lightningWindow->setToolTip(QStringLiteral("Window over which the flash-rate sigma is computed"));
    auto* memoryCache = new QSpinBox(&dialog);
    memoryCache->setRange(8, 256);
    memoryCache->setSuffix(QStringLiteral(" MB/panel"));
    memoryCache->setValue(QSettings().value(QStringLiteral("cache/memoryMbPerPanel"), 32).toInt());
    auto* diskCache = new QSpinBox(&dialog);
    diskCache->setRange(16, 1024);
    diskCache->setSuffix(QStringLiteral(" MB/panel"));
    diskCache->setValue(QSettings().value(QStringLiteral("cache/diskMbPerPanel"), 64).toInt());
    // Basemap provider + API key. The key lives in the user's own settings
    // (registry/plist/ini), never in the install dir, so updates keep it.
    auto* basemapProvider = new QComboBox(&dialog);
    basemapProvider->addItem(basemapProviderName(BasemapProvider::CartoDark),
                             static_cast<int>(BasemapProvider::CartoDark));
    basemapProvider->addItem(basemapProviderName(BasemapProvider::CartoLight),
                             static_cast<int>(BasemapProvider::CartoLight));
    basemapProvider->addItem(basemapProviderName(BasemapProvider::EsriDark),
                             static_cast<int>(BasemapProvider::EsriDark));
    basemapProvider->addItem(basemapProviderName(BasemapProvider::Custom),
                             static_cast<int>(BasemapProvider::Custom));
    basemapProvider->setCurrentIndex(
        basemapProvider->findData(QSettings().value(QStringLiteral("basemap/provider"), 0).toInt()));
    basemapProvider->setToolTip(QStringLiteral(
        "CARTO serves the map from your own free key (no shared keyless endpoint). "
        "Esri Dark Gray is the pre-CARTO fallback."));
    auto* basemapKey = new QLineEdit(&dialog);
    basemapKey->setEchoMode(QLineEdit::Password);
    basemapKey->setPlaceholderText(QStringLiteral("Free key from carto.com/basemaps/apikey"));
    basemapKey->setText(QSettings().value(QStringLiteral("basemap/apiKey")).toString());
    basemapKey->setToolTip(QStringLiteral(
        "Stored in your user settings, so app updates never ask for it again. "
        "Sent only to the tile endpoint as ?key=. Without a key the map "
        "uses Esri instead of watermarked CARTO tiles."));
    auto* basemapTemplate = new QLineEdit(&dialog);
    basemapTemplate->setPlaceholderText(
        QStringLiteral("https://tiles.example.com/{z}/{x}/{y}.png?key={key}"));
    basemapTemplate->setText(QSettings().value(QStringLiteral("basemap/customTemplate")).toString());
    auto* basemapCredit = new QLineEdit(&dialog);
    basemapCredit->setPlaceholderText(QStringLiteral("(c) OpenStreetMap contributors"));
    basemapCredit->setText(QSettings().value(QStringLiteral("basemap/customAttribution")).toString());
    const auto syncBasemapRows = [basemapProvider, basemapTemplate, basemapCredit] {
        const bool custom = basemapProvider->currentData().toInt() ==
                            static_cast<int>(BasemapProvider::Custom);
        basemapTemplate->setEnabled(custom);
        basemapCredit->setEnabled(custom);
    };
    connect(basemapProvider, &QComboBox::currentIndexChanged, &dialog,
            [syncBasemapRows](int) { syncBasemapRows(); });
    syncBasemapRows();
    displayForm->addRow(QStringLiteral("Theme"), themeCombo);
    displayForm->addRow(QStringLiteral("Interface text scale"), fontScale);
    displayForm->addRow(QStringLiteral("Multi-panel"), synchronize);
    chaseForm->addRow(QStringLiteral("Chase mode"), chaseCheck);
    chaseForm->addRow(QStringLiteral("Chase latitude"), latitude);
    chaseForm->addRow(QStringLiteral("Chase longitude"), longitude);
    chaseForm->addRow(QString(), chaseRow);
    connect(detectButton, &QPushButton::clicked, &dialog, [&dialog, latitude, longitude, detectButton]() {
        detectButton->setEnabled(false);
        detectButton->setText(QStringLiteral("Detecting…"));
        auto* nam = new QNetworkAccessManager(&dialog);
        auto* reply = nam->get(makeRequest(QUrl(QStringLiteral("https://ipwho.is/")),
                                           QStringLiteral("application/json"),
                                           QStringLiteral(" (chase-position detection)")));
        QTimer::singleShot(10'000, reply, [reply]() {
            if (reply->isRunning()) reply->abort();
        });
        QObject::connect(reply, &QNetworkReply::finished, &dialog, [&dialog, reply, nam,
                                                                             latitude, longitude, detectButton]() {
            detectButton->setEnabled(true);
            detectButton->setText(QStringLiteral("Detect from IP"));
            if (reply->error() != QNetworkReply::NoError) {
                QMessageBox::warning(&dialog, QStringLiteral("Detect from IP"),
                                     QStringLiteral("Geolocation lookup failed: %1").arg(reply->errorString()));
            } else {
                QJsonParseError parseError;
                const auto document = QJsonDocument::fromJson(reply->readAll(), &parseError);
                if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
                    QMessageBox::warning(&dialog, QStringLiteral("Detect from IP"),
                                         QStringLiteral("Geolocation response was not valid JSON"));
                } else {
                    const auto obj = document.object();
                    const auto lat = obj.value(QStringLiteral("latitude")).toDouble(-1000.0);
                    const auto lon = obj.value(QStringLiteral("longitude")).toDouble(-1000.0);
                    const auto okLat = lat >= -90.0 && lat <= 90.0;
                    const auto okLon = lon >= -180.0 && lon <= 180.0;
                    if (okLat) latitude->setValue(lat);
                    if (okLon) longitude->setValue(lon);
                    if (!okLat || !okLon) {
                        QMessageBox::warning(&dialog, QStringLiteral("Detect from IP"),
                                             QStringLiteral("Response did not include valid latitude/longitude"));
                    } else {
                        QMessageBox::information(&dialog, QStringLiteral("Detect from IP"),
                                                 QStringLiteral("Approximate position set to %1, %2 (city-level, not GPS-grade).")
                                                     .arg(lat, 0, 'f', 4).arg(lon, 0, 'f', 4));
                    }
                }
            }
            reply->deleteLater();
            nam->deleteLater();
        });
    });
    timelineForm->addRow(QStringLiteral("Frames kept in memory"), frames);
    timelineForm->addRow(QStringLiteral("Volumes loaded for playback"), volumes);
    frames->setToolTip(QStringLiteral("Applies immediately; excess frames spill to disk."));
    volumes->setToolTip(QStringLiteral("Applies immediately to the next history load."));
    networkForm->addRow(QStringLiteral("Network contact"), contact);
    networkForm->addRow(QStringLiteral("Parallel radar chunks"), parallelChunks);
    networkForm->addRow(QStringLiteral("Request timeout"), timeout);
    networkForm->addRow(QStringLiteral("Chunk retries"), retries);
    networkForm->addRow(QStringLiteral("Initial retry backoff"), backoff);
    networkForm->addRow(QStringLiteral("Radar refresh"), radarRefresh);
    networkForm->addRow(QStringLiteral("Warning/report refresh"), overlayRefresh);
    contact->setToolTip(QStringLiteral("Applies immediately to new requests."));
    parallelChunks->setToolTip(QStringLiteral("Applies immediately to new requests."));
    timeout->setToolTip(QStringLiteral("Applies immediately to new requests."));
    retries->setToolTip(QStringLiteral("Applies immediately to new requests."));
    backoff->setToolTip(QStringLiteral("Applies immediately to new requests."));
    radarRefresh->setToolTip(QStringLiteral("Applies immediately; restarts the refresh timer."));
    overlayRefresh->setToolTip(QStringLiteral("Applies immediately; restarts the refresh timer."));
    glmForm->addRow(QStringLiteral("GLM refresh"), lightningRefresh);
    glmForm->addRow(QStringLiteral("GLM initial history"), lightningBackfill);
    glmForm->addRow(QStringLiteral("GLM cell size"), lightningCell);
    glmForm->addRow(QStringLiteral("GLM minimum rate"), lightningRate);
    glmForm->addRow(QStringLiteral("GLM jump threshold"), lightningSigma);
    glmForm->addRow(QStringLiteral("GLM sigma window"), lightningWindow);
    cacheForm->addRow(QStringLiteral("Map memory cache (restart)"), memoryCache);
    cacheForm->addRow(QStringLiteral("Map disk cache (restart)"), diskCache);
    basemapForm->addRow(QStringLiteral("Provider"), basemapProvider);
    basemapForm->addRow(QStringLiteral("CARTO API key"), basemapKey);
    basemapForm->addRow(QStringLiteral("Custom template"), basemapTemplate);
    basemapForm->addRow(QStringLiteral("Custom attribution"), basemapCredit);
    // One-click radar-mosaic presets for the Custom slot (keyless by design:
    // IEM US NEXRAD mosaic, RainViewer global mosaic which blends ECCC
    // radars over Canada). Documented in docs/europe-sources.md.
    auto* presetRow = new QWidget(&dialog);
    auto* presetLayout = new QHBoxLayout(presetRow);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    auto* iemButton = new QPushButton(QStringLiteral("IEM US mosaic"), presetRow);
    iemButton->setToolTip(QStringLiteral("Fill the Custom template with the Iowa Environmental Mesonet "
                                          "NEXRAD mosaic (no key needed)."));
    auto* rainviewerButton = new QPushButton(QStringLiteral("RainViewer global"), presetRow);
    rainviewerButton->setToolTip(QStringLiteral("Fetch the latest RainViewer frame list (anonymous) and fill "
                                                "the Custom template with the newest global mosaic, "
                                                "including Canadian ECCC radars."));
    auto* presetStatus = new QLabel(presetRow);
    presetStatus->setWordWrap(true);
    presetLayout->addWidget(iemButton);
    presetLayout->addWidget(rainviewerButton);
    presetLayout->addWidget(presetStatus, 1);
    basemapForm->addRow(QStringLiteral("Mosaic presets"), presetRow);
    connect(iemButton, &QPushButton::clicked, &dialog,
            [basemapProvider, basemapTemplate, basemapCredit, presetStatus, syncBasemapRows] {
                const auto presets = basemapPresets();
                if (presets.isEmpty()) return;
                basemapProvider->setCurrentIndex(
                    basemapProvider->findData(static_cast<int>(BasemapProvider::Custom)));
                basemapTemplate->setText(presets.front().templateUrl);
                basemapCredit->setText(presets.front().attribution);
                syncBasemapRows();
                presetStatus->setText(QStringLiteral("IEM template filled. Apply with OK."));
            });
    connect(rainviewerButton, &QPushButton::clicked, &dialog,
            [basemapProvider, basemapTemplate, basemapCredit, presetStatus, syncBasemapRows,
             rainviewerButton] {
                rainviewerButton->setEnabled(false);
                presetStatus->setText(QStringLiteral("Fetching RainViewer frames…"));
                auto* nam = new QNetworkAccessManager(rainviewerButton);
                auto* reply = nam->get(makeRequest(
                    QUrl(QStringLiteral("https://api.rainviewer.com/public/weather-maps.json")),
                    QStringLiteral("application/json"), QStringLiteral(" (basemap preset)")));
                QTimer::singleShot(15'000, reply, [reply]() {
                    if (reply->isRunning()) reply->abort();
                });
                QObject::connect(
                    reply, &QNetworkReply::finished, rainviewerButton,
                    [reply, nam, basemapProvider, basemapTemplate, basemapCredit, presetStatus,
                     syncBasemapRows, rainviewerButton]() {
                        rainviewerButton->setEnabled(true);
                        if (reply->error() != QNetworkReply::NoError) {
                            presetStatus->setText(QStringLiteral("RainViewer fetch failed: %1")
                                                      .arg(reply->errorString()));
                            reply->deleteLater();
                            nam->deleteLater();
                            return;
                        }
                        QString error;
                        const auto templateUrl = rainviewerTileTemplate(reply->readAll(), &error);
                        reply->deleteLater();
                        nam->deleteLater();
                        if (templateUrl.isEmpty()) {
                            presetStatus->setText(
                                QStringLiteral("RainViewer resolve failed: %1").arg(error));
                            return;
                        }
                        basemapProvider->setCurrentIndex(basemapProvider->findData(
                            static_cast<int>(BasemapProvider::Custom)));
                        basemapTemplate->setText(templateUrl);
                        basemapCredit->setText(QStringLiteral(
                            "Radar (c) RainViewer + ECCC/NWS/data providers"));
                        syncBasemapRows();
                        presetStatus->setText(
                            QStringLiteral("RainViewer template filled. Apply with OK."));
                    });
            });
    memoryCache->setToolTip(QStringLiteral("Requires restart: the map tile store reads this once at first use."));
    diskCache->setToolTip(QStringLiteral("Requires restart: the map tile store reads this once at first use."));

    // ---- Alerts section --------------------------------------------------
    auto* alertsGroup = new QGroupBox(QStringLiteral("Alerts"), &dialog);
    auto* alertsLayout = new QFormLayout(alertsGroup);
    auto* alertsEnabled = new QCheckBox(QStringLiteral("Enable warning and lightning jump alerts"), &dialog);
    // Sound, notification, severity, age, and geo filter live in the sidebar
    // Layers group; only the advanced knobs remain here.
    auto* alertsEventFilter = new QCheckBox(QStringLiteral("Only alert on selected NWS event types"), &dialog);
    auto* alertsEventList = new QLineEdit(&dialog);
    alertsEventList->setPlaceholderText(
        QStringLiteral("Comma-separated, e.g. Tornado Warning, Severe Thunderstorm Warning, Flash Flood Warning"));
    auto* alertsSigma = new QDoubleSpinBox(&dialog);
    alertsSigma->setRange(1.0, 10.0);
    alertsSigma->setSuffix(QStringLiteral(" sigma"));
    alertsSigma->setSingleStep(0.25);
    auto* alertsSuppression = new QSpinBox(&dialog);
    alertsSuppression->setRange(1, 240);
    alertsSuppression->setSuffix(QStringLiteral(" min"));
    alertsSuppression->setSingleStep(1.0);
    alertsSuppression->setToolTip(
        QStringLiteral("Repeat alerts for the same warning/cell only after this long."));
    auto* alertsSoundPath = new QLineEdit(&dialog);
    alertsSoundPath->setPlaceholderText(QStringLiteral("(uses system beep when empty)"));
    auto* alertsBrowseButton = new QToolButton(&dialog);
    alertsBrowseButton->setText(QStringLiteral("Browse…"));
    auto* alertsCirculations = new QCheckBox(QStringLiteral("TVS/mesocyclone marker alerts (guidance)"), &dialog);
    alertsCirculations->setToolTip(QStringLiteral(
        "Opt-in: notify for persisted rotation markers (TVS at Severe+, meso at Moderate+). "
        "Always labeled guidance, never a warning. Off by default."));
    auto* alertsTestButton = new QPushButton(QStringLiteral("Test alert"), &dialog);

    // Populate from AlertCenter's current config.
    if (alertCenter_) {
        const auto cfg = alertCenter_->config();
        alertsEnabled->setChecked(cfg.enabled);
        alertsEventFilter->setChecked(cfg.eventFilterEnabled);
        alertsEventList->setText(cfg.eventFilter.join(QStringLiteral(", ")));
        alertsSigma->setValue(cfg.lightningSigmaThreshold);
        alertsSuppression->setValue(cfg.repeatSuppressionMinutes);
        alertsSoundPath->setText(cfg.customSoundPath);
        alertsCirculations->setChecked(cfg.circulationAlertsEnabled);
    }

    auto* alertsSoundRow = new QHBoxLayout();
    alertsSoundRow->addWidget(alertsSoundPath, 1);
    alertsSoundRow->addWidget(alertsBrowseButton);
    auto* alertsSoundContainer = new QWidget(&dialog);
    alertsSoundContainer->setLayout(alertsSoundRow);

    alertsLayout->addRow(alertsEnabled);
    alertsLayout->addRow(alertsCirculations);
    alertsLayout->addRow(alertsEventFilter);
    alertsLayout->addRow(QStringLiteral("Event filter list"), alertsEventList);
    alertsLayout->addRow(QStringLiteral("Lightning jump threshold"), alertsSigma);
    alertsLayout->addRow(QStringLiteral("Suppress repeats for"), alertsSuppression);
    alertsLayout->addRow(QStringLiteral("Custom sound (.wav)"), alertsSoundContainer);
    alertsLayout->addRow(alertsTestButton);
    bodyLayout->addWidget(alertsGroup);

    connect(alertsBrowseButton, &QToolButton::clicked, &dialog, [&dialog, alertsSoundPath]() {
        const auto path = QFileDialog::getOpenFileName(&dialog, QStringLiteral("Choose alert sound"),
                                                       {}, QStringLiteral("WAV files (*.wav)"));
        if (!path.isEmpty()) alertsSoundPath->setText(path);
    });
    connect(alertsTestButton, &QPushButton::clicked, &dialog, [this]() {
        if (alertCenter_) alertCenter_->triggerTestAlert();
    });

    auto* alertNote = new QLabel(QStringLiteral(
        "Alerts are deduplicated by NWS alert id and lightning cell key for the suppression window. "
        "The first sync after startup only records what is already active without notifying, and "
        "warnings older than the age limit are logged silently. "
        "The geo filter uses the selected radar's location, or the chase point when chase mode is on."),
        &dialog);
    alertNote->setWordWrap(true);
    bodyLayout->addWidget(alertNote);
    bodyLayout->addStretch(1);
    settingsScroll->setWidget(settingsBody);
    layout->addWidget(settingsScroll, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    // The scroll-area body reports a tiny sizeHint by design (it scrolls, so
    // it never asks to fit its content). Sizing from dialog.height() therefore
    // collapses to a postage stamp. Size from the screen instead, same pattern
    // as the main-window default, with a minimum so OK/Cancel stay reachable.
    if (const auto* screen = QGuiApplication::primaryScreen()) {
        const auto available = screen->availableGeometry();
        dialog.resize(560, std::clamp(available.height() - 120, 480, 680));
    } else {
        dialog.resize(560, 680);
    }
    dialog.setMinimumSize(480, 400);
    if (dialog.exec() != QDialog::Accepted) return;

    chaseMode_ = chaseCheck->isChecked();
    applyTheme(appThemeFromInt(themeCombo->currentData().toInt()));
    applyFontScale(fontScale->value() / 100.0);
    chaseLatitude_ = latitude->value();
    chaseLongitude_ = longitude->value();
    maximumHistoryFrames_ = frames->value();
    historyVolumeCount_ = volumes->value();
    synchronizePanels_ = synchronize->isChecked();
    QSettings networkSettings;
    networkSettings.setValue(QStringLiteral("network/contact"), contact->text().trimmed());
    networkSettings.setValue(QStringLiteral("network/parallelChunks"), parallelChunks->value());
    networkSettings.setValue(QStringLiteral("network/timeoutSeconds"), timeout->value());
    networkSettings.setValue(QStringLiteral("network/retries"), retries->value());
    networkSettings.setValue(QStringLiteral("network/retryBackoffMs"), backoff->value());
    networkSettings.setValue(QStringLiteral("network/radarRefreshSeconds"), radarRefresh->value());
    networkSettings.setValue(QStringLiteral("network/overlayRefreshSeconds"), overlayRefresh->value());
    networkSettings.setValue(QStringLiteral("lightning/refreshSeconds"), lightningRefresh->value());
    networkSettings.setValue(QStringLiteral("lightning/backfillMinutes"), lightningBackfill->value());
    networkSettings.setValue(QStringLiteral("lightning/cellSizeDeg"), lightningCell->value());
    networkSettings.setValue(QStringLiteral("lightning/minFlashRate"), lightningRate->value());
    networkSettings.setValue(QStringLiteral("lightning/sigmaThreshold"), lightningSigma->value());
    networkSettings.setValue(QStringLiteral("lightning/sigmaWindowMinutes"), lightningWindow->value());
    networkSettings.setValue(QStringLiteral("cache/memoryMbPerPanel"), memoryCache->value());
    networkSettings.setValue(QStringLiteral("cache/diskMbPerPanel"), diskCache->value());
    const auto oldBasemapProvider = networkSettings.value(QStringLiteral("basemap/provider"), 0).toInt();
    const auto oldBasemapKey = networkSettings.value(QStringLiteral("basemap/apiKey")).toString();
    const auto oldBasemapTemplate =
        networkSettings.value(QStringLiteral("basemap/customTemplate")).toString();
    const auto oldBasemapCredit =
        networkSettings.value(QStringLiteral("basemap/customAttribution")).toString();
    networkSettings.setValue(QStringLiteral("basemap/provider"), basemapProvider->currentData().toInt());
    networkSettings.setValue(QStringLiteral("basemap/apiKey"), basemapKey->text().trimmed());
    networkSettings.setValue(QStringLiteral("basemap/customTemplate"),
                             basemapTemplate->text().trimmed());
    networkSettings.setValue(QStringLiteral("basemap/customAttribution"),
                             basemapCredit->text().trimmed());
    if (basemapProvider->currentData().toInt() != oldBasemapProvider ||
        basemapKey->text().trimmed() != oldBasemapKey ||
        basemapTemplate->text().trimmed() != oldBasemapTemplate ||
        basemapCredit->text().trimmed() != oldBasemapCredit) {
        // New endpoint or key: drop cached tiles so every panel refetches
        // from it instead of showing the old provider's layers.
        RadarMapCanvas::clearSharedTileCache();
        for (auto* map : maps_)
            if (map) map->update();
    }
    refreshTimer_->setInterval(radarRefresh->value() * 1000);
    overlayRefreshTimer_->setInterval(overlayRefresh->value() * 1000);
    glmSource_->configure(glmConfigFromSettings());
    glmSource_->refresh();
    for (const auto& session : radarSessions_) enforceSpillBudget(*session);
    saveSettings();
    if (chaseMode_) selectNearestChaseRadar();
    if (alertCenter_) {
        alertCenter_->setChaseMode(chaseMode_, chaseLatitude_, chaseLongitude_);
        pushProximityFilterToCanvases();
        AlertConfig cfg = alertCenter_->config();
        cfg.enabled = alertsEnabled->isChecked();
        cfg.circulationAlertsEnabled = alertsCirculations->isChecked();
        cfg.eventFilterEnabled = alertsEventFilter->isChecked();
        cfg.lightningSigmaThreshold = alertsSigma->value();
        cfg.repeatSuppressionMinutes = alertsSuppression->value();
        cfg.customSoundPath = alertsSoundPath->text().trimmed();
        QStringList events;
        for (const auto& token : alertsEventList->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const auto trimmed = token.trimmed();
            if (!trimmed.isEmpty()) events.push_back(trimmed);
        }
        cfg.eventFilter = events;
        alertCenter_->setConfig(cfg);
        alertCenter_->clearMemory(); // so old suppressions don't carry over the new config silently
    }
}

void MainWindow::showScanDiagnostics() {
    if (scanDialog_) {
        populateScanDialog();
        scanDialog_->show();
        scanDialog_->raise();
        scanDialog_->activateWindow();
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setModal(false);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(680, 420);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    scanSummary_ = new QLabel(dialog);
    scanSummary_->setWordWrap(true);
    scanSummary_->setObjectName(QStringLiteral("groupCaption"));
    layout->addWidget(scanSummary_);
    scanTable_ = new QTableWidget(dialog);
    scanTable_->setColumnCount(9);
    scanTable_->setHorizontalHeaderLabels({QStringLiteral("Tilt"), QStringLiteral("El"),
                                           QStringLiteral("Rays"), QStringLiteral("Max gap"),
                                           QStringLiteral("VAD wind"), QStringLiteral("Ht MSL"),
                                           QStringLiteral("Gates"), QStringLiteral("RMSE"),
                                           QStringLiteral("Fit")});
    scanTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    scanTable_->verticalHeader()->setVisible(false);
    scanTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    scanTable_->setSelectionMode(QAbstractItemView::NoSelection);
    layout->addWidget(scanTable_, 1);
    auto* note = new QLabel(
        QStringLiteral("VAD is a layer-mean sine fit on dealiased velocity: guidance only, never "
                       "warnings. Poor and Invalid fits stay visible with their RMSE so a bad fit "
                       "never reads as calm air."),
        dialog);
    note->setWordWrap(true);
    note->setObjectName(QStringLiteral("groupCaption"));
    layout->addWidget(note);
    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    auto* refreshButton = new QToolButton(dialog);
    refreshButton->setText(QStringLiteral("Refresh"));
    connect(refreshButton, &QToolButton::clicked, this, [this] { populateScanDialog(); });
    buttons->addWidget(refreshButton);
    auto* closeButton = new QToolButton(dialog);
    closeButton->setText(QStringLiteral("Close"));
    connect(closeButton, &QToolButton::clicked, dialog, &QDialog::close);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);
    scanDialog_ = dialog;
    connect(dialog, &QObject::destroyed, this, [this] {
        scanTable_ = nullptr;
        scanSummary_ = nullptr;
    });
    populateScanDialog();
    dialog->show();
}

void MainWindow::refreshScanDialog() {
    if (!scanDialog_) return;
    populateScanDialog();
}

void MainWindow::showSoundingDialog() {
    if (soundingDialog_) {
        soundingDialog_->show();
        soundingDialog_->raise();
        soundingDialog_->activateWindow();
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setModal(false);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QStringLiteral("Sounding hodograph"));
    dialog->resize(470, 660);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    auto* topRow = new QHBoxLayout();
    auto* stationField = new QLineEdit(dialog);
    stationField->setPlaceholderText(QStringLiteral("RAOB site, e.g. KOUN"));
    stationField->setMaxLength(4);
    stationField->setMaximumWidth(90);
    stationField->setText(QSettings().value(QStringLiteral("sounding/station")).toString());
    stationField->setToolTip(QStringLiteral("Radiosonde site ICAO. Stored in your settings."));
    auto* timeLabel = new QLabel(QStringLiteral("—"), dialog);
    timeLabel->setObjectName(QStringLiteral("groupCaption"));
    auto* fetchButton = new QToolButton(dialog);
    fetchButton->setText(QStringLiteral("Fetch"));
    topRow->addWidget(new QLabel(QStringLiteral("Station:"), dialog));
    topRow->addWidget(stationField);
    topRow->addWidget(timeLabel, 1);
    topRow->addWidget(fetchButton);
    layout->addLayout(topRow);
    auto* hodo = new HodographWidget(dialog);
    layout->addWidget(hodo, 1);
    auto* readout = new QLabel(QStringLiteral("No sounding loaded yet."), dialog);
    readout->setWordWrap(true);
    readout->setObjectName(QStringLiteral("groupCaption"));
    readout->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(readout);
    auto* status = new QLabel(dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* note = new QLabel(
        QStringLiteral("Observed-wind ground truth for the VAD storm-relative helicity: the same "
                       "pair-sum integrates both, so any gap between them is wind error, not math. "
                       "Null winds never steer. Guidance only, never warnings."),
        dialog);
    note->setWordWrap(true);
    note->setObjectName(QStringLiteral("groupCaption"));
    layout->addWidget(note);
    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    auto* closeButton = new QToolButton(dialog);
    closeButton->setText(QStringLiteral("Close"));
    connect(closeButton, &QToolButton::clicked, dialog, &QDialog::close);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    // Shared refresh: hodograph + freezing level + sounding-vs-VAD SRH.
    // Storm motion comes from the current volume (same choice the scan
    // dialog prints); without a volume the SRH rows say so.
    auto refreshReadout = [this, hodo, readout](const Sounding& sounding) {
        hodo->setSounding(sounding);
        if (sounding.levels.empty()) {
            readout->setText(QStringLiteral("No sounding loaded yet."));
            hodo->setStormMotion(0.0, 0.0, false);
            return;
        }
        const auto valid =
            sounding.validEpochSeconds > 0
                ? QDateTime::fromSecsSinceEpoch(sounding.validEpochSeconds, QTimeZone::UTC)
                      .toString(QStringLiteral("MMM d HH:mm 'UTC'"))
                : QStringLiteral("time unknown");
        QStringList rows;
        rows.push_back(QStringLiteral("%1 valid %2 (%3 levels)")
                           .arg(QString::fromStdString(sounding.stationId), valid)
                           .arg(sounding.levels.size()));
        const double freezing = soundingFreezingLevelMsl(sounding);
        rows.push_back(std::isnan(freezing)
                           ? QStringLiteral("Freezing level: none in column")
                           : QStringLiteral("Freezing ~%1 km MSL").arg(freezing / 1000.0, 0, 'f', 1));
        double cx = 0.0, cy = 0.0;
        if (resolveStormMotionUv(lastBunkersMotion_, cx, cy)) {
            hodo->setStormMotion(cx, cy, true);
            const auto groundTruth =
                integrateSrhPoints(soundingWindPoints(sounding), cx, cy, {});
            const auto srhText = [](const SrhEstimate& estimate) {
                if (!estimate.valid) return QStringLiteral("unavailable");
                if (estimate.srh01Valid && estimate.srh03Valid)
                    return QStringLiteral("0-1 %1 / 0-3 %2")
                        .arg(estimate.srh01M2PerS2, 0, 'f', 0)
                        .arg(estimate.srh03M2PerS2, 0, 'f', 0);
                if (estimate.srh01Valid)
                    return QStringLiteral("0-1 %1").arg(estimate.srh01M2PerS2, 0, 'f', 0);
                return QStringLiteral("unavailable");
            };
            rows.push_back(QStringLiteral("Sounding SRH: %1").arg(srhText(groundTruth)));
            rows.push_back(QStringLiteral("VAD SRH: %1%2")
                               .arg(srhText(lastSrh_),
                                    lastBunkersMotion_.weakShear ? QStringLiteral(" (weak shear)")
                                                                : QString()));
        } else {
            hodo->setStormMotion(0.0, 0.0, false);
            rows.push_back(QStringLiteral("Storm motion: load a volume first (sounding SRH needs it)"));
        }
        readout->setText(rows.join(QStringLiteral("\n")));
    };
    auto doFetch = [this, dialog, stationField, timeLabel, fetchButton, status,
                    refreshReadout]() {
        const auto station = stationField->text().trimmed().toUpper();
        QSettings().setValue(QStringLiteral("sounding/station"), station);
        if (station.isEmpty()) {
            status->setText(QStringLiteral("Type a RAOB site first (e.g. KOUN)."));
            return;
        }
        const auto soundingTime = latestSoundingTime(QDateTime::currentDateTimeUtc());
        timeLabel->setText(soundingTime.isValid()
                               ? soundingTime.toString(QStringLiteral("MMM d HH:mm 'UTC'"))
                               : QStringLiteral("—"));
        if (!soundingTime.isValid()) {
            status->setText(QStringLiteral("Clock gives no sounding time."));
            return;
        }
        fetchButton->setEnabled(false);
        status->setText(QStringLiteral("Fetching %1 %2…").arg(
            station, soundingTime.toString(QStringLiteral("HH:mm'Z'"))));
        auto* nam = new QNetworkAccessManager(dialog);
        auto* reply = nam->get(makeRequest(soundingUrl(station, soundingTime),
                                           QStringLiteral("application/json"),
                                           QStringLiteral(" (sounding)")));
        QTimer::singleShot(20'000, reply, [reply]() {
            if (reply->isRunning()) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, dialog,
                [reply, nam, fetchButton, status, refreshReadout]() {
                    fetchButton->setEnabled(true);
                    if (reply->error() != QNetworkReply::NoError) {
                        status->setText(
                            QStringLiteral("Sounding fetch failed: %1").arg(reply->errorString()));
                        reply->deleteLater();
                        nam->deleteLater();
                        return;
                    }
                    QString error;
                    const auto sounding = parseIemRaob(reply->readAll(), &error);
                    reply->deleteLater();
                    nam->deleteLater();
                    if (!error.isEmpty()) {
                        status->setText(QStringLiteral("Sounding parse failed: %1").arg(error));
                        refreshReadout(Sounding{});
                        return;
                    }
                    status->setText(QStringLiteral("Loaded %1 levels.")
                                        .arg(sounding.levels.size()));
                    refreshReadout(sounding);
                });
    };
    connect(fetchButton, &QToolButton::clicked, dialog, doFetch);
    connect(stationField, &QLineEdit::returnPressed, dialog, doFetch);
    soundingDialog_ = dialog;
    dialog->show();
    doFetch();
}

void MainWindow::populateScanDialog() {
    if (!scanTable_ || !scanSummary_ || !map_) return;
    const auto chunk = map_->decodedChunk();
    const QString radar = selectedRadarId();
    scanDialog_->setWindowTitle(radar.isEmpty() ? QStringLiteral("Scan diagnostics")
                                                : QStringLiteral("%1 Scan diagnostics").arg(radar));
    if (!chunk || chunk->rays.empty() || radar.isEmpty()) {
        scanSummary_->setText(QStringLiteral("No volume loaded. Pick a station to load the latest scan."));
        scanTable_->setRowCount(0);
        return;
    }
    const auto perTilt = map_->tiltDiagnostics();
    auto options = map_->velocityProcessing();
    options.mode = VelocityProcessingMode::Dealiased;
    const auto dealiased = processVelocity(*chunk, options);
    double radarElevationMeters = 0.0;
    if (model_) {
        const auto radarRow = model_->rowForRadar(radar);
        if (radarRow >= 0) radarElevationMeters = model_->siteAt(radarRow).antennaElevationMeters;
    }
    const auto levels = fitVadProfile(*chunk, dealiased, radarElevationMeters);
    // Melting-level line: single-volume estimate with its quality flag, so
    // a convective-only volume reads Poor instead of a confident height.
    const auto melt = estimateBrightBand(*chunk, radarElevationMeters);
    // Bunkers storm motion from the same VAD rows: right-mover for the
    // northern-hemisphere default, flagged when the shear is too weak to
    // split. Feeds the SRH estimate next; shown here with the same honesty.
    const auto bunkers = estimateBunkersMotion(levels, radarElevationMeters);
    // SRH from the same rows + the Bunkers motion above: 0-1/0-3 km pair
    // sums, each gated on its own span so a shallow two-row profile reads
    // "0-1 only" instead of a deep-layer number.
    const auto srh = estimateSrh(levels, bunkers, radarElevationMeters);
    lastBunkersMotion_ = bunkers;
    lastSrh_ = srh;
    QString motionSuffix;
    if (bunkers.valid) {
        const QString motionQuality =
            bunkers.quality == VadQuality::Good ? QStringLiteral("good") : QStringLiteral("marginal");
        motionSuffix =
            bunkers.weakShear
                ? QStringLiteral(" · Motion ~%1 kt from %2%3 (%4, weak shear)")
                      .arg(bunkers.meanSpeedMps * 1.94384, 0, 'f', 0)
                      .arg(bunkers.meanFromDegrees, 0, 'f', 0)
                      .arg(QChar(0x00b0), motionQuality)
                : QStringLiteral(" · RM ~%1 kt from %2%3 (%4)")
                      .arg(bunkers.rightSpeedMps * 1.94384, 0, 'f', 0)
                      .arg(bunkers.rightFromDegrees, 0, 'f', 0)
                      .arg(QChar(0x00b0), motionQuality);
    }
    if (srh.valid) {
        const QString srhQuality =
            srh.quality == VadQuality::Good ? QStringLiteral("good") : QStringLiteral("marginal");
        if (srh.srh01Valid && srh.srh03Valid) {
            motionSuffix += QStringLiteral(" · SRH 0-1 %1 / 0-3 %2 (%3)")
                                .arg(srh.srh01M2PerS2, 0, 'f', 0)
                                .arg(srh.srh03M2PerS2, 0, 'f', 0)
                                .arg(srhQuality);
        } else if (srh.srh01Valid) {
            motionSuffix += QStringLiteral(" · SRH 0-1 %1 (%2)")
                                .arg(srh.srh01M2PerS2, 0, 'f', 0)
                                .arg(srhQuality);
        }
    }
    if (melt.valid) {
        const QString meltQuality = melt.quality == BrightBandQuality::Good          ? QStringLiteral("good")
                                    : melt.quality == BrightBandQuality::Marginal ? QStringLiteral("marginal")
                                                                                 : QStringLiteral("poor");
        scanSummary_->setText(QStringLiteral("%1 · %2 · Melting ~%3 km (%4)%5")
                                  .arg(map_->scanDiagnosticsText(),
                                       QStringLiteral("Volume follows the active panel"),
                                       QString::number(melt.heightMslMeters / 1000.0, 'f', 1),
                                       meltQuality, motionSuffix));
    } else {
        scanSummary_->setText(QStringLiteral("%1 · %2%3").arg(map_->scanDiagnosticsText(),
                                                              QStringLiteral("Volume follows the active panel"),
                                                              motionSuffix));
    }
    scanTable_->setRowCount(static_cast<int>(perTilt.size()));
    for (int row = 0; row < static_cast<int>(perTilt.size()); ++row) {
        const auto& tilt = perTilt[static_cast<std::size_t>(row)];
        double elevationDegrees = std::numeric_limits<double>::quiet_NaN();
        for (const auto& ray : chunk->rays) {
            if (ray.elevationNumber == tilt.elevationNumber) {
                elevationDegrees = ray.elevationDegrees;
                break;
            }
        }
        const VadLevel* vad = nullptr;
        for (const auto& level : levels) {
            if (level.elevationNumber == tilt.elevationNumber) {
                vad = &level;
                break;
            }
        }
        const auto degree = QChar(0x00b0);
        auto cell = [this, row](int column, const QString& text, const QString& tooltip = {}) {
            auto* item = new QTableWidgetItem(text);
            if (!tooltip.isEmpty()) item->setToolTip(tooltip);
            scanTable_->setItem(row, column, item);
        };
        cell(0, QString::number(tilt.elevationNumber));
        cell(1, std::isnan(elevationDegrees) ? QStringLiteral("—")
                                             : QStringLiteral("%1%2").arg(elevationDegrees, 0, 'f', 1).arg(degree));
        cell(2, QString::number(tilt.rayCount));
        cell(3, QStringLiteral("%1%2").arg(tilt.largestAzimuthGapDegrees, 0, 'f', 1).arg(degree));
        QString windText = QStringLiteral("no VEL");
        QString windTip =
            QStringLiteral("This tilt carries no velocity moments, so there is nothing to fit.");
        QString heightText = QStringLiteral("—");
        QString gatesText = QStringLiteral("—");
        QString rmseText = QStringLiteral("—");
        QString fitText = QStringLiteral("n/a");
        QString fitTip;
        if (vad) {
            gatesText = QString::number(vad->gateCount);
            if (!std::isnan(vad->heightMslMeters))
                heightText = QStringLiteral("%1 km").arg(vad->heightMslMeters / 1000.0, 0, 'f', 1);
            if (!std::isnan(vad->rmseMetersPerSecond))
                rmseText = QStringLiteral("%1 m/s").arg(vad->rmseMetersPerSecond, 0, 'f', 1);
            switch (vad->quality) {
                case VadQuality::Good: fitText = QStringLiteral("Good"); break;
                case VadQuality::Marginal: fitText = QStringLiteral("Marginal"); break;
                case VadQuality::Poor: fitText = QStringLiteral("Poor"); break;
                case VadQuality::Invalid: fitText = QStringLiteral("Invalid"); break;
            }
            fitTip = QStringLiteral("Good: 200+ gates, 270°+ circle, RMSE ≤ 3 m/s. Marginal: 60+ "
                                    "gates, 180°+, RMSE ≤ 6. Poor/Invalid: shown, not trusted.");
            if (vad->quality == VadQuality::Invalid) {
                windText = QStringLiteral("no fit");
                windTip = QStringLiteral("Too few gates, too narrow a circle, or degenerate "
                                         "geometry: no wind was fitted.");
            } else {
                windText = QStringLiteral("%1%2 / %3 m/s")
                               .arg(vad->directionFromDegrees, 0, 'f', 0)
                               .arg(degree)
                               .arg(vad->speedMetersPerSecond, 0, 'f', 1);
                windTip = QStringLiteral("Layer-mean wind (FROM direction) from the sine fit. "
                                         "Guidance only.");
            }
        }
        cell(4, windText, windTip);
        cell(5, heightText);
        cell(6, gatesText);
        cell(7, rmseText);
        cell(8, fitText, fitTip);
    }
}

void MainWindow::showRainfallDetails() {
    if (rainfallDialog_) {
        populateRainfallDialog();
        rainfallDialog_->show();
        rainfallDialog_->raise();
        rainfallDialog_->activateWindow();
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setModal(false);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(760, 500);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    rainfallDialogSummary_ = new QLabel(dialog);
    rainfallDialogSummary_->setObjectName(QStringLiteral("rainfallDialogSummary"));
    rainfallDialogSummary_->setWordWrap(true);
    rainfallDialogSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(rainfallDialogSummary_);
    rainfallFlagTable_ = new QTableWidget(dialog);
    rainfallFlagTable_->setObjectName(QStringLiteral("rainfallFlagTable"));
    rainfallFlagTable_->setColumnCount(3);
    rainfallFlagTable_->setHorizontalHeaderLabels({QStringLiteral("Provenance flag"),
                                                   QStringLiteral("Gates"),
                                                   QStringLiteral("Share of echo gates")});
    rainfallFlagTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    rainfallFlagTable_->horizontalHeader()->setStretchLastSection(true);
    rainfallFlagTable_->verticalHeader()->setVisible(false);
    rainfallFlagTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    rainfallFlagTable_->setSelectionMode(QAbstractItemView::NoSelection);
    layout->addWidget(rainfallFlagTable_, 1);
    rainfallDialogNotes_ = new QLabel(dialog);
    rainfallDialogNotes_->setObjectName(QStringLiteral("rainfallDialogNotes"));
    rainfallDialogNotes_->setWordWrap(true);
    rainfallDialogNotes_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(rainfallDialogNotes_);
    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    auto* refreshButton = new QToolButton(dialog);
    refreshButton->setText(QStringLiteral("Refresh"));
    connect(refreshButton, &QToolButton::clicked, this, [this] {
        if (!rainfallInFlight_) startRainfallCompute();
    });
    buttons->addWidget(refreshButton);
    auto* closeButton = new QToolButton(dialog);
    closeButton->setText(QStringLiteral("Close"));
    connect(closeButton, &QToolButton::clicked, dialog, &QDialog::close);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);
    rainfallDialog_ = dialog;
    connect(dialog, &QObject::destroyed, this, [this] {
        rainfallDialogSummary_ = nullptr;
        rainfallFlagTable_ = nullptr;
        rainfallDialogNotes_ = nullptr;
    });
    populateRainfallDialog();
    dialog->show();
}

void MainWindow::populateRainfallDialog() {
    if (!rainfallDialog_ || !rainfallDialogSummary_ || !rainfallFlagTable_ ||
        !rainfallDialogNotes_)
        return;
    const auto session = activeSession();
    const auto& grid = rainfallLatest_.grid;
    const auto& summary = grid.summary;
    const auto radarId = !rainfallLatest_.radarId.isEmpty()
                             ? rainfallLatest_.radarId
                             : (session ? session->radarId : QString{});
    const auto relationName = QString::fromLatin1(rainfallRelationName(summary.relation));
    rainfallDialog_->setWindowTitle(
        radarId.isEmpty() ? QStringLiteral("%1 rainfall estimate").arg(relationName)
                          : QStringLiteral("%1 rainfall estimate — %2").arg(relationName, radarId));
    rainfallDialogSummary_->setText(rainfallEstimateLine(summary) + QLatin1Char('\n') +
                                    rainfallCoverageLine(summary) + QLatin1Char('\n') +
                                    rainfallQualityLine(summary));
    if (!summary.relationUnavailableReason.empty()) {
        // Named input missing, not a bad window: the pop-out says which product
        // the relation needs and that nothing was substituted for it.
        rainfallFlagTable_->setRowCount(0);
        rainfallDialogNotes_->setText(QStringLiteral(
            "The newest volume's lowest reflectivity tilt does not carry what this relation "
            "needs, so nothing is scored and nothing falls back to Z-R. Pick another relation, "
            "or load a volume that carries the moment. Guidance only, never warnings."));
        return;
    }
    if (!summary.valid || summary.quality == RainfallQuality::Invalid) {
        rainfallFlagTable_->setRowCount(0);
        rainfallDialogNotes_->setText(QStringLiteral(
            "Nothing is scored until at least two volumes with scan times are in the window. "
            "A volume's scan time comes from the frame itself; the spill file cannot supply "
            "one. Guidance only, never warnings."));
        return;
    }

    // The clamp rows describe the relation that actually ran, so their bounds
    // come from the same config the accumulator used rather than from a literal.
    RainfallConfig bounds;
    bounds.relation = summary.relation;
    QString inputClampedLabel = QStringLiteral("Input clamped — Z-R has no secondary input");
    if (summary.relation == RainfallRelation::Zdr) {
        inputClampedLabel =
            QStringLiteral("Input clamped — ZDR outside %1 to %2 dB, rate from the clamp")
                .arg(QString::number(bounds.minimumZdrDb, 'f', 1),
                     QString::number(bounds.maximumZdrDb, 'f', 1));
    } else if (summary.relation == RainfallRelation::Kdp) {
        inputClampedLabel =
            QStringLiteral("Input clamped — KDP above %1 deg/km, rate from the clamp")
                .arg(QString::number(bounds.maximumKdpDegreesPerKm, 'f', 1));
    }
    const auto rateCappedLabel = QStringLiteral("Rate capped — above the %1 mm/h ceiling")
                                     .arg(QString::number(
                                         bounds.maximumRateMillimetersPerHour, 'f', 0));

    struct FlagRow {
        QString label;
        std::size_t count;
    };
    const FlagRow rows[] = {
        {QStringLiteral("Clutter suspect — strong echo with no column above 3 km"),
         summary.clutterSuspectGateCount},
        {QStringLiteral("Non-meteorological — dual-pol CC below 0.80"),
         summary.nonMeteorologicalGateCount},
        {QStringLiteral("Hail capped — reflectivity above 53 dBZ, rate clamped"),
         summary.hailCappedGateCount},
        {QStringLiteral("Beam above 2 km MSL — depth kept, weak provenance"),
         summary.beamHighGateCount},
        {QStringLiteral("Beyond the 230 km QPE range — no depth"),
         summary.rangeLimitedGateCount},
        {QStringLiteral("Missing at least one volume — no depth for it"),
         summary.incompleteGateCount},
        {QStringLiteral("Column guard could not run — depth kept, untested"),
         summary.noVerticalCheckGateCount},
        {QStringLiteral("Gap-clamped interval — credited 600 s maximum"),
         summary.gapClampedGateCount},
        {QStringLiteral("Depth saturated — hit the storage cap"), summary.depthSaturatedGateCount},
        {inputClampedLabel, summary.inputClampedGateCount},
        {rateCappedLabel, summary.rateCappedGateCount},
    };
    const auto rowCount = static_cast<int>(std::size(rows));
    rainfallFlagTable_->setRowCount(rowCount);
    for (int row = 0; row < rowCount; ++row) {
        auto* nameItem = new QTableWidgetItem(rows[row].label);
        auto* countItem = new QTableWidgetItem(QString::number(rows[row].count));
        countItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* shareItem = new QTableWidgetItem(
            rainfallFlagShareText(rows[row].count, summary));
        shareItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        rainfallFlagTable_->setItem(row, 0, nameItem);
        rainfallFlagTable_->setItem(row, 1, countItem);
        rainfallFlagTable_->setItem(row, 2, shareItem);
    }

    QString peakText = QStringLiteral("Peak gate: —");
    if (summary.haveMaximum) {
        double azimuth = std::numeric_limits<double>::quiet_NaN();
        for (const auto& ray : grid.rays) {
            if (ray.referenceRayIndex == summary.maximumRayIndex) {
                azimuth = ray.azimuthDegrees;
                break;
            }
        }
        const auto rangeMeters = static_cast<double>(grid.firstGateMeters) +
                                 static_cast<double>(summary.maximumGateIndex) *
                                     static_cast<double>(grid.gateSpacingMeters);
        peakText = QStringLiteral("Peak gate: %1 / %2 km (ray %3, gate %4)")
                       .arg(std::isnan(azimuth)
                                ? QStringLiteral("—")
                                : QStringLiteral("%1°").arg(azimuth, 0, 'f', 0),
                            QString::number(rangeMeters / 1000.0, 'f', 1))
                       .arg(summary.maximumRayIndex)
                       .arg(summary.maximumGateIndex);
    }
    const auto timeText = [](const QDateTime& time) {
        return time.isValid() ? time.toUTC().toString(QStringLiteral("HH:mm:ss")) +
                                    QStringLiteral("Z")
                              : QStringLiteral("—");
    };
    QStringList notes;
    notes << peakText;
    notes << QStringLiteral("Mean over scored gates: %1 mm across %2 gates · reference grid %3 m first gate, %4 m spacing, %5° elevation")
                 .arg(QString::number(summary.meanMillimeters, 'f', 2))
                 .arg(summary.depthGateCount)
                 .arg(grid.firstGateMeters)
                 .arg(grid.gateSpacingMeters)
                 .arg(QString::number(grid.referenceElevationDegrees, 'f', 1));
    notes << QStringLiteral("Window: %1 → %2 · %3 volumes · %4 credited intervals · %5 gap-clamped")
                 .arg(timeText(rainfallLatest_.oldestVolumeTime),
                      timeText(rainfallLatest_.newestVolumeTime))
                 .arg(summary.sampleCount)
                 .arg(summary.intervalCount)
                 .arg(summary.gapClampedIntervalCount);
    notes << QStringLiteral("Frames handed in: %1 · rejected samples: %2 · unreadable spills: %3")
                 .arg(rainfallLatest_.frameCount)
                 .arg(summary.rejectedSampleCount)
                 .arg(rainfallLatest_.unreadableSpillCount);
    // The relation line names the formula that actually ran. Hardcoding the Z-R
    // coefficients here would describe a different product than the numbers
    // above it as soon as the user picks a dual-pol relation.
    QString relationNote;
    switch (summary.relation) {
        case RainfallRelation::MarshallPalmer:
            relationNote =
                QStringLiteral("Relation: Z-R, R = (Z/%1)^(1/%2) mm/h on each volume's lowest "
                               "tilt, %3 dBZ floor, %4 dBZ hail cap, %5 mm/h ceiling, %6 km "
                               "range cap, beam trusted to %7 km MSL and refused above %8 km, "
                               "column-top clutter veto, ground-range remap across changing gate "
                               "geometries.")
                    .arg(QString::number(bounds.zrA, 'g'))
                    .arg(QString::number(bounds.zrB, 'g'))
                    .arg(QString::number(bounds.minimumReflectivityDbz, 'f', 0))
                    .arg(QString::number(bounds.hailCapDbz, 'f', 0))
                    .arg(QString::number(bounds.maximumRateMillimetersPerHour, 'f', 0))
                    .arg(QString::number(bounds.maximumRangeMeters / 1000.0, 'f', 0))
                    .arg(QString::number(bounds.beamHeightFlagMeters / 1000.0, 'f', 1))
                    .arg(QString::number(bounds.maximumBeamHeightMeters / 1000.0, 'f', 1));
            break;
        case RainfallRelation::Zdr:
            relationNote =
                QStringLiteral("Relation: R(Z,ZDR) = %1 Z^%2 Zdr^-%3 mm/h (S band, Ryzhkov et al. "
                               "2005) on each volume's lowest tilt, ZDR clamped to %4 to %5 dB, "
                               "%6 dBZ floor, %7 dBZ hail cap, %8 mm/h ceiling, %9 km range cap, "
                               "column-top clutter veto, dual-pol CC veto.")
                    .arg(QString::number(bounds.zdrA, 'g'))
                    .arg(QString::number(bounds.zdrB, 'g'))
                    .arg(QString::number(bounds.zdrC, 'g'))
                    .arg(QString::number(bounds.minimumZdrDb, 'f', 1))
                    .arg(QString::number(bounds.maximumZdrDb, 'f', 1))
                    .arg(QString::number(bounds.minimumReflectivityDbz, 'f', 0))
                    .arg(QString::number(bounds.hailCapDbz, 'f', 0))
                    .arg(QString::number(bounds.maximumRateMillimetersPerHour, 'f', 0))
                    .arg(QString::number(bounds.maximumRangeMeters / 1000.0, 'f', 0));
            break;
        case RainfallRelation::Kdp:
            relationNote =
                QStringLiteral("Relation: R(KDP) = %1 |KDP|^%2 sign(KDP) mm/h (S band, WSR-88D "
                               "dual-pol QPE) on each volume's lowest tilt, KDP floored at %3 and "
                               "clamped above %4 deg/km, %5 mm/h ceiling, %6 km range cap, "
                               "column-top clutter veto, dual-pol CC veto.")
                    .arg(QString::number(bounds.kdpA, 'g'))
                    .arg(QString::number(bounds.kdpB, 'g'))
                    .arg(QString::number(bounds.minimumKdpDegreesPerKm, 'f', 1))
                    .arg(QString::number(bounds.maximumKdpDegreesPerKm, 'f', 0))
                    .arg(QString::number(bounds.maximumRateMillimetersPerHour, 'f', 0))
                    .arg(QString::number(bounds.maximumRangeMeters / 1000.0, 'f', 0));
            break;
    }
    notes << relationNote;
    notes << QStringLiteral(
        "Not validated: zero cases scored against gauges or MRMS for any of the three relations "
        "(docs/archive/rainfall-validation.md). "
        "Guidance only, never warnings. Left hold credits nothing after the newest volume, so "
        "this is a lower bound; codes 0/1 read as no rain where the format does not say which "
        "is which.");
    rainfallDialogNotes_->setText(notes.join(QLatin1Char('\n')));
}

void MainWindow::importCustomPalette() {
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("Import radar palette"), {},
                                                   QStringLiteral("Palette files (*.txt *.pal *.csv);;All files (*)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("Palette error"), QStringLiteral("Could not open %1").arg(path));
        return;
    }
    QTextStream stream(&file);
    const QString text = stream.readAll();
    // GRLevelX color tables take their own path (detected by statement
    // keywords); everything else stays on the value,color CSV path.
    if (looksLikeGrColorTable(text)) {
        QString parseError;
        const auto table = parseGrColorTable(text, &parseError);
        if (!table.has_value()) {
            QMessageBox::warning(this, QStringLiteral("Palette error"), parseError);
            return;
        }
        for (auto* panel : maps_) {
            panel->setCustomPalette(table->stops);
            panel->setPalette(RadarMapCanvas::PaletteKind::Custom);
        }
        paletteCombo_->setCurrentIndex(static_cast<int>(RadarMapCanvas::PaletteKind::Custom));
        refreshPalettePreview();
        const QString what =
            table->product.isEmpty()
                ? QStringLiteral("%1 palette stops").arg(table->stops.size())
                : QStringLiteral("%1 palette stops (%2)").arg(table->stops.size()).arg(table->product);
        statusBar()->showMessage(QStringLiteral("Imported %1 from %2").arg(what, path), 5000);
        return;
    }
    QVector<RadarMapCanvas::PaletteStop> stops;
    stream.seek(0);
    int lineNumber = 0;
    while (!stream.atEnd()) {
        ++lineNumber;
        const auto line = stream.readLine().trimmed();
        if (line.isEmpty() || (line.startsWith(QLatin1Char('#')) && !line.contains(QLatin1Char(',')))) continue;
        const auto fields = line.split(QLatin1Char(','), Qt::SkipEmptyParts);
        bool valueOk = false;
        const auto value = fields.value(0).trimmed().toDouble(&valueOk);
        const QColor color(fields.value(1).trimmed());
        if (fields.size() < 2 || !valueOk || !color.isValid()) {
            QMessageBox::warning(this, QStringLiteral("Palette error"),
                                 QStringLiteral("Invalid value,color entry on line %1").arg(lineNumber));
            return;
        }
        stops.push_back({value, color});
    }
    if (stops.size() < 2) {
        QMessageBox::warning(this, QStringLiteral("Palette error"), QStringLiteral("A palette needs at least two stops."));
        return;
    }
    for (auto* panel : maps_) {
        panel->setCustomPalette(stops);
        panel->setPalette(RadarMapCanvas::PaletteKind::Custom);
    }
    paletteCombo_->setCurrentIndex(static_cast<int>(RadarMapCanvas::PaletteKind::Custom));
    refreshPalettePreview();
    statusBar()->showMessage(QStringLiteral("Imported %1 palette stops from %2").arg(stops.size()).arg(path), 5000);
}

void MainWindow::refreshPalettePreview() {
    // PalettePreview lives in the anonymous namespace above; the member is
    // stored as QWidget so the header stays free of the paint details.
    if (auto* preview = static_cast<PalettePreview*>(palettePreview_)) {
        preview->setPalette(static_cast<RadarMapCanvas::PaletteKind>(paletteCombo_->currentIndex()),
                            map_->customPalette());
    }
}

} // namespace cappedweather
