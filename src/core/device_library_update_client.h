// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QNetworkAccessManager;

// Reads the published device-command library (models + their commands) from a
// plain static host -- two files, no backend, no authentication:
//
//   {base}/version.json   manifest: {"version", "sha256", "minAppVersion",
//                         "publishedAt", "changelog": {"zh","en"}}
//   {base}/devices.json   the full {version, models[...]} document the app
//                         loads, byte-for-byte identical to what the
//                         publisher hashed into the manifest
//
// See docs/device-library-update-protocol.md for the hosting layout (a
// separate public data repository, read straight from raw.githubusercontent
// with the repo's release assets as the fallback), the integrity rules, and
// why there is no API key to steal.
//
// Several base URLs can be passed: they are tried in order, and only when
// every one of them fails does the caller see an error. That is what makes
// the same data reachable from networks where the primary host is blocked or
// slow. A ".env" DEVICE_LIBRARY_API_BASE_URL replaces the whole list, which
// is the local-mock / self-hosted path.
class DeviceLibraryUpdateClient : public QObject {
    Q_OBJECT
public:
    // The compiled-in list used when nothing is configured in ".env": the
    // published data repository, then its CDN mirror.
    static QStringList defaultBaseUrls();

    explicit DeviceLibraryUpdateClient(QStringList baseUrls, QString apiKey = QString(),
                                       QObject *parent = nullptr);

    bool isConfigured() const { return !baseUrls_.isEmpty(); }

    // GET {base}/version.json. currentVersion is compared against the
    // manifest's own "version" as plain strings (the documented
    // lib-YYYY.MM.DD[.N] format sorts correctly as text); updateAvailable is
    // true only when the remote one sorts higher, so an older published
    // library is never offered as an "update". Also remembers the
    // manifest's "sha256", which fetchLatest() then verifies the payload
    // against.
    void checkForUpdate(const QString &currentVersion);

    // GET {base}/devices.json. Verifies the body against the manifest's
    // "sha256" from the last checkForUpdate(), or the X-Content-SHA256
    // response header if a self-hosted server sends one; a mismatch is
    // reported as an error and the payload is discarded rather than handed
    // to the caller.
    void fetchLatest();

signals:
    // updateAvailable/remoteVersion/minAppVersion/message are meaningless
    // when ok is false. message is whichever of the manifest's
    // changelog.zh/changelog.en matches the app's current language, empty if
    // the publisher didn't send a changelog. minAppVersion is the manifest's
    // own field verbatim (empty meaning "no minimum") -- comparing it
    // against the running app's version is left to the caller, since this
    // class has no notion of "the app's version".
    void checkFinished(bool ok, bool updateAvailable, const QString &remoteVersion, const QString &minAppVersion,
                        const QString &message, const QString &error);
    // rawJson is exactly what DeviceLibrary::loadFromJsonText() expects --
    // the same {version, models[...]} shape as resources/devices.json, just
    // fetched over the network instead of read from a Qt resource.
    void fetchFinished(bool ok, const QString &version, const QByteArray &rawJson, const QString &error);

private:
    // One completed request, whichever base URL produced it. `sha256Header`
    // is the X-Content-SHA256 response header (empty on static hosting).
    using ResponseHandler =
        std::function<void(bool ok, const QByteArray &body, const QByteArray &sha256Header, const QString &error)>;

    void get(const QString &path, const ResponseHandler &onFinished);
    void tryBase(int index, const QString &path, const ResponseHandler &onFinished);

    QNetworkAccessManager *manager_;
    QStringList baseUrls_;
    QString apiKey_;
    // "sha256" from the version.json fetched by the last checkForUpdate().
    QString pendingSha256_;
};
