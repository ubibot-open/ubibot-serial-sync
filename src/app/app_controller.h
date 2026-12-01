// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include "core/batch_command.h"
#include "core/device_library.h"
#include "core/device_library_update_client.h"
#include "core/log_manager.h"
#include "core/rx_line_buffer.h"
#include "core/serial_manager.h"
#include "core/settings_store.h"
#include "core/software_update_client.h"
#include "models/batch_command_model.h"
#include "models/command_history_model.h"
#include "models/command_list_model.h"
#include "models/log_list_model.h"
#include "models/port_list_model.h"

#include <QFont>
#include <QElapsedTimer>
#include <QObject>
#include <QVariantList>
#include <QVariantMap>

// The Q_PROPERTY pointer types need complete types -- Qt 6's QMetaType
// rejects an incomplete one behind LogListModel*/CommandListModel* etc. --
// which is why those model headers are #included above rather than
// forward-declared. QTimer is only ever held as a pointer here, so a
// forward declaration is enough.
class QTimer;

// The single C++ facade the widget UI talks to. Owns every backend piece
// (serial I/O, the log, the device command library, persisted settings) and
// exposes them as properties/invokables/models. All actual logic -- opening
// a port, resolving an AT command template, exporting a log file, deciding
// on a default log directory -- lives here in C++; the widgets in ui/ only
// render state and forward user actions to it.
//
// The Q_PROPERTY/Q_INVOKABLE surface dates from the QML front end this
// project used to have and has no binder left -- the widgets call the plain
// accessors directly. It is kept because it documents each property's
// semantics and notifying signal in one place; trim it only together with
// the accessors it describes.
class AppController : public QObject {
    Q_OBJECT

    Q_PROPERTY(bool portOpen READ portOpen NOTIFY connectionChanged)
    Q_PROPERTY(QString portStatusText READ portStatusText NOTIFY connectionChanged)
    Q_PROPERTY(QString portSummary READ portSummary NOTIFY connectionChanged)

    // The app's own release version (see CMakeLists.txt's top-of-file
    // comment for where this actually comes from/how to bump it) -- shown
    // in the custom title bar and Settings & About. qtVersion is the Qt
    // build it was compiled against, shown alongside it in Settings &
    // About; neither needs a NOTIFY, both are fixed for the process's
    // whole lifetime. buildTime is the CMake-configure-time timestamp from
    // the same compile-definition mechanism (see CMakeLists.txt), shown in
    // the About dialog.
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    Q_PROPERTY(QString qtVersion READ qtVersion CONSTANT)
    Q_PROPERTY(QString buildTime READ buildTime CONSTANT)

    Q_PROPERTY(QString currentModelId READ currentModelId WRITE setCurrentModelId NOTIFY currentModelChanged)
    Q_PROPERTY(QString currentModelDescription READ currentModelDescription NOTIFY currentModelChanged)
    // These four used to be CONSTANT (the library only ever came from the
    // bundled resources/devices.json, loaded once at startup). Now that a
    // successful "download and apply" (see downloadLibraryUpdate() below)
    // can replace the library's contents in place while the app is running,
    // they need libraryChanged() so the UI rebinds instead of showing stale
    // model/command counts until a restart.
    Q_PROPERTY(QStringList modelIds READ modelIds NOTIFY libraryChanged)
    Q_PROPERTY(QString libraryVersion READ libraryVersion NOTIFY libraryChanged)
    Q_PROPERTY(int modelCount READ modelCount NOTIFY libraryChanged)
    Q_PROPERTY(int commandCount READ commandCount NOTIFY libraryChanged)

