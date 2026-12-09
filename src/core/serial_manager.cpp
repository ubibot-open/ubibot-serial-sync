// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/serial_manager.h"

#include <QSerialPortInfo>

SerialManager::SerialManager(QObject *parent) : QObject(parent) {
    connect(&port_, &QSerialPort::readyRead, this, &SerialManager::handleReadyRead);
    connect(&port_, &QSerialPort::errorOccurred, this, &SerialManager::handleError);
}

SerialManager::~SerialManager() {
    // Deliberately not close(): see the header. The QSerialPort member below
    // releases the handle on its own, and no signal is emitted from a
    // destructor here.
    if (port_.isOpen()) port_.close();
}

QVector<SerialManager::PortInfo> SerialManager::availablePorts() {
    QVector<PortInfo> result;
    const auto ports = QSerialPortInfo::availablePorts();
    result.reserve(ports.size());
    for (const QSerialPortInfo &info : ports) {
#ifdef Q_OS_MACOS
        // macOS lists every serial device twice: tty.* (dial-in) and cu.*
        // (callout). Opening tty.* can block until the line asserts carrier
        // detect, and every real device has a cu.* counterpart, so serial
        // tools conventionally offer only cu.* -- drop the tty.* duplicates.
        if (info.portName().startsWith(QLatin1String("tty."))) continue;

        // Pseudo ports that exist on every Mac with no hardware behind them
        // (the kernel debug console, the Bluetooth serial profile's
        // placeholder, ...). A real port has a USB identity or at least a
        // driver-provided description; these have neither.
        if (!info.hasVendorIdentifier() && !info.hasProductIdentifier() &&
            info.description().isEmpty())
            continue;
#endif
        PortInfo pi;
        pi.portName = info.portName();
        pi.description = info.description();

        // UbiBot's USB-serial adapters are built around the WCH CH340
        // (VID 0x1A86) and Silicon Labs CP210x (VID 0x10C4) bridge chips;
        // flag those as the likely-correct pick in the port picker.
        // (QtSerialPort has no cross-platform "is this port already open
        // elsewhere" query -- the only way to find out is to attempt
        // open(), which has side effects -- so there's no "Busy" detection
        // here.)
        if (info.hasVendorIdentifier() && info.vendorIdentifier() == 0x1A86) {
            pi.chipLabel = QStringLiteral("CH340");
        } else if (info.hasVendorIdentifier() && info.vendorIdentifier() == 0x10C4) {
            pi.chipLabel = QStringLiteral("CP210x");
        }
        pi.hint = pi.chipLabel.isEmpty() ? PortHint::Available : PortHint::Recommended;
        result.push_back(pi);
    }
    return result;
}

bool SerialManager::open(const SerialConfig &cfg, QString *error) {
    close();

    // Each setter can be refused (a value the platform/driver can't
    // represent); QSerialPort then keeps whatever it had, so open() would
    // happily succeed while the line is actually running at a different
    // setting than the one the user picked. Check them before opening.
    port_.setPortName(cfg.portName);
    struct Setting {
        // Translated here rather than a plain char*: the message below reads
        // as one sentence ("...does not support the requested baud rate"), and
        // an English fragment inside a localized one looked broken.
        QString label;
        bool applied;
    };
    const Setting settings[] = {
        {tr("baud rate"), port_.setBaudRate(cfg.baudRate)},
        {tr("data bits"), port_.setDataBits(cfg.dataBits)},
        {tr("parity"), port_.setParity(cfg.parity)},
        {tr("stop bits"), port_.setStopBits(cfg.stopBits)},
        {tr("flow control"), port_.setFlowControl(cfg.flowControl)},
    };
    for (const Setting &setting : settings) {
        if (setting.applied) continue;
        if (error) *error = tr("This port does not support the requested %1.").arg(setting.label);
        port_.clearError();
        return false;
    }

    if (!port_.open(QIODevice::ReadWrite)) {
        if (error) *error = port_.errorString();
        return false;
    }

    cfg_ = cfg;
    emit opened(cfg_);
    return true;
}

void SerialManager::close() {
    if (port_.isOpen()) {
        port_.close();
        emit closed();
    }
}

bool SerialManager::isOpen() const {
    return port_.isOpen();
}

