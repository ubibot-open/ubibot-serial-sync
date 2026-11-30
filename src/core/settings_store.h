// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include "core/batch_command.h"
#include "core/language_manager.h"
#include "core/serial_manager.h"

#include <QByteArray>
#include <QDateTime>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

// A user-authored quick-send template from the "Device commands" panel's
// "My templates" filter -- a plain {name, content} pair with no
// protocol/params concept and no per-device-model association (see
// CommandListModel, which merges these into the same row list as the
// bundled devices.json commands regardless of which model is selected).
// `id` is a QUuid-derived stable key so renaming a template doesn't lose
// track of which stored entry it corresponds to.
struct CustomCommandTemplate {
    QString id;
    QString name;
    QString content;
};

// Thin, typed façade over QSettings (INI/registry-backed via
// QApplication's organization/application name set in main.cpp). Keeps
// key-string typos in one file instead of scattered across the UI.
class SettingsStore {
public:
    // Returns the stored language code, or -- on first run -- whichever
    // shipped language best matches the OS's UI language (falling back to
    // "en"); see languageForUiLanguages().
    QString language() const;
    void setLanguage(const QString &code);
    // First-run language choice from the OS's preferred UI languages
    // (QLocale::uiLanguages(), most preferred first): the first one we ship
    // ("zh-Hant"/"zh-TW"/"zh-HK" -> zh_TW, other Chinese -> zh_CN), else "en".
    static QString languageForUiLanguages(const QStringList &uiLanguages);

    SerialConfig lastSerialConfig() const;
    void setLastSerialConfig(const SerialConfig &cfg);
    // True once setLastSerialConfig() has actually stored something -- i.e.
    // the user has opened a port at least once. Without this, a first run
    // would look like "a config was saved" (lastSerialConfig() always
    // returns usable defaults) and the model's own recommended settings
    // would never be applied.
    bool hasSerialConfig() const;

    QString lastModelId() const;
    void setLastModelId(const QString &id);

    // The user's own drag-to-reorder of the "Device commands" panel's
    // merged command list (bundled devices.json commands + "My templates"),
    // as a flat list of commandKeys (DeviceCommand::id if present, else
    // name.zh -- same key favorites used to use) in display order. Empty
    // until the user actually drags a row, at which point
    // CommandListModel::moveRow() captures the *complete* current order
    // here (not just the two rows that swapped), so every row -- reordered
    // or not -- has an explicit position to fall back on. See
    // CommandListModel::rebuild() for how a row with no entry here (a
    // different device model's own commands, say, never touched by a drag)
    // gets positioned once this is non-empty.
    QStringList commandOrder() const;
    void setCommandOrder(const QStringList &order);

    QByteArray windowGeometry() const;
    void setWindowGeometry(const QByteArray &geometry);

    QString lastLogDirectory() const;
    void setLastLogDirectory(const QString &dir);

    // Manual-send history (bottom "Type data to send…" box), newest first,
    // text only -- CommandHistoryModel owns the in-memory timestamps and
    // just persists/reloads the text list here.
    QStringList commandHistory() const;
    void setCommandHistory(const QStringList &entries);

    bool continuousLoggingEnabled() const;
    void setContinuousLoggingEnabled(bool enabled);
    // Base file name of the daily-rotating log that setting above turns on
    // (SaveLogDialog's "Continue logging to disk"), so a restart resumes the
    // same "<base>-YYYYMMDD.log" files instead of inventing a new name.
    QString continuousLogBaseName() const;
    void setContinuousLogBaseName(const QString &baseName);

    // The full "My templates" list, in display order. Small, user-curated
    // (a handful to a few dozen entries at most) -- stored as one JSON
    // array under a single QSettings key rather than its own file, same
    // reasoning as commandHistory() above. CommandListModel is the only
    // reader/writer (via AppController's addCustomTemplate/
    // updateCustomTemplate/removeCustomTemplate), always read-modify-write
    // of the whole list.
    QVector<CustomCommandTemplate> customTemplates() const;
    void setCustomTemplates(const QVector<CustomCommandTemplate> &templates);

