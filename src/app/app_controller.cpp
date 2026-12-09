// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "app/app_controller.h"

#include "core/crc16.h"
#include "core/driver_check.h"
#include "core/env_config.h"
#include "core/hex_text.h"
#include "core/language_manager.h"
#include "core/log_path.h"
#include "core/self_update_installer.h"
#include "models/batch_command_model.h"
#include "models/command_history_model.h"
#include "models/command_list_model.h"
#include "models/log_list_model.h"
#include "models/port_list_model.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QApplication>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVersionNumber>

namespace {
QHash<QString, QString> toHash(const QVariantMap &values) {
    QHash<QString, QString> h;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) h.insert(it.key(), it.value().toString());
    return h;
}

// "text" | "csv" | "hex" -> the LogFileFormat it names plus that format's
// extension; anything unrecognised falls back to plain text, same as before.
LogFileFormat logFormatFromName(const QString &format, QString *extension) {
    if (format == QStringLiteral("csv")) {
        if (extension) *extension = QStringLiteral(".csv");
        return LogFileFormat::Csv;
    }
    if (format == QStringLiteral("hex")) {
        if (extension) *extension = QStringLiteral(".hex.txt");
        return LogFileFormat::HexDump;
    }
    if (extension) *extension = QStringLiteral(".log");
    return LogFileFormat::PlainText;
}

}  // namespace