qint64 SerialManager::write(const QByteArray &data) {
    if (!port_.isOpen()) return -1;
    return port_.write(data);
}

QString SerialManager::portSummary() const { return summaryFor(cfg_); }

QString SerialManager::summaryFor(const SerialConfig &cfg) {
    auto parityChar = [](QSerialPort::Parity p) {
        switch (p) {
        case QSerialPort::NoParity: return QStringLiteral("N");
        case QSerialPort::EvenParity: return QStringLiteral("E");
        case QSerialPort::OddParity: return QStringLiteral("O");
        case QSerialPort::SpaceParity: return QStringLiteral("S");
        case QSerialPort::MarkParity: return QStringLiteral("M");
        default: return QStringLiteral("?");
        }
    };
    auto stopBitsText = [](QSerialPort::StopBits s) {
        switch (s) {
        case QSerialPort::OneStop: return QStringLiteral("1");
        case QSerialPort::OneAndHalfStop: return QStringLiteral("1.5");
        case QSerialPort::TwoStop: return QStringLiteral("2");
        default: return QStringLiteral("?");
        }
    };
    return QStringLiteral("%1 %2-%3-%4")
        .arg(cfg.baudRate)
        .arg(int(cfg.dataBits))
        .arg(parityChar(cfg.parity), stopBitsText(cfg.stopBits));
}

void SerialManager::handleReadyRead() {
    emit dataReceived(port_.readAll());
}

void SerialManager::handleError(QSerialPort::SerialPortError err) {
    if (err == QSerialPort::NoError) return;

    // QSerialPort has no dedicated "device physically removed" signal --
    // unplugging a USB-serial adapter while its port is open just makes the
    // next read/write fail, and on Windows that most often comes back as
    // PermissionError ("Access is denied", which is misleading here since
    // nothing about permissions changed) rather than ResourceError.
    // DeviceNotFoundError covers the equivalent case on Linux/macOS or on a
    // later open() attempt. Whichever of the three shows up, it means the
    // port is simply gone, not that something is wrong with how this app is
    // talking to it -- report that plainly instead of surfacing the raw,
    // platform-specific OS string, and close our side of the connection so
    // the toolbar's Open/Close port button (bound to isOpen()) doesn't
    // stay stuck on "Close port" for a port that no longer exists to close.
    const bool disconnected = err == QSerialPort::ResourceError || err == QSerialPort::PermissionError ||
                               err == QSerialPort::DeviceNotFoundError;
    if (disconnected && port_.isOpen()) {
        // Nothing below may run on this call stack. On Windows the error is
        // delivered from the overlapped-I/O completion routine that the
        // port's own pending read is still inside, so closing the port -- and
        // equally, handing the buffered tail to the log views, which rebuilds
        // a document -- tears that notifier down while it is still executing.
        // The result is an access violation inside ntdll, which is what
        // pulling a cable looked like: the window just vanished. Deferring by
        // one event-loop turn lets the completion routine return first.
        if (!disconnectQueued_) {
            disconnectQueued_ = true;
            QMetaObject::invokeMethod(this, &SerialManager::finishDisconnect, Qt::QueuedConnection);
        }
        return;
    }

    // QSerialPort keeps the error latched until it is cleared, so every
    // later read/write would look like it failed the same way.
    const QString message = port_.errorString();
    port_.clearError();
    emit errorOccurred(message);
}

void SerialManager::finishDisconnect() {
    disconnectQueued_ = false;
    // The user may have closed the port in the meantime, in which case there
    // is nothing left to report and no data left to rescue.
    if (!port_.isOpen()) return;

    // Drain whatever the driver already buffered before letting go of the
    // port: when the cable is pulled, the last lines a device sent are
    // usually sitting in that buffer, and closing straight away throws
    // away exactly the tail of the session someone is trying to read
    // (a reset reason, a final error, the response that timed out).
    const QByteArray tail = port_.readAll();
    if (!tail.isEmpty()) emit dataReceived(tail);
    // close() first, so the listener's own closed() handling flushes that tail
    // (it may be a line without its '\n', which it buffers) before the error
    // line is written -- otherwise the log reads "disconnected" followed by
    // data that looks like it arrived after the disconnect.
    close();
    emit errorOccurred(tr("Serial port disconnected."));
}
