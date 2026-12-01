// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/log_path.h"

#include <QDir>

namespace {

// Comfortably short of the Windows MAX_PATH limit once a folder and ".hex.txt"
// are appended, while still longer than any device-model-based suggestion.
constexpr int kMaxBaseNameChars = 100;

// The stem (text before the first dot) of a reserved device name addresses the
// device itself on Windows -- "con.log" is not a file at all.
bool isReservedDeviceName(const QString &stem) {
    const QString upper = stem.toUpper();
    if (upper.isEmpty()) return false;
    if (upper == QLatin1String("CON") || upper == QLatin1String("PRN") || upper == QLatin1String("AUX") ||
        upper == QLatin1String("NUL"))
        return true;
    if (upper.size() == 4 && (upper.startsWith(QLatin1String("COM")) || upper.startsWith(QLatin1String("LPT"))))
        return upper.at(3) >= QLatin1Char('1') && upper.at(3) <= QLatin1Char('9');
    return false;
}

void dropTrailingDotsAndSpaces(QString *name) {
    while (!name->isEmpty() &&
           (name->endsWith(QLatin1Char('.')) || name->endsWith(QLatin1Char(' '))))
        name->chop(1);
}

}  // namespace

QString LogPath::sanitizeBaseName(const QString &name) {
    static const QString kForbidden = QStringLiteral("/\\:*?\"<>|");
    QString out;
    out.reserve(name.size());
    for (const QChar c : name) {
        if (c.unicode() < 0x20 || kForbidden.contains(c)) continue;
        out += c;
    }

    out = out.trimmed();
    dropTrailingDotsAndSpaces(&out);
    if (out.size() > kMaxBaseNameChars) {
        out.truncate(kMaxBaseNameChars);
        // A cut through a surrogate pair would leave a lone half that Windows
        // can't represent in a file name.
        if (!out.isEmpty() && out.at(out.size() - 1).isHighSurrogate()) out.chop(1);
        // The cut can land on one of them again.
        out = out.trimmed();
        dropTrailingDotsAndSpaces(&out);
    }

    const int dot = out.indexOf(QLatin1Char('.'));
    if (isReservedDeviceName(dot >= 0 ? out.left(dot) : out)) out.prepend(QLatin1Char('_'));
    return out;
}

QString LogPath::resolveDirectory(const QString &requested, const QString &fallback) {
    const QString trimmed = requested.trimmed();
    if (trimmed.isEmpty()) return fallback;
    if (QDir::isAbsolutePath(trimmed)) return trimmed;
    return QDir(fallback).filePath(trimmed);
}