AppController::AppController(QObject *parent) : QObject(parent) {
    // Prefer the last successfully downloaded library (see
    // downloadLibraryUpdate() below) over the one baked into the binary at
    // compile time -- falls back to the bundled resources/devices.json
    // whenever nothing's been downloaded yet, or the cached text somehow
    // fails to parse (corrupt QSettings value, older cache from an
    // incompatible schema, ...), so a bad cache can never leave the app with
    // no command library at all.
    const QString cachedJson = settings_.cachedLibraryJson();
    if (cachedJson.isEmpty() || !library_.loadFromJsonText(cachedJson.toUtf8())) {
        library_.loadFromResource();
    }
    LanguageManager::instance().setLanguage(settings_.language());

    logModel_ = new LogListModel(&logManager_, this);
    commandModel_ = new CommandListModel(&library_, &settings_, this);
    portListModel_ = new PortListModel(this);
    // portListModel_'s own constructor already populated it from whatever
    // ports are plugged in right now -- reconcile against that immediately
    // rather than leaving the picker on "No ports found" until the first
    // portRefreshTimer_ tick (up to 5s away) just because nothing has
    // changed *since* startup to trigger one.
    reconcileSelectedPort();
    commandHistoryModel_ = new CommandHistoryModel(&settings_, this);
    batchCommandModel_ = new BatchCommandModel(&settings_, this);

    repeatTimer_ = new QTimer(this);
    connect(repeatTimer_, &QTimer::timeout, this, &AppController::sendManualText);

    batchTimer_ = new QTimer(this);
    connect(batchTimer_, &QTimer::timeout, this, &AppController::sendNextBatchStep);

    rxFlushTimer_ = new QTimer(this);
    rxFlushTimer_->setSingleShot(true);
    connect(rxFlushTimer_, &QTimer::timeout, this, &AppController::onRxFlushTimer);
    rxClock_.start();

    // Polling, not a native hot-plug notification -- QtSerialPort has no
    // cross-platform "device attached/removed" signal (Windows/macOS/Linux
    // each have their own OS-level mechanism for that, none of it behind a
    // shared Qt API), and this app ships on all three. 5 seconds is short
    // enough that plugging in a device reads as "basically immediate" to a
    // person, without polling so often it'd matter for battery/CPU on a
    // background app. portListModel_->refresh() itself no-ops (no model
    // reset, no reconcile) whenever the port set hasn't actually changed.
    portRefreshTimer_ = new QTimer(this);
    portRefreshTimer_->setInterval(2000);
    connect(portRefreshTimer_, &QTimer::timeout, this, &AppController::refreshPorts);
    portRefreshTimer_->start();

    connect(&serial_, &SerialManager::dataReceived, this, &AppController::handleIncomingData);
    connect(&serial_, &SerialManager::errorOccurred, this,
            [this](const QString &msg) { logManager_.append(LogKind::Err, msg.toUtf8()); });
    connect(&serial_, &SerialManager::opened, this, [this](const SerialConfig &) { emit connectionChanged(); });
    connect(&serial_, &SerialManager::closed, this, [this] {
        repeatTimer_->stop();
        stopBatchCommand();
        flushRxLineBuffer();
        emit connectionChanged();
    });

    // Queued on purpose: continuous logging writes from inside
    // LogManager::appendBatch(), and building a new log entry (below) from
    // within that same call would re-enter it halfway through its own
    // bookkeeping.
    connect(&logManager_, &LogManager::continuousLoggingFailed, this,
            [this](const QString &message) {
                settings_.setContinuousLoggingEnabled(false);
                logManager_.append(LogKind::Err,
                                   tr("Continuous file logging stopped: %1").arg(message).toUtf8());
                emit statusMessage(tr("Continuous file logging stopped: %1").arg(message));
            },
            Qt::QueuedConnection);

    // "Keep logging to disk" is a persisted preference (SaveLogDialog's own
    // checkbox), so resume it before any port is opened -- otherwise the
    // checkbox would silently mean "until this process exits" and a restart
    // would drop the user back to not logging at all, with nothing saying so.
    if (settings_.continuousLoggingEnabled()) {
        const QString dir = settings_.lastLogDirectory();
        if (dir.isEmpty()) {
            settings_.setContinuousLoggingEnabled(false);  // nothing to resume into
        } else {
            logManager_.setContinuousLogging(true, dir, settings_.continuousLogBaseName());
            if (logManager_.continuousLoggingEnabled()) {
                logManager_.append(LogKind::Sys,
                                   tr("Resumed daily log file in %1")
                                       .arg(QDir::toNativeSeparators(dir))
                                       .toUtf8());
            }
        }
    }

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, [this](const QString &code) {
        settings_.setLanguage(code);
        emit currentLanguageChanged();
        emit currentModelChanged();  // the model description is localized text
    });

    // A saved model id can outlive the library that defined it -- the library
    // is updatable, and a cached/bundled generation may no longer contain that
    // model. DeviceLibrary::model() falls back to the first model for an
    // unknown id, so passing the stale id through would leave the model picker
    // with no matching row while the command list silently showed the first
    // model's commands. Validate against the ids this library actually has.
    const QString lastModel = settings_.lastModelId();
    const QStringList modelIds = library_.modelIds();
    commandModel_->setModelId(modelIds.contains(lastModel) ? lastModel : modelIds.value(0));

    // The published library is hosted as two static files (see
    // docs/device-library-update-protocol.md), so its addresses are compiled
    // in -- a ".env" never ships (see .env.example), and a build whose only
    // source of truth were that file would have this feature permanently
    // disabled. A .env value still replaces the whole list, which is the
    // local-mock / self-hosted path.
    const QString configuredLibraryBaseUrl =
        EnvConfig::instance().value(QStringLiteral("DEVICE_LIBRARY_API_BASE_URL"));
    libraryUpdateClient_ = new DeviceLibraryUpdateClient(
        configuredLibraryBaseUrl.isEmpty() ? DeviceLibraryUpdateClient::defaultBaseUrls()
                                           : QStringList{configuredLibraryBaseUrl},
        EnvConfig::instance().value(QStringLiteral("DEVICE_LIBRARY_API_KEY")), this);

    connect(libraryUpdateClient_, &DeviceLibraryUpdateClient::checkFinished, this,
            [this](bool ok, bool updateAvailable, const QString &remoteVersion, const QString &minAppVersion,
                   const QString &message, const QString &error) {
                settings_.setLastLibraryCheckAt(QDateTime::currentDateTimeUtc());
                remoteLibraryVersion_ = remoteVersion;

                // A newer library that requires a newer app than this build
                // (docs/device-library-update-protocol.md#4/#6) is reported
                // but not downloadable -- surfaced as its own message rather
                // than silently either offering a download that would break
                // something, or hiding that an update exists at all.
                const bool appTooOld = !minAppVersion.isEmpty() &&
                    QVersionNumber::fromString(QCoreApplication::applicationVersion()) <
                        QVersionNumber::fromString(minAppVersion);

                if (!ok) {
                    libraryUpdateState_ = QStringLiteral("error");
                    libraryUpdateMessage_ = error;
                    libraryUpdateAvailable_ = false;
                } else if (!updateAvailable) {
                    libraryUpdateState_ = QStringLiteral("upToDate");
                    libraryUpdateMessage_ = tr("Command library is up to date (%1).").arg(library_.version());
                    libraryUpdateAvailable_ = false;
                } else if (appTooOld) {
                    libraryUpdateState_ = QStringLiteral("error");
                    libraryUpdateMessage_ =
                        tr("Version %1 is available, but requires app version %2 or later -- please update the app first.")
                            .arg(remoteVersion, minAppVersion);
                    libraryUpdateAvailable_ = false;
                } else {
                    libraryUpdateState_ = QStringLiteral("updateAvailable");
                    libraryUpdateMessage_ =
                        message.isEmpty() ? tr("Version %1 is available.").arg(remoteVersion) : message;
                    libraryUpdateAvailable_ = true;
                }
                emit libraryUpdateStateChanged();
            });

    connect(libraryUpdateClient_, &DeviceLibraryUpdateClient::fetchFinished, this,
            [this](bool ok, const QString &version, const QByteArray &rawJson, const QString &error) {
                if (!ok || !library_.loadFromJsonText(rawJson)) {
                    libraryUpdateState_ = QStringLiteral("error");
                    libraryUpdateMessage_ =
                        !error.isEmpty() ? error : tr("Downloaded data could not be applied: %1").arg(library_.errorString());
                    emit libraryUpdateStateChanged();
                    return;
                }

                settings_.setCachedLibraryJson(QString::fromUtf8(rawJson));
                commandModel_->reload();
                emit libraryChanged();
                if (library_.model(commandModel_->modelId()) == nullptr) {
                    // The previously selected model no longer exists in the
                    // new library (removed upstream) -- fall back to
                    // whatever the new library's first model is, same as a
                    // fresh install with no lastModelId at all.
                    setCurrentModelId(library_.modelIds().value(0));
                }

                libraryUpdateState_ = QStringLiteral("upToDate");
                libraryUpdateMessage_ = tr("Updated to %1.").arg(version);
                libraryUpdateAvailable_ = false;
                emit libraryUpdateStateChanged();
            });

    // Reads the app's own GitHub Releases (see core/software_update_client.h)
    // -- the repository can be overridden in ".env" for forks/testing.
    softwareUpdateClient_ = new SoftwareUpdateClient(this);

    connect(softwareUpdateClient_, &SoftwareUpdateClient::checkFinished, this,
            [this](bool ok, bool updateAvailable, const QString &version, const QString &changelog,
                   const QString &downloadUrl, qint64 /*fileSize*/, const QString &sha256,
                   const QString &releasePageUrl, const QString &error) {
                // Recorded for both outcomes: maybeCheckForAppUpdate() only
                // cares about "when did we last try", so a network failure
                // doesn't make every subsequent launch retry.
                settings_.setLastAppUpdateCheckAt(QDateTime::currentDateTimeUtc());

                remoteAppVersion_ = version;
                remoteAppPageUrl_ = releasePageUrl;
                pendingUpdateDownloadUrl_ = downloadUrl;
                pendingUpdateSha256_ = sha256;
                pendingUpdateVersion_ = version;

                if (!ok) {
                    appUpdateState_ = QStringLiteral("error");
                    appUpdateMessage_ = error;
                    appUpdateAvailable_ = false;
                } else if (!updateAvailable) {
                    appUpdateState_ = QStringLiteral("upToDate");
                    appUpdateMessage_ = tr("You're on the latest version (%1).").arg(appVersion());
                    appUpdateAvailable_ = false;
                } else {
                    appUpdateState_ = QStringLiteral("updateAvailable");
                    appUpdateMessage_ = changelog.isEmpty() ? tr("Version %1 is available.").arg(version) : changelog;
                    appUpdateAvailable_ = true;
                }
                emit appUpdateStateChanged();
            });

    connect(softwareUpdateClient_, &SoftwareUpdateClient::downloadProgress, this,
            [this](qint64 received, qint64 total) {
                appUpdateProgress_ = total > 0 ? double(received) / double(total) : 0.0;
                emit appUpdateProgressChanged();
            });

    connect(softwareUpdateClient_, &SoftwareUpdateClient::downloadFinished, this,
            [this](bool ok, const QString &filePath, const QString &error) {
                if (!ok) {
                    appUpdateState_ = QStringLiteral("error");
                    appUpdateMessage_ = error;
                    emit appUpdateStateChanged();
                    return;
                }
                applyDownloadedAppUpdate(filePath);
            });
}