    // Device-library remote update state (see core/device_library_update_client.h
    // and docs/device-library-update-protocol.md) -- all driven by
    // checkForLibraryUpdate()/downloadLibraryUpdate() below and read by the
    // "Command library" section of SettingsDialog.
    // "idle" | "checking" | "upToDate" | "updateAvailable" | "downloading" | "error"
    Q_PROPERTY(QString libraryUpdateState READ libraryUpdateState NOTIFY libraryUpdateStateChanged)
    // Human-readable status/error/changelog text for whatever
    // libraryUpdateState currently is -- what the dialog actually displays.
    Q_PROPERTY(QString libraryUpdateMessage READ libraryUpdateMessage NOTIFY libraryUpdateStateChanged)
    // Version string reported by the last successful /version check; empty
    // until one has succeeded.
    Q_PROPERTY(QString remoteLibraryVersion READ remoteLibraryVersion NOTIFY libraryUpdateStateChanged)
    // True only when a check found a newer version AND the app itself
    // satisfies that version's minAppVersion -- gates the "Download and
    // apply" button in SettingsDialog.
    Q_PROPERTY(bool libraryUpdateAvailable READ libraryUpdateAvailable NOTIFY libraryUpdateStateChanged)

    // App-itself (self-)update state -- see core/software_update_client.h,
    // core/self_update_installer.h and docs/app-self-update.md. Separate
    // from the libraryUpdate* properties above on purpose: those are about
    // the device command data, these are about UbiBotSerialAssistant.exe
    // itself. Driven by maybeCheckForAppUpdate()/checkForAppUpdate()/
    // installAppUpdate()/cancelAppUpdateDownload() below, read by
    // SoftwareUpdateDialog (opened from the Help menu).
    // "idle" | "checking" | "upToDate" | "updateAvailable" | "downloading" |
    // "installing" | "error"
    Q_PROPERTY(QString appUpdateState READ appUpdateState NOTIFY appUpdateStateChanged)
    Q_PROPERTY(QString appUpdateMessage READ appUpdateMessage NOTIFY appUpdateStateChanged)
    Q_PROPERTY(QString remoteAppVersion READ remoteAppVersion NOTIFY appUpdateStateChanged)
    // True when the latest GitHub release is newer than appVersion(). Gates
    // the "Update now" button.
    Q_PROPERTY(bool appUpdateAvailable READ appUpdateAvailable NOTIFY appUpdateStateChanged)
    // 0.0-1.0 while appUpdateState is "downloading"; meaningless otherwise.
    // Kept on its own NOTIFY (not appUpdateStateChanged) since it fires far
    // more often (every network chunk) than the coarse state actually
    // changes, and SoftwareUpdateDialog's progress bar is the only thing
    // that needs to rebind on every tick.
    Q_PROPERTY(double appUpdateProgress READ appUpdateProgress NOTIFY appUpdateProgressChanged)

    Q_PROPERTY(QString currentLanguage READ currentLanguage WRITE setCurrentLanguage NOTIFY currentLanguageChanged)

    // Data monitor (right-hand log pane) font, configurable from
    // SettingsDialog and persisted via SettingsStore.
    Q_PROPERTY(QString logFontFamily READ logFontFamily WRITE setLogFontFamily NOTIFY logFontChanged)
    Q_PROPERTY(int logFontSize READ logFontSize WRITE setLogFontSize NOTIFY logFontChanged)

    // App-wide UI font -- everything *except* the data monitor pane above.
    // Configurable from SettingsDialog's "System font" section;
    // the widgets inherit it through QApplication::font(), and the setters
    // below also re-apply it as the actual process
    // default via QGuiApplication::setFont() (see buildApplicationFont()).
    Q_PROPERTY(QString systemFontFamily READ systemFontFamily WRITE setSystemFontFamily NOTIFY systemFontChanged)
    Q_PROPERTY(int systemFontSize READ systemFontSize WRITE setSystemFontSize NOTIFY systemFontChanged)

    // "light" or "dark" -- ui::applyTheme() (see ui_common.h) switches
    // QLight::ThemeManager to it, which is where every widget's colours and
    // palette come from.
    Q_PROPERTY(QString themeMode READ themeMode WRITE setThemeMode NOTIFY themeModeChanged)

    // Which serial port is currently picked, shared between the port combo
    // boxes on the "Device commands" and "Serial" panels (only one of which
    // is visible at a time, but both should show/drive the same choice) --
    // whichever one the user last touched wins, and "Open port" in the
    // toolbar opens whatever this holds.
    Q_PROPERTY(QString selectedPortName READ selectedPortName WRITE setSelectedPortName NOTIFY selectedPortNameChanged)

