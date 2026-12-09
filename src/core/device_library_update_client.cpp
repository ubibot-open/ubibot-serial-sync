// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/device_library_update_client.h"
#include "core/device_library.h"  // LocalizedText

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QUrlQuery>

namespace {
// Per attempt, not for the whole fallback chain: a blocked host that hangs is
// exactly what the next base URL is for, so the first one must not hold the
// dialog for long.
constexpr int kTimeoutMs = 8000;

LocalizedText readLocalizedField(const QJsonObject &obj, const char *key) {
    // NB: QStringLiteral requires a literal token at the call site, not a
    // runtime `const char *` -- QLatin1String is the right tool for wrapping
    // a parameter instead.
    const QJsonObject sub = obj.value(QLatin1String(key)).toObject();
    LocalizedText t;
    t.zh = sub.value(QStringLiteral("zh")).toString();
    t.en = sub.value(QStringLiteral("en")).toString();
    return t;
}

// Both documents may carry the same "ok" / "error.message" envelope a
// self-hosted server used to send (see
// docs/device-library-update-protocol.md) -- static files simply omit it.
// Returns the message to surface when ok is false, or a null QString when the
// body is fine.
QString envelopeError(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("ok")).toBool(true)) return QString();
    const QString msg = obj.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
    return msg.isEmpty() ? QStringLiteral("Server reported an error.") : msg;
}
}  // namespace

QStringList DeviceLibraryUpdateClient::defaultBaseUrls() {
    // Plain static hosting on purpose -- no GitHub Pages (not needed, and not
    // available on every plan), no backend, no token.
    //
    // 1. raw.githubusercontent: the repository contents, served directly.
    //    Free on any plan, no cache to purge, and the path the data repo's
    //    README documents.
    // 2. The data repo's newest Release assets: a different host chain
    //    (github.com -> objects.githubusercontent.com), which is what makes
    //    this reachable from networks where the first one is blocked. The
    //    data repo publishes one release per library version, so
    //    /releases/latest/download/ always resolves to the newest files.
    //
    // Both serve the same two documents, so either is authoritative. A
    // self-hosted CDN can be prepended here later without touching anything
    // else (see docs/device-library-update-protocol.md).
    //
    // NOTE: the branch in URL 1 must be the data repository's default branch
    // -- "main" is what GitHub creates today.
    return {QStringLiteral("https://raw.githubusercontent.com/ubibot-open/device-library/main"),
            QStringLiteral("https://github.com/ubibot-open/device-library/releases/latest/download")};
}

DeviceLibraryUpdateClient::DeviceLibraryUpdateClient(QStringList baseUrls, QString apiKey, QObject *parent)
    : QObject(parent), manager_(new QNetworkAccessManager(this)), apiKey_(std::move(apiKey)) {
    for (QString base : baseUrls) {
        base = base.trimmed();
        // Trailing slashes are trimmed so `base + "/version.json"` never
        // produces a doubled "//", however the value was written in .env.
        while (base.endsWith(QLatin1Char('/'))) base.chop(1);
        if (!base.isEmpty()) baseUrls_.push_back(base);
    }
}

void DeviceLibraryUpdateClient::get(const QString &path, const ResponseHandler &onFinished) {
    tryBase(0, path, onFinished);
}

void DeviceLibraryUpdateClient::tryBase(int index, const QString &path, const ResponseHandler &onFinished) {
    if (index >= baseUrls_.size()) {
        onFinished(false, QByteArray(), QByteArray(), tr("No update source configured."));
        return;
    }

    QUrl url(baseUrls_.at(index) + path);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("app"), QStringLiteral("ubibot-serial-assistant"));
    query.addQueryItem(QStringLiteral("appVersion"), QStringLiteral(APP_VERSION));
    url.setQuery(query);

    QNetworkRequest request(url);
    request.setTransferTimeout(kTimeoutMs);
    request.setRawHeader("Accept", "application/json");
    if (!apiKey_.isEmpty()) request.setRawHeader("X-Api-Key", apiKey_.toUtf8());

    QNetworkReply *reply = manager_->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, index, path, onFinished] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();

        if (reply->error() == QNetworkReply::NoError) {
            onFinished(true, body, reply->rawHeader("X-Content-SHA256"), QString());
            return;
        }
        if (index + 1 < baseUrls_.size()) {
            // Unreachable host, a DNS block, a 404 on a half-set-up mirror --
            // all of it means "try the next one"; only the last failure is
            // worth reporting.
            tryBase(index + 1, path, onFinished);
            return;
        }
        onFinished(false, QByteArray(), QByteArray(),
                   tr("Could not reach the update server: %1").arg(reply->errorString()));
    });
}