AppController::~AppController() {
    // Every QObject child created in the constructor (models, timers, the two
    // update clients) reaches into the plain members -- logManager_, library_,
    // settings_ -- through stored pointers, but C++ destroys those members
    // *before* ~QObject gets round to deleting the children. Deleting the
    // children here, first, keeps every backend alive for the children's whole
    // lifetime -- and means a destructor that one day does touch one of them
    // can't silently run after it was freed. Anything added as a child later
    // is covered automatically.
    const QObjectList owned = children();
    for (QObject *child : owned) delete child;
}

// Reads back QCoreApplication::applicationVersion() (set in main.cpp from
// the same APP_VERSION compile definition) rather than hardcoding its own
// copy of the string -- see CMakeLists.txt's top-of-file comment for where
// that actually comes from.
QString AppController::appVersion() const { return QCoreApplication::applicationVersion(); }
QString AppController::qtVersion() const { return QStringLiteral(QT_VERSION_STR); }
QString AppController::buildTime() const { return QStringLiteral(APP_BUILD_TIME); }

bool AppController::portOpen() const { return serial_.isOpen(); }

QString AppController::portStatusText() const {
    const QString port = serial_.currentConfig().portName;
    const QString label = port.isEmpty() ? QStringLiteral("—") : port;
    return serial_.isOpen() ? tr("%1 OPEN").arg(label) : tr("%1 CLOSED").arg(label);
}

QString AppController::portSummary() const {
    return serial_.isOpen() ? serial_.portSummary() : QStringLiteral("—");
}

QString AppController::currentModelId() const { return commandModel_->modelId(); }

void AppController::setCurrentModelId(const QString &id) {
    if (commandModel_->modelId() == id) return;
    commandModel_->setModelId(id);
    settings_.setLastModelId(id);
    emit currentModelChanged();
}

QString AppController::currentModelDescription() const {
    const DeviceModel *m = library_.model(commandModel_->modelId());
    return m ? m->description.text() : QString();
}

QStringList AppController::modelIds() const { return library_.modelIds(); }
QString AppController::libraryVersion() const { return library_.version(); }
int AppController::modelCount() const { return int(library_.models().size()); }
int AppController::commandCount() const { return library_.commandCount(); }

QString AppController::currentLanguage() const { return LanguageManager::instance().language(); }

void AppController::setCurrentLanguage(const QString &code) { LanguageManager::instance().setLanguage(code); }

QString AppController::logFontFamily() const { return settings_.logFontFamily(); }

void AppController::setLogFontFamily(const QString &family) {
    if (settings_.logFontFamily() == family) return;
    settings_.setLogFontFamily(family);
    emit logFontChanged();
}

int AppController::logFontSize() const { return settings_.logFontSize(); }

void AppController::setLogFontSize(int pixelSize) {
    if (settings_.logFontSize() == pixelSize) return;
    settings_.setLogFontSize(pixelSize);
    emit logFontChanged();
}

QString AppController::systemFontFamily() const { return settings_.systemFontFamily(); }

void AppController::setSystemFontFamily(const QString &family) {
    if (settings_.systemFontFamily() == family) return;
    settings_.setSystemFontFamily(family);
    QApplication::setFont(buildApplicationFont(family, settings_.systemFontSize()));
    emit systemFontChanged();
}

int AppController::systemFontSize() const { return settings_.systemFontSize(); }

void AppController::setSystemFontSize(int pixelSize) {
    if (settings_.systemFontSize() == pixelSize) return;
    settings_.setSystemFontSize(pixelSize);
    QApplication::setFont(buildApplicationFont(settings_.systemFontFamily(), pixelSize));
    emit systemFontChanged();
}

QFont AppController::buildApplicationFont(const QString &family, int pixelSize) {
    QFont font = QGuiApplication::font();
    QStringList families;
    if (!family.isEmpty()) families << family;
    families << QStringLiteral("Microsoft YaHei UI") << QStringLiteral("Microsoft YaHei")
             << QStringLiteral("PingFang SC") << QStringLiteral("Noto Sans CJK SC");
    font.setFamilies(families);
    if (pixelSize > 0) font.setPixelSize(pixelSize);
    return font;
}

QStringList AppController::availableFontFamilies() const { return QFontDatabase::families(); }

QString AppController::themeMode() const { return settings_.themeMode(); }

void AppController::setThemeMode(const QString &mode) {
    if (settings_.themeMode() == mode) return;
    settings_.setThemeMode(mode);
    emit themeModeChanged();
}