    // See core/driver_check.h -- fixed for the process's whole lifetime
    // (driver install state realistically never changes while this app is
    // running), so no NOTIFY. ch340DriverUrl is a hardcoded, per-platform
    // download link (see DriverCheck::downloadUrl() for why this one is
    // baked into the binary rather than read from .env like the other
    // configurable URLs elsewhere in this class) -- empty on any platform
    // besides Windows/macOS, which DriverHintDialog treats as "no link
    // to offer" rather than a broken button.
    Q_PROPERTY(bool ch340DriverInstalled READ ch340DriverInstalled CONSTANT)
    Q_PROPERTY(QString ch340DriverUrl READ ch340DriverUrl CONSTANT)
    // Whether the user has dismissed MainView's own driver-hint banner
    // (its "✕" button) -- persisted via SettingsStore, so a dismissal
    // survives a restart instead of the banner just coming right back.
    // Read/write (not CONSTANT, unlike the two above) since this can
    // change while the app is running, and NOTIFY so the banner's own
    // `visible:` binding reacts immediately without needing a restart.
    Q_PROPERTY(bool ch340DriverHintDismissed READ ch340DriverHintDismissed WRITE setCh340DriverHintDismissed
                   NOTIFY ch340DriverHintDismissedChanged)

    Q_PROPERTY(QString draftText READ draftText WRITE setDraftText NOTIFY draftTextChanged)
    Q_PROPERTY(bool echoTx READ echoTx WRITE setEchoTx NOTIFY echoTxChanged)
    Q_PROPERTY(bool sendAsHex READ sendAsHex WRITE setSendAsHex NOTIFY sendAsHexChanged)
    // When on, every outgoing send -- the manual box (ASCII or HEX) and
    // one-click device-library commands alike -- gets a CRC16/MODBUS
    // checksum appended to its payload before it goes out. See
    // composeAsciiPayload()/composeHexPayload() for where that actually
    // happens and core/crc16.h for the algorithm.
    Q_PROPERTY(bool crcEnabled READ crcEnabled WRITE setCrcEnabled NOTIFY crcEnabledChanged)
    Q_PROPERTY(bool repeatSendEnabled READ repeatSendEnabled WRITE setRepeatSendEnabled NOTIFY repeatSendChanged)
    Q_PROPERTY(int repeatIntervalMs READ repeatIntervalMs WRITE setRepeatIntervalMs NOTIFY repeatSendChanged)

    // "Batch commands" (CommandLibraryPanel's own batch dialog) --
    // batchRunning/runningBatchRow/batchProgressText describe whatever
    // batch is currently mid-send (runningBatchRow is the row index into
    // batchCommandModel, -1 when nothing is running) so the dialog can
    // highlight the right row and show live "N / total" progress
    // regardless of whether the dialog was the thing that started it.
    Q_PROPERTY(BatchCommandModel *batchCommandModel READ batchCommandModel CONSTANT)
    Q_PROPERTY(bool batchRunning READ batchRunning NOTIFY batchStateChanged)
    Q_PROPERTY(int runningBatchRow READ runningBatchRow NOTIFY batchStateChanged)
    Q_PROPERTY(QString batchProgressText READ batchProgressText NOTIFY batchStateChanged)

    Q_PROPERTY(LogListModel *logModel READ logModel CONSTANT)
    Q_PROPERTY(CommandListModel *commandModel READ commandModel CONSTANT)
    Q_PROPERTY(PortListModel *portListModel READ portListModel CONSTANT)
    Q_PROPERTY(CommandHistoryModel *commandHistoryModel READ commandHistoryModel CONSTANT)

public:
    explicit AppController(QObject *parent = nullptr);
    ~AppController() override;

    QString appVersion() const;
    QString qtVersion() const;
    QString buildTime() const;

    bool portOpen() const;
    QString portStatusText() const;
    QString portSummary() const;

    QString currentModelId() const;
    void setCurrentModelId(const QString &id);
    QString currentModelDescription() const;
    QStringList modelIds() const;
    QString libraryVersion() const;
    int modelCount() const;
    int commandCount() const;

    QString currentLanguage() const;
    void setCurrentLanguage(const QString &code);