void DeviceLibraryUpdateClient::checkForUpdate(const QString &currentVersion) {
    pendingSha256_.clear();

    if (!isConfigured()) {
        emit checkFinished(false, false, QString(), QString(), QString(), tr("No update source configured."));
        return;
    }

    get(QStringLiteral("/version.json"),
        [this, currentVersion](bool ok, const QByteArray &body, const QByteArray &, const QString &error) {
            if (!ok) {
                emit checkFinished(false, false, QString(), QString(), QString(), error);
                return;
            }

            QJsonParseError parseError;
            const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
            if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                emit checkFinished(false, false, QString(), QString(), QString(),
                                   tr("Malformed response: %1").arg(parseError.errorString()));
                return;
            }

            const QJsonObject obj = doc.object();
            const QString envelopeErr = envelopeError(obj);
            if (!envelopeErr.isNull()) {
                emit checkFinished(false, false, QString(), QString(), QString(), envelopeErr);
                return;
            }

            const QString remoteVersion = obj.value(QStringLiteral("version")).toString();
            const QString minAppVersion = obj.value(QStringLiteral("minAppVersion")).toString();
            const QString message = readLocalizedField(obj, "changelog").text();
            // Kept for fetchLatest(): static hosting cannot send an
            // X-Content-SHA256 header, so the manifest is where the expected
            // hash comes from.
            pendingSha256_ = obj.value(QStringLiteral("sha256")).toString();

            // Only a *higher* remote version is an update. The documented
            // lib-YYYY.MM.DD[.N] form sorts correctly as plain text, but a
            // plain != would also offer a downgrade when the published
            // library is older than the loaded one (a rolled-back CDN, a
            // build that shipped a newer bundled library, a fork...).
            const bool updateAvailable = !remoteVersion.isEmpty() && remoteVersion > currentVersion;
            emit checkFinished(true, updateAvailable, remoteVersion, minAppVersion, message, QString());
        });
}

void DeviceLibraryUpdateClient::fetchLatest() {
    if (!isConfigured()) {
        emit fetchFinished(false, QString(), QByteArray(), tr("No update source configured."));
        return;
    }

    get(QStringLiteral("/devices.json"),
        [this](bool ok, const QByteArray &body, const QByteArray &sha256Header, const QString &error) {
            if (!ok) {
                emit fetchFinished(false, QString(), QByteArray(), error);
                return;
            }

            // A self-hosted server may still send the header; the published
            // static files can't, so the manifest's hash is the normal path.
            // Neither present means "can't verify", which is not treated as a
            // failure (see docs/device-library-update-protocol.md).
            QByteArray expectedHex = sha256Header.trimmed();
            if (expectedHex.isEmpty()) expectedHex = pendingSha256_.trimmed().toLatin1();
            if (!expectedHex.isEmpty()) {
                const QByteArray actualHex = QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
                if (actualHex.compare(expectedHex, Qt::CaseInsensitive) != 0) {
                    // Two ordinary causes: a truncated download, or a CDN
                    // serving version.json and devices.json from different
                    // publish generations. Both are fixed by trying again.
                    emit fetchFinished(false, QString(), QByteArray(),
                                        tr("Checksum mismatch -- the download may be incomplete or stale. "
                                           "Please try again."));
                    return;
                }
            }

            QJsonParseError parseError;
            const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
            if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                emit fetchFinished(false, QString(), QByteArray(),
                                    tr("Malformed response: %1").arg(parseError.errorString()));
                return;
            }

            const QJsonObject obj = doc.object();
            const QString envelopeErr = envelopeError(obj);
            if (!envelopeErr.isNull()) {
                emit fetchFinished(false, QString(), QByteArray(), envelopeErr);
                return;
            }
            if (!obj.contains(QStringLiteral("models"))) {
                emit fetchFinished(false, QString(), QByteArray(), tr("Response has no models[] array."));
                return;
            }

            emit fetchFinished(true, obj.value(QStringLiteral("version")).toString(), body, QString());
        });
}