void AppController::restoreDefaultSettings() {
    settings_.resetDisplayPreferences();

    // language() now re-derives the system-locale default since
    // resetDisplayPreferences() cleared the stored override. Re-applying it
    // through LanguageManager (rather than just settings_.setLanguage())
    // keeps translations in sync even when the default happens to equal
    // whatever was already active. currentLanguageChanged/currentModelChanged
    // are emitted unconditionally for the same reason -- LanguageManager's
    // own signal only fires on an actual change, but the dialog's combo box
    // still needs telling to re-sync its displayed index.
    LanguageManager::instance().setLanguage(settings_.language());
    emit currentLanguageChanged();
    emit currentModelChanged();

    // Visually restore the process-wide default too, not just the persisted
    // value -- otherwise the app keeps rendering the customized font until
    // restart even though settings_.systemFontFamily()/systemFontSize() now
    // report the built-in default again.
    QApplication::setFont(buildApplicationFont(settings_.systemFontFamily(), settings_.systemFontSize()));

    emit logFontChanged();
    emit systemFontChanged();
    emit themeModeChanged();
}

QVariantList AppController::availableLanguages() const {
    QVariantList result;
    for (const LanguageInfo &l : LanguageManager::availableLanguages()) {
        QVariantMap m;
        m[QStringLiteral("code")] = l.code;
        m[QStringLiteral("nativeName")] = l.nativeName;
        result.push_back(m);
    }
    return result;
}

void AppController::setSelectedPortName(const QString &name) {
    if (selectedPortName_ == name) return;
    selectedPortName_ = name;
    emit selectedPortNameChanged();
}

void AppController::refreshPorts() {
    if (portListModel_->refresh()) reconcileSelectedPort();
}

void AppController::reconcileSelectedPort() {
    if (!selectedPortName_.isEmpty()) {
        if (portListModel_->indexOfPortName(selectedPortName_) < 0) setSelectedPortName(QString());
        return;
    }
    if (portListModel_->rowCount() > 0) setSelectedPortName(portListModel_->portNameAt(0));
}

bool AppController::ch340DriverInstalled() const { return DriverCheck::isCh340DriverInstalled(); }

QString AppController::ch340DriverUrl() const { return DriverCheck::downloadUrl(); }

bool AppController::ch340DriverHintDismissed() const { return settings_.ch340DriverHintDismissed(); }

void AppController::setCh340DriverHintDismissed(bool dismissed) {
    if (settings_.ch340DriverHintDismissed() == dismissed) return;
    settings_.setCh340DriverHintDismissed(dismissed);
    emit ch340DriverHintDismissedChanged();
}

QVariantList AppController::availableDrivers() const {
    QVariantList result;
    for (const DriverCheck::DriverInfo &driver : DriverCheck::knownDrivers()) {
        result.append(QVariantMap{
            {QStringLiteral("name"), driver.name},
            {QStringLiteral("description"), driver.description},
            {QStringLiteral("url"), driver.url},
            {QStringLiteral("installed"), driver.installed},
        });
    }
    return result;
}

void AppController::setDraftText(const QString &text) {
    if (draftText_ == text) return;
    draftText_ = text;
    emit draftTextChanged();
}

void AppController::clearDraft() { setDraftText(QString()); }

void AppController::setEchoTx(bool on) {
    if (echoTx_ == on) return;
    echoTx_ = on;
    emit echoTxChanged();
}

void AppController::setSendAsHex(bool on) {
    if (sendAsHex_ == on) return;
    sendAsHex_ = on;

    // Convert what's in the send box so it means the same bytes on the wire
    // in the new mode: text -> "7B 22 ... 0D 0A" (including the "\r\n" an
    // ASCII send appends) and back -- see core/hex_text.h.
    if (!draftText_.trimmed().isEmpty()) {
        if (on) {
            setDraftText(HexText::fromAsciiDraft(draftText_));
        } else {
            QString text;
            switch (HexText::toAsciiDraft(draftText_, &text)) {
            case HexText::ToAsciiResult::Ok:
                setDraftText(text);
                break;
            case HexText::ToAsciiResult::InvalidHex:
                emit statusMessage(tr("The send box isn't valid HEX, so it was left unchanged."));
                break;
            case HexText::ToAsciiResult::NotText:
                emit statusMessage(
                    tr("The HEX data contains bytes that can't be shown as text, so it was left unchanged."));
                break;
            }
        }
    }
    emit sendAsHexChanged();
}

void AppController::setCrcEnabled(bool on) {
    if (crcEnabled_ == on) return;
    crcEnabled_ = on;
    emit crcEnabledChanged();
}

void AppController::setRepeatSendEnabled(bool on) {
    if (repeatEnabled_ == on) return;
    repeatEnabled_ = on;
    if (on && serial_.isOpen())
        repeatTimer_->start(repeatIntervalMs_);
    else
        repeatTimer_->stop();
    emit repeatSendChanged();
}

void AppController::setRepeatIntervalMs(int ms) {
    if (repeatIntervalMs_ == ms) return;
    repeatIntervalMs_ = ms;
    if (repeatTimer_->isActive()) repeatTimer_->start(repeatIntervalMs_);
    emit repeatSendChanged();
}

QByteArray AppController::composeAsciiPayload(const QString &text, bool crc) const {
    QByteArray bytes = text.toUtf8();
    // Captured before any CRC bytes are appended below -- otherwise a CRC
    // byte that happens to equal '\n' (0x0A) would make this wrongly think
    // the user's own text already ended in a newline and skip adding the
    // real "\r\n" terminator.
    const bool hasTerminator = bytes.endsWith('\n');
    if (crc) bytes += Crc16::modbusBytes(bytes);
    if (!hasTerminator) bytes += "\r\n";
    return bytes;
}