    QString logFontFamily() const;
    void setLogFontFamily(const QString &family);
    int logFontSize() const;
    void setLogFontSize(int pixelSize);
    QString systemFontFamily() const;
    void setSystemFontFamily(const QString &family);
    int systemFontSize() const;
    void setSystemFontSize(int pixelSize);
    // Builds the process-wide default QFont for (family, pixelSize) --
    // `family` empty keeps whatever QGuiApplication::font() already has.
    // Either way, CJK fallback families get appended (never substituted
    // outright) so Chinese glyphs render consistently regardless of
    // platform/user pick; see main.cpp's original comment for why. Shared
    // between main.cpp's startup call and setSystemFontFamily/
    // setSystemFontSize above so the font is always built the same way
    // whether it's applied before or after the widgets exist.
    static QFont buildApplicationFont(const QString &family, int pixelSize);
    QString themeMode() const;
    void setThemeMode(const QString &mode);
    // Installed font families, for the data-monitor/system font pickers in
    // SettingsDialog.
    Q_INVOKABLE QStringList availableFontFamilies() const;
    // "Restore defaults" on SettingsDialog -- resets every setting
    // exposed on that dialog (language, data monitor font) back to its
    // built-in default.
    Q_INVOKABLE void restoreDefaultSettings();

    QString selectedPortName() const { return selectedPortName_; }
    void setSelectedPortName(const QString &name);
    // The port an open connection is actually on (empty when closed).
    // Distinct from selectedPortName(), which is what the picker shows and
    // can legitimately differ once the user's port is unplugged mid-session.
    QString currentPortName() const { return serial_.currentConfig().portName; }

    // Re-queries the port list (via portListModel_->refresh(), which itself
    // no-ops when nothing actually changed) and, only when it did change,
    // reconciles the current selection against it -- see
    // reconcileSelectedPort() below. Also what portRefreshTimer_ calls every
    // few seconds; SerialSettingsPanel's manual refresh button calls
    // this too (rather than portListModel->refresh() directly) so a
    // manual click gets the same reconciliation an automatic poll would.
    Q_INVOKABLE void refreshPorts();

    bool ch340DriverInstalled() const;
    QString ch340DriverUrl() const;
    // MainView's driver-hint banner "✕" / DriverHintDialog's own
    // "Don't show this again" checkbox both write this.
    bool ch340DriverHintDismissed() const;
    void setCh340DriverHintDismissed(bool dismissed);
    // DriverListDialog's row model -- {name, description, url,
    // installed} maps, one per DriverCheck::DriverInfo (see
    // core/driver_check.h). Opened from MainView's Help menu ("Driver
    // downloads") and from DriverHintDialog's own "Download driver"
    // button -- re-fetched by the dialog each time it opens (not cached
    // here) rather than exposed as a Q_PROPERTY, since there's no single
    // moment installed-state would need to invalidate a cached copy.
    Q_INVOKABLE QVariantList availableDrivers() const;

    QString draftText() const { return draftText_; }
    void setDraftText(const QString &text);
    bool echoTx() const { return echoTx_; }
    void setEchoTx(bool on);
    bool sendAsHex() const { return sendAsHex_; }
    void setSendAsHex(bool on);
    bool crcEnabled() const { return crcEnabled_; }
    void setCrcEnabled(bool on);
    bool repeatSendEnabled() const { return repeatEnabled_; }
    void setRepeatSendEnabled(bool on);
    int repeatIntervalMs() const { return repeatIntervalMs_; }
    void setRepeatIntervalMs(int ms);

    BatchCommandModel *batchCommandModel() const { return batchCommandModel_; }
    bool batchRunning() const { return batchRunningRow_ >= 0; }
    int runningBatchRow() const { return batchRunningRow_; }
    QString batchProgressText() const;

    LogListModel *logModel() const { return logModel_; }
    CommandListModel *commandModel() const { return commandModel_; }
    PortListModel *portListModel() const { return portListModel_; }
    CommandHistoryModel *commandHistoryModel() const { return commandHistoryModel_; }

    // {code, nativeName} for every shipped language -- backs the dropdown in
    // SettingsDialog.
    Q_INVOKABLE QVariantList availableLanguages() const;

