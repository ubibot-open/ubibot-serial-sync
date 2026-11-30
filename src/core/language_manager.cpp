// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/language_manager.h"

#include <QCoreApplication>

namespace {

// "en" is the source language embedded in every tr() call, so it has no
// .ts/.qm file and is always available. Every other entry here must have a
// matching translations/ubibot_<code>.ts wired into CMakeLists.txt's
// qt_add_translations() call.
const QVector<LanguageInfo> kLanguages = {
    {QStringLiteral("en"), QStringLiteral("English")},
    {QStringLiteral("zh_CN"), QStringLiteral("简体中文")},
    {QStringLiteral("zh_TW"), QStringLiteral("繁體中文")},
    {QStringLiteral("ja"), QStringLiteral("日本語")},
    {QStringLiteral("ko"), QStringLiteral("한국어")},
    {QStringLiteral("ru"), QStringLiteral("Русский")},
    {QStringLiteral("fr"), QStringLiteral("Français")},
    {QStringLiteral("it"), QStringLiteral("Italiano")},
};

}  // namespace

LanguageManager::LanguageManager() = default;

LanguageManager &LanguageManager::instance() {
    static LanguageManager mgr;
    return mgr;
}

const QVector<LanguageInfo> &LanguageManager::availableLanguages() {
    return kLanguages;
}

void LanguageManager::setLanguage(const QString &code) {
    qApp->removeTranslator(&translator_);

    // "en" is the language every tr() call is written in, so it needs no
    // catalog; anything else has to load one. Treat a failed load as "this
    // build has no usable catalog for that language" and stay in English --
    // silently installing a translator that loaded nothing would leave the
    // picker showing 日本語 over an English UI.
    QString applied = code;
    if (code != QStringLiteral("en") &&
        !translator_.load(QStringLiteral(":/i18n/ubibot_%1.qm").arg(code))) {
        applied = QStringLiteral("en");
    }
    if (applied != QStringLiteral("en")) qApp->installTranslator(&translator_);

    current_ = applied;
    emit languageChanged(current_);
}

QString LanguageManager::pick(const QString &zh, const QString &en) const {
    const bool wantsChinese = current_.startsWith(QStringLiteral("zh"));
    if (wantsChinese) return zh.isEmpty() ? en : zh;
    return en.isEmpty() ? zh : en;
}