bool AppController::composeHexPayload(const QString &text, bool crc, QByteArray *out) const {
    QByteArray bytes;
    if (!HexText::parse(text, &bytes) || bytes.isEmpty()) return false;
    if (crc) bytes += Crc16::modbusBytes(bytes);
    *out = bytes;
    return true;
}

QString AppController::crcEchoSuffix(const QByteArray &data, bool crc) const {
    if (!crc) return QString();
    return QStringLiteral(" [CRC %1]").arg(QString::fromLatin1(Crc16::modbusBytes(data).toHex(' ').toUpper()));
}

void AppController::handleIncomingData(const QByteArray &data) {
    // Splitting/joining is RxLineBuffer's (see core/rx_line_buffer.h); only
    // the timer half of the policy lives here. Collected and handed to
    // LogManager as one appendBatch() call instead of one append() per line:
    // a device dumping a large stored log can hand this hundreds of
    // thousands of lines, and appending them one at a time meant one full
    // model-update + data-monitor-document cycle per line, which was slow
    // enough to freeze the UI outright.
    const QList<QByteArray> lines = rxLines_.feed(data, rxClock_.elapsed());
    if (!lines.isEmpty()) logManager_.appendBatch(LogKind::Rx, lines);

    if (rxLines_.isEmpty()) {
        rxFlushTimer_->stop();
    } else {
        // Restarted on every chunk on purpose: the timer firing therefore
        // means the stream went quiet, which is what ends a line with no
        // trailing '\n'. Arming it only once would cut such a line short as
        // soon as it takes longer to arrive than the interval -- a 100-byte
        // response is ~104 ms of wire time at 9600 baud. RxLineBuffer covers
        // the opposite case (a stream that never goes quiet) with
        // kMaxPartialMs.
        rxFlushTimer_->start(RxLineBuffer::kQuietMs);
    }
}

void AppController::onRxFlushTimer() {
    if (!rxLines_.quietElapsed(rxClock_.elapsed())) {
        // A chunk landed after the timer was armed (timers are not exact), so
        // the line is still arriving -- wait for the next quiet spell instead
        // of cutting it in half.
        if (!rxLines_.isEmpty()) rxFlushTimer_->start(RxLineBuffer::kQuietMs);
        return;
    }
    flushRxLineBuffer();
}

void AppController::flushRxLineBuffer() {
    rxFlushTimer_->stop();
    const QByteArray line = rxLines_.takeRemainder();
    if (line.isEmpty()) return;
    logManager_.append(LogKind::Rx, line);
}

bool AppController::openPort(const QString &portName, int baudRate, int dataBits, int parity, int stopBits,
                              int flowControl) {
    if (portName.isEmpty()) {
        // A missing CH340 driver is a common reason nothing shows up to
        // select in the first place -- surfaced proactively instead, via
        // MainView's own driver-hint banner (see
        // AppController::ch340DriverInstalled and
        // docs/ch340-driver-hint.md) rather than folded into this
        // already-generic message.
        emit portOpenFailed(tr("Select a serial port first."));
        return false;
    }

    SerialConfig cfg;
    cfg.portName = portName;
    cfg.baudRate = baudRate;
    cfg.dataBits = static_cast<QSerialPort::DataBits>(dataBits);
    cfg.parity = static_cast<QSerialPort::Parity>(parity);
    cfg.stopBits = static_cast<QSerialPort::StopBits>(stopBits);
    cfg.flowControl = static_cast<QSerialPort::FlowControl>(flowControl);

    QString error;
    if (!serial_.open(cfg, &error)) {
        emit portOpenFailed(error);
        return false;
    }

    settings_.setLastSerialConfig(cfg);
    logManager_.append(LogKind::Sys, tr("%1 opened · %2").arg(cfg.portName, serial_.portSummary()).toUtf8());
    if (repeatEnabled_) repeatTimer_->start(repeatIntervalMs_);
    return true;
}

void AppController::closePort() {
    if (!serial_.isOpen()) return;
    serial_.close();
    logManager_.append(LogKind::Sys, tr("Port closed").toUtf8());
}

void AppController::sendManualText() {
    const QString text = draftText_;
    if (text.trimmed().isEmpty()) {
        // A repeat timer with nothing left to repeat would tick away forever
        // with no visible effect; stop it and say so instead.
        if (repeatEnabled_) {
            setRepeatSendEnabled(false);
            emit statusMessage(tr("Repeat send stopped: the send box is empty."));
        }
        return;
    }

    if (!serial_.isOpen()) {
        logManager_.append(LogKind::Err, tr("Port is not open — click \"Open port\" first.").toUtf8());
        return;
    }

    if (sendAsHex_) {
        QByteArray payload;
        if (!composeHexPayload(text, crcEnabled_, &payload)) {
            logManager_.append(LogKind::Err, tr("Not sent: invalid HEX. Use pairs of 0-9 / A-F digits, e.g. "
                                                "\"7B 22 0D 0A\".")
                                                 .toUtf8());
            // a repeat-send would just log this error on every tick
            if (repeatEnabled_) setRepeatSendEnabled(false);
            return;
        }
        serial_.write(payload);
        if (echoTx_) logManager_.append(LogKind::Tx, payload.toHex(' ').toUpper());
    } else {
        serial_.write(composeAsciiPayload(text, crcEnabled_));
        if (echoTx_) logManager_.append(LogKind::Tx, (text + crcEchoSuffix(text.toUtf8(), crcEnabled_)).toUtf8());
    }

    // Repeat-send calls this on every timer tick with the same draftText_ --
    // push() itself no-ops when text already sits at the front of the
    // history, so that doesn't flood the list with one row per tick.
    commandHistoryModel_->push(text);
}

void AppController::loadCommandIntoDraft(int row) {
    const DeviceCommand *cmd = commandModel_->commandAt(row);
    if (!cmd) return;
    setDraftText(cmd->wirePayload());
}