    // dataBits/parity/stopBits/flowControl are the int values SerialOptions'
    // corresponding option lists hand back (i.e. the underlying
    // QSerialPort::* enum values).
    Q_INVOKABLE bool openPort(const QString &portName, int baudRate, int dataBits, int parity, int stopBits,
                               int flowControl);
    Q_INVOKABLE void closePort();

    // Sends draftText() (interpreted per sendAsHex()); also what the
    // repeat-send timer calls on every tick.
    Q_INVOKABLE void sendManualText();
    Q_INVOKABLE void clearDraft();

    // The device command library is a quick way to *find* a command, not to
    // fire it straight at the port -- it doesn't know or care whether a port
    // is even open. Every row click stages the command's literal text into
    // the manual-send box (draftText) for the user to review/edit and send
    // themselves from there; nothing here ever writes to the serial port.
    // Params-bearing commands go through the params panel first (the library
    // panel reads hasParams from commandModel and opens it, which then calls
    // loadCommandWithParamsIntoDraft() below once the user fills in
    // values); everything else calls this directly.
    Q_INVOKABLE void loadCommandIntoDraft(int row);
    Q_INVOKABLE QString commandNameForRow(int row) const;
    Q_INVOKABLE QVariantList paramsForRow(int row) const;
    Q_INVOKABLE QString previewCommand(int row, const QVariantMap &values) const;
    Q_INVOKABLE void loadCommandWithParamsIntoDraft(int row, const QVariantMap &values);

    // "My templates" -- user-authored quick-send text, unrelated to any
    // device model, edited/deleted from CommandLibraryPanel's own
    // "+ New template" button/row context menu rather than shipped in
    // devices.json. See CommandListModel::addCustomTemplate() and friends
    // for the actual storage; these three just forward to commandModel_.
    Q_INVOKABLE void addCustomTemplate(const QString &name, const QString &content);
    Q_INVOKABLE void updateCustomTemplate(int row, const QString &name, const QString &content);
    Q_INVOKABLE void removeCustomTemplate(int row);

    // Drag-to-reorder the command list (CommandLibraryPanel's delegate)
    // -- forwards to CommandListModel::moveRow(), which persists the result.
    Q_INVOKABLE void moveCommandRow(int from, int to);

    // "Batch commands" -- a user-authored sequence of {text, isHex, crc}
    // steps sent one at a time at a fixed interval, picked from
    // CommandLibraryPanel's own batch dialog. add/update/remove/
    // stepsForRow forward straight to batchCommandModel_ (same reasoning as
    // addCustomTemplate and friends above); start/stop own the actual send
    // engine (batchTimer_) since that needs serial_/logManager_ access the
    // model doesn't have. `steps` is a QVariantList of {text, isHex, crc}
    // maps.
    Q_INVOKABLE void addBatchCommand(const QString &name, int intervalMs, const QVariantList &steps);
    Q_INVOKABLE void updateBatchCommand(int row, const QString &name, int intervalMs, const QVariantList &steps);
    Q_INVOKABLE void removeBatchCommand(int row);
    Q_INVOKABLE QVariantList stepsForBatchRow(int row) const;
    // No-op if the port isn't open, the row is out of range, or it has no
    // steps. Stops whatever batch is already running first (if any), so
    // there's only ever one in flight.
    Q_INVOKABLE void startBatchCommand(int row);
    // Safe to call whether or not a batch is actually running.
    Q_INVOKABLE void stopBatchCommand();

    // {present, baudRate, dataBits, parity, stopBits, flowControl} for the
    // given model id -- the last four are the raw QSerialPort enum ints, so
    // they can be fed straight to a SerialOptions combo's indexOfValue().
    // present is false (and the rest absent) when the model has no "serial"
    // block in devices.json. Backs SerialSettingsPanel's "selecting a
    // model overwrites the serial fields" behavior.
    Q_INVOKABLE QVariantMap serialDefaultsForModel(const QString &modelId) const;

    // {present, portName, baudRate, dataBits, parity, stopBits, flowControl}
    // for the settings this user last actually opened a port with, so the
    // Serial panel starts on them instead of on 115200/8-N-1. present is
    // false on a first run (nothing has been opened yet), in which case the
    // panel applies the selected model's own recommended settings instead.
    Q_INVOKABLE QVariantMap lastSerialConfigMap() const;

