// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "ui/main_window.h"

#include "core/settings_store.h"
#include "ui/main_view.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QVBoxLayout>

namespace ui {

namespace {

// A geometry saved on a monitor that has since been unplugged would put the
// window somewhere the user can't see or reach.
bool isOnSomeScreen(const QRect &frame) {
    for (QScreen *screen : QGuiApplication::screens())
        if (screen->availableGeometry().intersects(frame)) return true;
    return false;
}

}  // namespace

MainWindow::MainWindow(AppController *controller, QWidget *parent) : MainWindowBase(parent) {
    view_ = new MainView(controller, this);
#ifdef QLIGHT_HAS_FRAMELESS
    setCentralWidget(view_);
#else
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(view_);
#endif
    setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
    setMinimumSize(860, 600);

    // Last session's size/position first; the design size (1320 x 860,
    // shrunk to fit smaller screens) is only the first-run fallback.
    const QByteArray savedGeometry = SettingsStore().windowGeometry();
    if (savedGeometry.isEmpty() || !restoreGeometry(savedGeometry) || !isOnSomeScreen(frameGeometry())) {
        QSize size(1320, 860);
        if (QScreen *screen = QGuiApplication::primaryScreen()) {
            const QRect avail = screen->availableGeometry();
            size = size.boundedTo(avail.size() - QSize(40, 40));
            resize(size);
            move(avail.center() - QPoint(size.width() / 2, size.height() / 2));
        } else {
            resize(size);
        }
    }

    // closeEvent() is not the only way out: the self-updater quits through
    // QCoreApplication::quit(), and a session-end shutdown terminates without
    // closing windows, so the geometry would silently stop being remembered.
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::saveWindowGeometry);
    retranslateUi();
}

void MainWindow::changeEvent(QEvent *e) {
    MainWindowBase::changeEvent(e);
    if (e->type() == QEvent::LanguageChange) retranslateUi();
}

void MainWindow::closeEvent(QCloseEvent *e) {
    saveWindowGeometry();
    MainWindowBase::closeEvent(e);
}

void MainWindow::saveWindowGeometry() { SettingsStore().setWindowGeometry(saveGeometry()); }

void MainWindow::retranslateUi() { setWindowTitle(tr("UbiBot Serial Assistant")); }

}  // namespace ui