QString AppController::commandNameForRow(int row) const {
    const DeviceCommand *cmd = commandModel_->commandAt(row);
    return cmd ? cmd->name.text() : QString();
}

QVariantList AppController::paramsForRow(int row) const {
    QVariantList result;
    const DeviceCommand *cmd = commandModel_->commandAt(row);
    if (!cmd) return result;
    for (const CommandParam &p : cmd->params) {
        QVariantMap m;
        m[QStringLiteral("key")] = p.key;
        m[QStringLiteral("label")] = p.label.text();
        m[QStringLiteral("hint")] = p.hint;
        m[QStringLiteral("defaultValue")] = p.defaultValue;
        result.push_back(m);
    }
    return result;
}

QString AppController::previewCommand(int row, const QVariantMap &values) const {
    const DeviceCommand *cmd = commandModel_->commandAt(row);
    return cmd ? cmd->resolve(toHash(values)) : QString();
}

void AppController::loadCommandWithParamsIntoDraft(int row, const QVariantMap &values) {
    const DeviceCommand *cmd = commandModel_->commandAt(row);
    if (!cmd) return;
    setDraftText(cmd->resolve(toHash(values)));
}

void AppController::moveCommandRow(int from, int to) { commandModel_->moveRow(from, to); }

void AppController::addBatchCommand(const QString &name, int intervalMs, const QVariantList &steps) {
    batchCommandModel_->addBatchCommand(name, intervalMs, steps);
}

void AppController::updateBatchCommand(int row, const QString &name, int intervalMs, const QVariantList &steps) {
    batchCommandModel_->updateBatchCommand(row, name, intervalMs, steps);
}

void AppController::removeBatchCommand(int row) {
    if (row == batchRunningRow_) {
        // Deleting the batch that's actively sending -- stop it cleanly
        // first rather than leaving batchTimer_ ticking against a snapshot
        // whose source row is about to disappear.
        stopBatchCommand();
    } else if (batchRunningRow_ >= 0 && row < batchRunningRow_) {
        // A row *below* the running one shifts up by one once removed --
        // batchRunningRow_ has to follow it so the dialog keeps
        // highlighting the same logical batch, not whichever row happens
        // to land at the old index afterward.
        --batchRunningRow_;
        emit batchStateChanged();
    }
    batchCommandModel_->removeBatchCommand(row);
}

QVariantList AppController::stepsForBatchRow(int row) const { return batchCommandModel_->stepsForRow(row); }

void AppController::startBatchCommand(int row) {
    const BatchCommand *bc = batchCommandModel_->commandAt(row);
    if (!bc || bc->steps.isEmpty()) return;

    if (!serial_.isOpen()) {
        logManager_.append(LogKind::Err, tr("Port is not open — click \"Open port\" first.").toUtf8());
        return;
    }

    // Only one batch runs at a time -- starting a new one (or re-starting
    // the same one) cleanly stops whatever's already in flight first.
    stopBatchCommand();

    batchQueue_ = *bc;
    batchStepIndex_ = 0;
    batchRunningRow_ = row;
    logManager_.append(
        LogKind::Sys,
        tr("Batch \"%1\" started — %2 step(s).").arg(batchQueue_.name).arg(batchQueue_.steps.size()).toUtf8());
    emit batchStateChanged();

    // Send the first step right away rather than waiting a full interval to
    // see anything happen; sendNextBatchStep() below only needs to cover
    // the steps after it.
    sendNextBatchStep();
    if (batchRunningRow_ >= 0 && batchStepIndex_ < batchQueue_.steps.size())
        batchTimer_->start(qMax(0, batchQueue_.intervalMs));
}

void AppController::sendNextBatchStep() {
    if (batchRunningRow_ < 0 || batchStepIndex_ >= batchQueue_.steps.size()) {
        stopBatchCommand();
        return;
    }
    if (!serial_.isOpen()) {
        stopBatchCommand();
        return;
    }

    const BatchCommandStep &step = batchQueue_.steps.at(batchStepIndex_);
    if (step.isHex) {
        QByteArray payload;
        if (composeHexPayload(step.text, step.crcEnabled, &payload)) {
            serial_.write(payload);
            if (echoTx_) logManager_.append(LogKind::Tx, payload.toHex(' ').toUpper());
        } else {
            logManager_.append(LogKind::Err, tr("Batch step %1 skipped: invalid HEX \"%2\".")
                                                 .arg(batchStepIndex_ + 1)
                                                 .arg(step.text)
                                                 .toUtf8());
        }
    } else {
        serial_.write(composeAsciiPayload(step.text, step.crcEnabled));
        if (echoTx_)
            logManager_.append(LogKind::Tx, (step.text + crcEchoSuffix(step.text.toUtf8(), step.crcEnabled)).toUtf8());
    }
    ++batchStepIndex_;
    emit batchStateChanged();

    if (batchStepIndex_ >= batchQueue_.steps.size()) {
        logManager_.append(LogKind::Sys, tr("Batch \"%1\" finished.").arg(batchQueue_.name).toUtf8());
        stopBatchCommand();
    }
}

void AppController::stopBatchCommand() {
    if (batchRunningRow_ < 0) return;
    // Only log an explicit "stopped" line when this cuts a run short --
    // sendNextBatchStep() above already logs its own "finished" line right
    // before calling this on natural completion, so this would otherwise
    // double up on every normal run.
    if (batchStepIndex_ < batchQueue_.steps.size())
        logManager_.append(LogKind::Sys, tr("Batch \"%1\" stopped.").arg(batchQueue_.name).toUtf8());
    batchTimer_->stop();
    batchRunningRow_ = -1;
    batchStepIndex_ = 0;
    batchQueue_ = BatchCommand();
    emit batchStateChanged();
}

QString AppController::batchProgressText() const {
    if (batchRunningRow_ < 0) return QString();
    return tr("%1 / %2").arg(batchStepIndex_).arg(batchQueue_.steps.size());
}