    Q_INVOKABLE QString suggestedLogBaseName() const;
    Q_INVOKABLE QString suggestedLogDirectory() const;
    // The exact path saveLog() would write for the same arguments -- same
    // sanitising of the base name, same fallback for an empty directory or
    // base name, same extension for `format` -- so SaveLogDialog can check
    // for an existing file (and ask before replacing it) without
    // duplicating any of that logic.
    Q_INVOKABLE QString logFilePath(const QString &directory, const QString &baseFileName,
                                     const QString &format) const;
    // format is "text" | "csv" | "hex". Returns an error string on failure,
    // empty on success. With `overwrite` false an existing file is refused
    // rather than silently truncated; SaveLogDialog only passes true after
    // the user confirmed.
    Q_INVOKABLE QString saveLog(const QString &directory, const QString &baseFileName, const QString &format,
                                 bool autoRotate, bool overwrite);

    QString libraryUpdateState() const { return libraryUpdateState_; }
    QString libraryUpdateMessage() const { return libraryUpdateMessage_; }
    QString remoteLibraryVersion() const { return remoteLibraryVersion_; }
    bool libraryUpdateAvailable() const { return libraryUpdateAvailable_; }

    // Kicks off an async GET {baseUrl}/version (see
    // core/device_library_update_client.h); results land on the
    // libraryUpdateState/libraryUpdateMessage/remoteLibraryVersion/
    // libraryUpdateAvailable properties above via libraryUpdateStateChanged
    // once the request completes -- this method itself returns immediately.
    // A no-op-ish immediate "not configured" result when .env doesn't set
    // DEVICE_LIBRARY_API_BASE_URL.
    Q_INVOKABLE void checkForLibraryUpdate();
    // Only meaningful (and only exposed as actionable in the UI) once
    // libraryUpdateAvailable is true. Downloads {baseUrl}/latest, and on
    // success replaces the in-memory library, persists it via
    // SettingsStore::setCachedLibraryJson(), and refreshes commandModel_ --
    // all visible immediately, no restart required.
    Q_INVOKABLE void downloadLibraryUpdate();

    QString appUpdateState() const { return appUpdateState_; }
    QString appUpdateMessage() const { return appUpdateMessage_; }
    QString remoteAppVersion() const { return remoteAppVersion_; }
    bool appUpdateAvailable() const { return appUpdateAvailable_; }
    double appUpdateProgress() const { return appUpdateProgress_; }