    // The user's saved "Batch commands" (CommandLibraryPanel.qml's own
    // batch dialog) -- each a {name, intervalMs, steps} sequence, in display
    // order. Same one-JSON-blob-under-one-key storage as customTemplates()
    // above, for the same reasoning (small, user-curated list). See
    // BatchCommandModel, the only reader/writer (via AppController's
    // addBatchCommand/updateBatchCommand/removeBatchCommand).
    QVector<BatchCommand> batchCommands() const;
    void setBatchCommands(const QVector<BatchCommand> &commands);

    // Data monitor (right-hand log pane) font. Size defaults to 13px
    // (originally the hardcoded value DataMonitorView.qml used before this
    // was configurable, 12px, then bumped a notch per user feedback,
    // matching systemFontSize's own default below). Family defaults to
    // "Consolas" -- a monospace face, deliberately chosen for a
    // terminal-like console -- except on Windows, where it's Microsoft
    // YaHei UI instead (see the .cpp for why), per user feedback that this
    // pane's Chinese text should match the rest of the app's own default.
    QString logFontFamily() const;
    void setLogFontFamily(const QString &family);
    int logFontSize() const;
    void setLogFontSize(int pixelSize);

    // App-wide UI font -- everything *except* the data monitor pane above,
    // which keeps its own logFontFamily/logFontSize. Configurable from
    // SettingsAboutDialog.qml's "System font" section. This one defaults to
    // the platform's own default family (captured once -- see the .cpp) so
    // a fresh install matches whatever the OS already looked like -- except
    // on Windows, where (like logFontFamily above) it's Microsoft YaHei UI.
    // The default size is one notch above the ~12px body text this app's
    // own QML used everywhere before this setting existed, per user
    // feedback that the stock UI read too small.
    QString systemFontFamily() const;
    void setSystemFontFamily(const QString &family);
    int systemFontSize() const;
    void setSystemFontSize(int pixelSize);

    // "light" or "dark". Once something's actually been stored, anything
    // other than "light" coerces to "dark" (shouldn't happen outside a
    // hand-edited settings file). On first run (nothing stored yet) this is
    // always "dark", whatever the OS's own preference. Drives the UI theme
    // (ui::applyTheme()).
    QString themeMode() const;
    void setThemeMode(const QString &mode);

    // Clears the persisted language/font/theme overrides above (the
    // "Settings & About" dialog's own settings) so the next read of each
    // falls back to its built-in default -- OS UI-language detection for
    // language(), "dark" for themeMode(),
    // "Consolas" (Microsoft YaHei UI on Windows) at 13px for the data
    // monitor font, and the platform default family (also Microsoft YaHei
    // UI on Windows) at 13px for the system font. Leaves everything else
    // (serial config, favorites, window geometry, log preferences)
    // untouched, since those aren't surfaced on that dialog.
    void resetDisplayPreferences();

    // The most recently downloaded device/command library -- the raw JSON
    // bytes exactly as fetched from {baseUrl}/latest (see
    // core/device_library_update_client.h and
    // docs/device-library-update-protocol.md), stored as text so
    // AppController can feed it straight back into
    // DeviceLibrary::loadFromJsonText() on the next launch, in place of the
    // bundled resources/devices.json. Empty until "check for updates" ->
    // "download and apply" has succeeded at least once.
    QString cachedLibraryJson() const;
    void setCachedLibraryJson(const QString &json);

    // When the last {baseUrl}/version check completed (success or failure --
    // this is purely "when did we last try", not "when did it last find an
    // update"), shown next to "Check for updates" in Settings & About.
    // Invalid/null QDateTime when never checked.
    QDateTime lastLibraryCheckAt() const;
    void setLastLibraryCheckAt(const QDateTime &when);

    // Same idea for the app's own update check against GitHub Releases
    // (core/software_update_client.h), stored UTC. Only read by
    // AppController::maybeCheckForAppUpdate() to keep the automatic startup
    // check to at most once a day; a manual check from the Help menu ignores
    // it. Invalid/null when never checked.
    QDateTime lastAppUpdateCheckAt() const;
    void setLastAppUpdateCheckAt(const QDateTime &when);

    // Whether the user has dismissed Main.qml's driver-hint banner (see
    // core/driver_check.h and docs/ch340-driver-hint.md) -- persisted so a
    // dismissal survives a restart instead of the banner just coming right
    // back the next time the app launches with the driver still missing.
    bool ch340DriverHintDismissed() const;
    void setCh340DriverHintDismissed(bool dismissed);
};