void AppController::addCustomTemplate(const QString &name, const QString &content) {
    commandModel_->addCustomTemplate(name, content);
}

void AppController::updateCustomTemplate(int row, const QString &name, const QString &content) {
    commandModel_->updateCustomTemplate(row, name, content);
}

void AppController::removeCustomTemplate(int row) { commandModel_->removeCustomTemplate(row); }

QVariantMap AppController::serialDefaultsForModel(const QString &modelId) const {
    const DeviceModel *m = library_.model(modelId);
    QVariantMap result;
    result[QStringLiteral("present")] = m && m->hasSerialDefaults;
    if (!m || !m->hasSerialDefaults) return result;
    result[QStringLiteral("baudRate")] = m->serial.baudRate;
    result[QStringLiteral("dataBits")] = int(m->serial.dataBits);
    result[QStringLiteral("parity")] = int(m->serial.parity);
    result[QStringLiteral("stopBits")] = int(m->serial.stopBits);
    result[QStringLiteral("flowControl")] = int(m->serial.flowControl);
    return result;
}

QVariantMap AppController::lastSerialConfigMap() const {
    const SerialConfig cfg = settings_.lastSerialConfig();
    QVariantMap result;
    // Distinguishes "the user has actually opened a port before" from
    // "lastSerialConfig() handed back its built-in defaults", so the panel
    // knows whether to restore these or fall through to the model's own
    // recommended settings.
    result[QStringLiteral("present")] = settings_.hasSerialConfig();
    result[QStringLiteral("portName")] = cfg.portName;
    result[QStringLiteral("baudRate")] = cfg.baudRate;
    result[QStringLiteral("dataBits")] = int(cfg.dataBits);
    result[QStringLiteral("parity")] = int(cfg.parity);
    result[QStringLiteral("stopBits")] = int(cfg.stopBits);
    result[QStringLiteral("flowControl")] = int(cfg.flowControl);
    return result;
}