    // Automatic startup check: does nothing if the last check (successful or
    // not) is less than a day old, so the anonymous GitHub API limit is never
    // a concern. Never shows UI by itself -- MainView opens the update dialog
    // when the resulting state turns out to be "updateAvailable".
    void maybeCheckForAppUpdate();
    // Kicks off an async GET of the repository's latest GitHub release (see
    // core/software_update_client.h); results land on the appUpdateState/
    // appUpdateMessage/remoteAppVersion/appUpdateAvailable properties above
    // via appUpdateStateChanged once the request completes.
    Q_INVOKABLE void checkForAppUpdate();
    // Only meaningful once appUpdateAvailable is true. On Windows: downloads
    // the release zip (appUpdateState becomes "downloading", appUpdateProgress
    // ticks up), extracts and sanity-checks it (appUpdateState becomes
    // "installing"), then -- see core/self_update_installer.h -- writes and
    // launches a detached helper script that waits for this process to exit,
    // swaps the installation directory's contents, relaunches the app, and
    // finally calls QCoreApplication::quit() on this process. Never returns
    // normally on success (the app is about to exit); on any failure along
    // the way, appUpdateState becomes "error" and the app keeps running
    // untouched -- a bad download/extraction/script-write never gets a
    // chance to touch the actual install directory.
    // On every other platform in-place replacement isn't implemented, so
    // this just opens the release's download page in the browser instead.
    Q_INVOKABLE void installAppUpdate();
    // Safe to call whether or not a download is actually in flight.
    Q_INVOKABLE void cancelAppUpdateDownload();

signals:
    void connectionChanged();
    void currentModelChanged();
    void selectedPortNameChanged();
    void currentLanguageChanged();
    void logFontChanged();
    void systemFontChanged();
    void themeModeChanged();
    void draftTextChanged();
    void echoTxChanged();
    void sendAsHexChanged();
    void crcEnabledChanged();
    void repeatSendChanged();
    void batchStateChanged();
    void portOpenFailed(const QString &error);
    void statusMessage(const QString &text);
    void ch340DriverHintDismissedChanged();
    // Fired whenever the device library's contents are wholesale replaced
    // (currently only downloadLibraryUpdate() succeeding) -- modelIds/
    // libraryVersion/modelCount/commandCount all re-read from library_ then.
    void libraryChanged();
    void libraryUpdateStateChanged();
    void appUpdateStateChanged();
    void appUpdateProgressChanged();

private:
    // `crc` is explicit (rather than always reading crcEnabled_) so a batch
    // step's own per-step CRC option (independent of the global toggle) can
    // reuse these same three helpers -- see sendNextBatchStep().
    QByteArray composeAsciiPayload(const QString &text, bool crc) const;
    // Strict: returns false (and leaves *out untouched) when `text` is not
    // valid HEX -- see parseHexText() in the .cpp for what is accepted.
    // Never silently drops characters: QByteArray::fromHex() alone skips
    // anything that isn't a hex digit, which turned e.g.
    // {"command":"ReadProduct"} into the bytes CA DE AD DC.
    bool composeHexPayload(const QString &text, bool crc, QByteArray *out) const;
    // " [CRC XX XX]" (the exact bytes composeAsciiPayload()/composeHexPayload()
    // append for this same data) when `crc` is on, else empty -- appended to
    // the TX echo log line so an ASCII-mode send's log entry still shows
    // what actually went out, since (unlike the HEX-mode echo, which already
    // logs the final CRC-included payload as hex) the ASCII echo logs the
    // human-typed text, not raw wire bytes.
    QString crcEchoSuffix(const QByteArray &data, bool crc) const;

    // Everything saveLog()/logFilePath() derive from the dialog's three
    // fields: the resolved (non-empty) directory, the sanitised base name
    // that can't contain a path separator or an illegal file-name character,
    // and the format/extension pair the base name goes with.
    struct LogTarget {
        QString directory;
        QString baseName;
        QString path;
        LogFileFormat format = LogFileFormat::PlainText;
    };
    LogTarget resolveLogTarget(const QString &directory, const QString &baseFileName,
                               const QString &format) const;

    // Sends batchQueue_.steps[batchStepIndex_] and advances batchStepIndex_;
    // called once immediately from startBatchCommand() (so a run's first
    // step goes out right away instead of only after the first interval
    // elapses) and then once per batchTimer_ tick. Stops the run (via
    // stopBatchCommand()) once the queue is exhausted, or if the port
    // somehow closed mid-run.
    void sendNextBatchStep();

    // The second half of installAppUpdate() -- called once
    // SoftwareUpdateClient::downloadFinished reports success. Verifies
    // pendingUpdateSha256_ (if the server sent one) against `zipPath`,
    // extracts and sanity-checks it via SelfUpdateInstaller, then either
    // writes+launches the swap-and-relaunch script and quits the app, or
    // sets appUpdateState_ to "error" and leaves the app running untouched.
    // Windows-only (see core/self_update_installer.h); on any other
    // platform this just reports "not supported here" without touching
    // anything.
    void applyDownloadedAppUpdate(const QString &zipPath);

    // Raw serial reads land in arbitrary, driver-chosen chunk sizes -- a
    // single logical line from the device routinely arrives as several
    // readyRead signals (each becoming its own log entry if appended
    // as-is), which is what fragmented one line of device output across
    // several rows, each with its own timestamp, in the data monitor.
    // RxLineBuffer does the reassembly (see its own header for the rules)
    // and rxFlushTimer_ enforces its quiet-spell half: restarted on every
    // chunk, so it only fires once the stream has gone idle -- that ends a
    // line with no trailing '\n' (a bare prompt, say) without splitting one
    // that is merely arriving slowly. flushRxLineBuffer() also runs on port
    // close, so a stray final partial line isn't dropped.
    void handleIncomingData(const QByteArray &data);
    // Timer callback: hands over the buffered tail only once the stream has
    // really been quiet for kQuietMs (a chunk that arrived after the timer was
    // armed re-arms it instead), then flushRxLineBuffer() does the append.
    void onRxFlushTimer();
    // Unconditional: the port-close path calls this so a stray final partial
    // line is never dropped.
    void flushRxLineBuffer();
    RxLineBuffer rxLines_;
    // Monotonic clock handed to RxLineBuffer::feed(), which measures how long
    // an unterminated tail has been waiting (kMaxPartialMs).
    QElapsedTimer rxClock_;
    QTimer *rxFlushTimer_;