QString AppController::suggestedLogBaseName() const {
    QString modelPart = commandModel_->modelId();
    modelPart.replace(QLatin1Char(' '), QLatin1Char('-'));
    if (modelPart.isEmpty()) modelPart = QStringLiteral("device");
    return QStringLiteral("ubibot-%1-%2")
        .arg(modelPart, QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmm")));
}

QString AppController::suggestedLogDirectory() const {
    QString dir = settings_.lastLogDirectory();
    if (dir.isEmpty())
        dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/UbiBot");
    return dir;
}

AppController::LogTarget AppController::resolveLogTarget(const QString &directory, const QString &baseFileName,
                                                         const QString &format) const {
    LogTarget target;
    QString extension;
    target.format = logFormatFromName(format, &extension);

    // Windows-safety rules (separators, reserved device names, trailing dots,
    // length) live in LogPath so they can be unit-tested -- see core/log_path.h.
    target.baseName = LogPath::sanitizeBaseName(baseFileName);
    if (target.baseName.isEmpty()) target.baseName = LogPath::sanitizeBaseName(suggestedLogBaseName());
    if (target.baseName.isEmpty()) target.baseName = QStringLiteral("ubibot-log");

    // An empty location field, or a relative one, would otherwise mean "write
    // wherever the process happens to be running from" -- the install
    // directory, or a read-only one. Everywhere else this app defaults to the
    // Documents folder, so relative paths resolve there too.
    target.directory = LogPath::resolveDirectory(directory, suggestedLogDirectory());

    target.path = QDir(target.directory).filePath(target.baseName + extension);
    return target;
}

QString AppController::logFilePath(const QString &directory, const QString &baseFileName,
                                    const QString &format) const {
    return resolveLogTarget(directory, baseFileName, format).path;
}

QString AppController::saveLog(const QString &directory, const QString &baseFileName, const QString &format,
                                bool autoRotate, bool overwrite) {
    const LogTarget target = resolveLogTarget(directory, baseFileName, format);

    // Never truncate somebody's earlier session log (or a hand-edited file)
    // just because the suggested name happened to be reused; the dialog asks
    // first and only then passes overwrite = true.
    if (!overwrite && QFileInfo::exists(target.path))
        return tr("%1 already exists — choose another name, or confirm replacing it.")
            .arg(QDir::toNativeSeparators(target.path));

    QString error;
    if (!logManager_.exportToFile(target.path, target.format, &error)) return error;

    settings_.setLastLogDirectory(target.directory);
    settings_.setContinuousLoggingEnabled(autoRotate);
    settings_.setContinuousLogBaseName(target.baseName);
    logManager_.setContinuousLogging(autoRotate, target.directory, target.baseName);
    // If the file couldn't be opened, LogManager already switched the
    // feature back off and reported it (see its continuousLoggingFailed
    // handler in the constructor) -- the export above still succeeded, so
    // this stays a success from the dialog's point of view.

    emit statusMessage(tr("Log saved to %1").arg(QDir::toNativeSeparators(target.path)));
    return QString();
}

void AppController::checkForLibraryUpdate() {
    if (!libraryUpdateClient_->isConfigured()) {
        libraryUpdateState_ = QStringLiteral("error");
        libraryUpdateMessage_ = tr("No update server configured (.env) -- using the bundled command library only.");
        libraryUpdateAvailable_ = false;
        emit libraryUpdateStateChanged();
        return;
    }

    libraryUpdateState_ = QStringLiteral("checking");
    libraryUpdateMessage_ = tr("Checking for updates…");
    emit libraryUpdateStateChanged();
    libraryUpdateClient_->checkForUpdate(library_.version());
}

void AppController::downloadLibraryUpdate() {
    if (!libraryUpdateAvailable_) return;  // nothing to apply -- see libraryUpdateAvailable's own doc comment
    libraryUpdateState_ = QStringLiteral("downloading");
    libraryUpdateMessage_ = tr("Downloading…");
    emit libraryUpdateStateChanged();
    libraryUpdateClient_->fetchLatest();
}

void AppController::maybeCheckForAppUpdate() {
    // Once a day is plenty for a release-driven app, and it keeps the
    // anonymous GitHub API budget (60 requests/hour per IP) untouched no
    // matter how often the app is restarted. A failed check still counts as
    // a check -- see where lastAppUpdateCheckAt is written.
    const QDateTime lastCheck = settings_.lastAppUpdateCheckAt();
    if (lastCheck.isValid() && lastCheck.secsTo(QDateTime::currentDateTimeUtc()) < 24 * 60 * 60) return;

    // Don't restart a check (or interrupt an install) the user already has
    // in progress from the Help menu.
    if (appUpdateState_ == QLatin1String("checking") || appUpdateState_ == QLatin1String("downloading") ||
        appUpdateState_ == QLatin1String("installing"))
        return;

    checkForAppUpdate();
}

void AppController::checkForAppUpdate() {
    if (!softwareUpdateClient_->isConfigured()) {
        appUpdateState_ = QStringLiteral("error");
        appUpdateMessage_ = tr("No update source configured.");
        appUpdateAvailable_ = false;
        emit appUpdateStateChanged();
        return;
    }

    appUpdateState_ = QStringLiteral("checking");
    appUpdateMessage_ = tr("Checking for updates…");
    emit appUpdateStateChanged();
    softwareUpdateClient_->checkForUpdate(appVersion());
}

void AppController::installAppUpdate() {
    if (!appUpdateAvailable_) return;  // nothing to apply -- see appUpdateAvailable's own doc comment

#ifndef Q_OS_WIN
    // SelfUpdateInstaller only knows how to swap a Windows installation (see
    // core/self_update_installer.h), so hand the user the release page and
    // leave the state as-is -- no download, no restart.
    appUpdateMessage_ = tr("Automatic installation isn't available on this platform. Opening the download page…");
    emit appUpdateStateChanged();
    if (remoteAppPageUrl_.isEmpty()) {
        appUpdateState_ = QStringLiteral("error");
        appUpdateMessage_ = tr("No release page available.");
        emit appUpdateStateChanged();
        return;
    }
    QDesktopServices::openUrl(QUrl(remoteAppPageUrl_));
    return;
#else
    const QString tempDir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/UbiBotSerialAssistant-update");
    QDir().mkpath(tempDir);
    const QString zipPath = tempDir + QStringLiteral("/update.zip");

    appUpdateState_ = QStringLiteral("downloading");
    appUpdateMessage_ = tr("Downloading update…");
    appUpdateProgress_ = 0.0;
    emit appUpdateStateChanged();
    emit appUpdateProgressChanged();
    softwareUpdateClient_->download(pendingUpdateDownloadUrl_, zipPath);
#endif
}

void AppController::cancelAppUpdateDownload() {
    softwareUpdateClient_->cancelDownload();
    if (appUpdateState_ == QStringLiteral("downloading")) {
        appUpdateState_ = QStringLiteral("updateAvailable");
        appUpdateMessage_ = tr("Download cancelled.");
        emit appUpdateStateChanged();
    }
}

void AppController::applyDownloadedAppUpdate(const QString &zipPath) {
#ifdef Q_OS_WIN
    // Verified before anything else touches the file -- a bad/tampered
    // download must never reach extraction, let alone the install
    // directory. sha256 is presently almost always empty in practice (see
    // docs/app-self-update.md#2), in which case this is skipped entirely --
    // same "best-effort, not a hard requirement" stance as the device-
    // library updater's own checksum handling.
    if (!pendingUpdateSha256_.isEmpty()) {
        const QString actual = SelfUpdateInstaller::sha256OfFile(zipPath);
        if (actual.compare(pendingUpdateSha256_, Qt::CaseInsensitive) != 0) {
            appUpdateState_ = QStringLiteral("error");
            appUpdateMessage_ = tr("Downloaded file failed checksum verification -- update not applied.");
            emit appUpdateStateChanged();
            return;
        }
    }

    appUpdateState_ = QStringLiteral("installing");
    appUpdateMessage_ = tr("Preparing update…");
    emit appUpdateStateChanged();

    const QString exeName = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    QString stagingDir;
    const SelfUpdateInstaller::Result extractResult =
        SelfUpdateInstaller::extractAndValidate(zipPath, exeName, stagingDir);
    if (!extractResult.ok) {
        appUpdateState_ = QStringLiteral("error");
        appUpdateMessage_ = extractResult.error;
        emit appUpdateStateChanged();
        return;
    }

    QString scriptError;
    const QString scriptPath =
        SelfUpdateInstaller::writeUpdateScript(stagingDir, QCoreApplication::applicationDirPath(), exeName, zipPath,
                                                QCoreApplication::applicationPid(), scriptError);
    if (scriptPath.isEmpty()) {
        appUpdateState_ = QStringLiteral("error");
        appUpdateMessage_ = scriptError;
        emit appUpdateStateChanged();
        return;
    }

    if (!SelfUpdateInstaller::launchDetached(scriptPath)) {
        appUpdateState_ = QStringLiteral("error");
        appUpdateMessage_ = tr("Failed to launch the updater script.");
        emit appUpdateStateChanged();
        return;
    }

    // The helper script is now waiting on this process's PID -- the sooner
    // this exits, the sooner it can proceed. Nothing past this point runs;
    // there's no "success" state to show, the window just closes.
    appUpdateMessage_ = tr("Restarting to apply update…");
    emit appUpdateStateChanged();
    QCoreApplication::quit();
#else
    Q_UNUSED(zipPath);
    appUpdateState_ = QStringLiteral("error");
    appUpdateMessage_ =
        tr("Self-update isn't supported on this platform yet -- please download the new version manually.");
    emit appUpdateStateChanged();
#endif
}