    // Called after every refresh that actually changed the port list (see
    // refreshPorts() above). Qt/QtSerialPort has no cross-platform "device
    // plugged/unplugged" notification to hook instead, so a short poll is
    // the only portable way to catch this -- see portRefreshTimer_ below.
    //
    // Two cases, handled as strict alternatives (never both in one call):
    // - The currently selected port is no longer in the list: it got
    //   unplugged (or otherwise disappeared) since it was picked. Per user
    //   feedback, silently falling back to whatever other port happens to
    //   still be there would read as "the port is still fine" when it
    //   isn't -- someone still sending to it via the stale selection would
    //   have no way to notice. Drop back to no selection instead and make
    //   the user actively re-pick, the same as if they'd never chosen one.
    // - Nothing is selected (never chosen, or just cleared by the case
    //   above on some earlier refresh) and a port is now available: offer
    //   it up directly rather than leaving "No ports found" showing when
    //   there's something to pick already.
    void reconcileSelectedPort();
    QTimer *portRefreshTimer_;

    // Plain members, deliberately: nothing here is a QObject child, so
    // ~AppController() deletes the QObject children (the models/timers/clients
    // below) *before* these are torn down -- every model holds a pointer into
    // logManager_/library_/settings_. See ~AppController(); anything that must
    // outlive the children belongs in this group.
    DeviceLibrary library_;
    SettingsStore settings_;
    SerialManager serial_;
    LogManager logManager_;
    DeviceLibraryUpdateClient *libraryUpdateClient_;

    QString libraryUpdateState_ = QStringLiteral("idle");
    QString libraryUpdateMessage_;
    QString remoteLibraryVersion_;
    bool libraryUpdateAvailable_ = false;

    SoftwareUpdateClient *softwareUpdateClient_;

    QString appUpdateState_ = QStringLiteral("idle");
    QString appUpdateMessage_;
    QString remoteAppVersion_;
    bool appUpdateAvailable_ = false;
    double appUpdateProgress_ = 0.0;
    // Captured from the last successful checkFinished(), consumed by
    // installAppUpdate() -- see app_controller.cpp for why these are plain
    // members rather than re-fetched: installAppUpdate() must act on
    // exactly what the user was shown, not risk a second, possibly
    // different, network response. remoteAppPageUrl_ is the release page
    // non-Windows platforms open instead of downloading.
    QString pendingUpdateDownloadUrl_;
    QString pendingUpdateSha256_;
    QString pendingUpdateVersion_;
    QString remoteAppPageUrl_;

    LogListModel *logModel_;
    CommandListModel *commandModel_;
    PortListModel *portListModel_;
    CommandHistoryModel *commandHistoryModel_;
    BatchCommandModel *batchCommandModel_;
    QTimer *repeatTimer_;
    QTimer *batchTimer_;
    // Snapshot of the batch being sent, taken when startBatchCommand() opens
    // it -- so editing or deleting the saved entry in batchCommandModel_
    // mid-run can't corrupt an in-flight send. batchRunningRow_ is the row
    // index into batchCommandModel_ this snapshot came from (-1 when no
    // batch is running); batchStepIndex_ is how many of its steps have
    // been sent so far.
    BatchCommand batchQueue_;
    int batchRunningRow_ = -1;
    int batchStepIndex_ = 0;

    QString selectedPortName_;
    QString draftText_;
    bool echoTx_ = true;
    bool sendAsHex_ = false;
    bool crcEnabled_ = false;
    bool repeatEnabled_ = false;
    int repeatIntervalMs_ = 1000;
};
