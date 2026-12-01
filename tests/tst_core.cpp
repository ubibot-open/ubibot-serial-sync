// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

// Unit tests for the pure helpers behind the send/receive paths: CRC-16/MODBUS
// framing, HEX <-> text conversion for the send box, the ANSI/control-byte
// stripping the data monitor renders through, and the line reassembly that
// turns arbitrary serial chunks back into log lines, plus the Windows file-name
// rules behind "save log". None of them touches a serial port or the GUI, so
// they need no application object.

#include "core/ansi_text.h"
#include "core/crc16.h"
#include "core/hex_text.h"
#include "core/log_path.h"
#include "core/rx_line_buffer.h"

#include <QDir>
#include <QTest>

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    void crc16MatchesReference();
    void crc16BytesAreLowByteFirst();

    void hexParseAcceptsCommonShapes();
    void hexParseRejectsGarbage_data();
    void hexParseRejectsGarbage();
    void hexFormatIsSpaceSeparated();

    void asciiDraftConversion();
    void asciiDraftRoundTripsUtf8();

    void ansiStripsColorAndControls_data();
    void ansiStripsColorAndControls();

    void rxBufferAssemblesLineAcrossSlowChunks();
    void rxBufferSplitsSeveralLinesInOneChunk();
    void rxBufferKeepsTailUntilTaken();
    void rxBufferForcesTailAfterMaxAge();
    void rxBufferCapsNewlineLessStream();
    void rxBufferQuietSpellDetectsIdleStream();

    void logPathSanitizesWindowsFileNames();
    void logPathResolvesRelativeDirectories();
};

// CRC-16/MODBUS's published check value: crc("123456789") == 0x4B37, and the
// empty input is the initial register (0xFFFF).
void CoreTests::crc16MatchesReference() {
    QCOMPARE(Crc16::modbus(QByteArrayLiteral("123456789")), quint16(0x4B37));
    QCOMPARE(Crc16::modbus(QByteArray()), quint16(0xFFFF));
}

void CoreTests::crc16BytesAreLowByteFirst() {
    // The wire order is what actually matters: MODBUS sends the low byte
    // first, and a device that disagrees would reject every CRC-framed
    // command this app sends.
    const QByteArray crc = Crc16::modbusBytes(QByteArrayLiteral("123456789"));
    QCOMPARE(crc.size(), 2);
    QCOMPARE(quint8(crc.at(0)), quint8(0x37));
    QCOMPARE(quint8(crc.at(1)), quint8(0x4B));

    // ...and it is computed over the payload only, so appending it does not
    // change what it covers.
    QByteArray framed = QByteArrayLiteral("123456789");
    framed += Crc16::modbusBytes(framed);
    QCOMPARE(framed.size(), 11);
}

void CoreTests::hexParseAcceptsCommonShapes() {
    QByteArray out;

    QVERIFY(HexText::parse(QStringLiteral("7B 22 0D 0A"), &out));
    QCOMPARE(out, QByteArray("\x7B\x22\x0D\x0A", 4));

    QVERIFY(HexText::parse(QStringLiteral("7b"), &out));
    QCOMPARE(out, QByteArray("\x7B", 1));

    // A leading "0x" per token, and the separators people actually paste:
    // comma, semicolon, colon and dash.
    QVERIFY(HexText::parse(QStringLiteral("0x7B 0x22"), &out));
    QCOMPARE(out, QByteArray("\x7B\x22", 2));
    QVERIFY(HexText::parse(QStringLiteral("7B,22;0D:0A"), &out));
    QCOMPARE(out, QByteArray("\x7B\x22\x0D\x0A", 4));
    QVERIFY(HexText::parse(QStringLiteral("7B-22"), &out));
    QCOMPARE(out, QByteArray("\x7B\x22", 2));

    // Nothing to parse is not an error -- the caller decides whether empty
    // output means "don't send".
    QVERIFY(HexText::parse(QString(), &out));
    QVERIFY(out.isEmpty());
}

void CoreTests::hexParseRejectsGarbage_data() {
    QTest::addColumn<QString>("input");
    // Strictness is the point: QByteArray::fromHex() silently drops anything
    // that isn't a hex digit, which turned {"command":"ReadProduct"} into
    // CA DE AD DC instead of reporting a typo.
    QTest::newRow("odd digit count") << QStringLiteral("7B 2");
    QTest::newRow("non-hex letter") << QStringLiteral("7B 2G");
    QTest::newRow("json text") << QStringLiteral("{\"command\":\"ReadProduct\"}");
    QTest::newRow("AT command") << QStringLiteral("AT+VER?");
    QTest::newRow("lone 0x") << QStringLiteral("0x");
    QTest::newRow("prefix mid-token") << QStringLiteral("0x7B0x22");
}

void CoreTests::hexParseRejectsGarbage() {
    QFETCH(QString, input);
    QByteArray out;
    QVERIFY(!HexText::parse(input, &out));
}

void CoreTests::hexFormatIsSpaceSeparated() {
    const QByteArray bytes("\x7B\x22\x0A", 3);
    QCOMPARE(HexText::format(bytes), QStringLiteral("7B 22 0A"));
    QVERIFY(HexText::format(QByteArray()).isEmpty());
}

void CoreTests::asciiDraftConversion() {
    // ASCII -> HEX always shows the CRLF an ASCII-mode send would append...
    QCOMPARE(HexText::fromAsciiDraft(QStringLiteral("hi")), QStringLiteral("68 69 0D 0A"));
    // ...but never twice.
    QCOMPARE(HexText::fromAsciiDraft(QStringLiteral("hi\r\n")), QStringLiteral("68 69 0D 0A"));

    // and back again, dropping the terminator so the box round-trips.
    QString text;
    QCOMPARE(HexText::toAsciiDraft(QStringLiteral("68 69 0D 0A"), &text), HexText::ToAsciiResult::Ok);
    QCOMPARE(text, QStringLiteral("hi"));

    QCOMPARE(HexText::toAsciiDraft(QStringLiteral("zz"), &text), HexText::ToAsciiResult::InvalidHex);
    // Bytes that have no text form must not be silently mangled into '?'.
    QCOMPARE(HexText::toAsciiDraft(QStringLiteral("00 01 02"), &text), HexText::ToAsciiResult::NotText);
}

void CoreTests::asciiDraftRoundTripsUtf8() {
    const QString original = QStringLiteral("温度 25℃");
    const QString hex = HexText::fromAsciiDraft(original);
    QVERIFY(hex.endsWith(QStringLiteral("0D 0A")));

    QString back;
    QCOMPARE(HexText::toAsciiDraft(hex, &back), HexText::ToAsciiResult::Ok);
    QCOMPARE(back, original);
}

void CoreTests::ansiStripsColorAndControls_data() {
    QTest::addColumn<QString>("input");
    QTest::addColumn<QString>("expected");

    QTest::newRow("sgr colour") << QStringLiteral("\x1b[32mok\x1b[0m") << QStringLiteral("ok");
    QTest::newRow("tab to four spaces") << QStringLiteral("a\tb") << QStringLiteral("a    b");
    QTest::newRow("bare CR dropped") << QStringLiteral("a\rb") << QStringLiteral("ab");
    QTest::newRow("NUL dropped") << QStringLiteral("a\0b") << QStringLiteral("ab");
    // '@' is a valid CSI final byte (insert-characters); scanning for a letter
    // instead used to run past it and eat the text after it.
    QTest::newRow("non-letter CSI final") << QStringLiteral("x\x1b[1@y") << QStringLiteral("xy");
    // OSC (window title / boot banner), BEL- and ST-terminated alike.
    QTest::newRow("OSC + BEL") << (QStringLiteral("\x1b]0;ubibot") + QLatin1Char('\a') + QStringLiteral("boot ok"))
                               << QStringLiteral("boot ok");
    QTest::newRow("OSC + ST") << (QStringLiteral("\x1b]0;ubibot") + QStringLiteral("\x1b\\") +
                                     QStringLiteral("boot ok"))
                              << QStringLiteral("boot ok");
    // Other ESC sequences: intermediates then one final byte.
    QTest::newRow("charset select") << QStringLiteral("\x1b(Btext") << QStringLiteral("text");
    // An unterminated sequence at the end of the line drops the remnants
    // rather than printing half an escape.
    QTest::newRow("unterminated CSI") << QStringLiteral("abc\x1b[32") << QStringLiteral("abc");
    QTest::newRow("plain text untouched") << QStringLiteral("AT+VER=1.2.3") << QStringLiteral("AT+VER=1.2.3");
}

void CoreTests::ansiStripsColorAndControls() {
    QFETCH(QString, input);
    QFETCH(QString, expected);
    QCOMPARE(AnsiText::stripToPlain(input), expected);
}

// The chunks below are the shape a 100-byte response arrives in at 9600 baud
// (~104 ms of wire time, delivered as several reads). Emitting one log entry
// per chunk -- or flushing the tail on a timer armed once and never restarted
// -- cut such a line in half; this is the regression that covers it.
void CoreTests::rxBufferAssemblesLineAcrossSlowChunks() {
    RxLineBuffer buffer;
    QVERIFY(buffer.feed(QByteArrayLiteral("{\"code\":2"), 0).isEmpty());
    QVERIFY(buffer.feed(QByteArrayLiteral("00,\"msg\":\"ok"), 40).isEmpty());
    QVERIFY(buffer.size() > 0);

    const QList<QByteArray> lines = buffer.feed(QByteArrayLiteral("\"}\r\n"), 90);
    QCOMPARE(lines.size(), 1);
    QCOMPARE(lines.at(0), QByteArrayLiteral("{\"code\":200,\"msg\":\"ok\"}"));
    QVERIFY(buffer.isEmpty());
}

void CoreTests::rxBufferSplitsSeveralLinesInOneChunk() {
    RxLineBuffer buffer;
    const QList<QByteArray> lines = buffer.feed(QByteArrayLiteral("one\r\ntwo\n"), 0);
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(0), QByteArrayLiteral("one"));
    QCOMPARE(lines.at(1), QByteArrayLiteral("two"));
    QVERIFY(buffer.isEmpty());
}

void CoreTests::rxBufferKeepsTailUntilTaken() {
    RxLineBuffer buffer;
    QVERIFY(buffer.feed(QByteArrayLiteral("no newline"), 0).isEmpty());
    QCOMPARE(buffer.size(), 10);
    // This is what the quiet-spell timer does in AppController when the
    // stream stays idle: a bare prompt still shows up.
    QCOMPARE(buffer.takeRemainder(), QByteArrayLiteral("no newline"));
    QVERIFY(buffer.isEmpty());

    // A trailing '\r' is dropped on the way out, same as in a CRLF line.
    QVERIFY(buffer.feed(QByteArrayLiteral("prompt> \r"), 0).isEmpty());
    QCOMPARE(buffer.takeRemainder(), QByteArrayLiteral("prompt> "));
}

void CoreTests::rxBufferForcesTailAfterMaxAge() {
    RxLineBuffer buffer;
    // A device that never goes quiet and never sends '\n' must not sit
    // invisible until the 8 KB cap.
    QVERIFY(buffer.feed(QByteArrayLiteral("aa"), 0).isEmpty());
    QVERIFY(buffer.feed(QByteArrayLiteral("bb"), RxLineBuffer::kMaxPartialMs - 1).isEmpty());

    const QList<QByteArray> lines = buffer.feed(QByteArrayLiteral("cc"), RxLineBuffer::kMaxPartialMs);
    QCOMPARE(lines.size(), 1);
    QCOMPARE(lines.at(0), QByteArrayLiteral("aabbcc"));
    QVERIFY(buffer.isEmpty());

    // The age is measured from a new tail's first chunk, not from the flush.
    QVERIFY(buffer.feed(QByteArrayLiteral("dd"), RxLineBuffer::kMaxPartialMs).isEmpty());
    QCOMPARE(buffer.takeRemainder(), QByteArrayLiteral("dd"));
}

void CoreTests::rxBufferCapsNewlineLessStream() {
    RxLineBuffer buffer;
    const int size = RxLineBuffer::kMaxBufferedLine + 10;
    const QList<QByteArray> lines = buffer.feed(QByteArray(size, 'x'), 0);
    QCOMPARE(lines.size(), 1);
    QCOMPARE(lines.at(0).size(), size);
    QVERIFY(buffer.isEmpty());
}

void CoreTests::rxBufferQuietSpellDetectsIdleStream() {
    RxLineBuffer buffer;
    QVERIFY(!buffer.quietElapsed(0));  // nothing buffered yet

    buffer.feed(QByteArrayLiteral("ab"), 100);
    QVERIFY(!buffer.quietElapsed(100 + RxLineBuffer::kQuietMs - 1));
    QVERIFY(buffer.quietElapsed(100 + RxLineBuffer::kQuietMs));

    // A chunk inside the spell restarts it: this is what keeps a line that is
    // still arriving in one piece.
    buffer.feed(QByteArrayLiteral("cd"), 150);
    QVERIFY(!buffer.quietElapsed(100 + RxLineBuffer::kQuietMs));
    QVERIFY(buffer.quietElapsed(150 + RxLineBuffer::kQuietMs));

    // ...but a readyRead that carried nothing is not activity.
    buffer.feed(QByteArray(), 220);
    QVERIFY(buffer.quietElapsed(150 + RxLineBuffer::kQuietMs));
}

void CoreTests::logPathSanitizesWindowsFileNames() {
    // Separators and the characters Windows forbids are dropped, so a typed
    // name can never steer the write out of the chosen folder.
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("../etc/passwd")), QStringLiteral("..etcpasswd"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("a: b?c*d|e")), QStringLiteral("a bcde"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("ws1 log")), QStringLiteral("ws1 log"));

    // Windows silently drops trailing dots and spaces; the name we check and
    // display has to match the name that ends up on disk.
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("log.")), QStringLiteral("log"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("  log ...  ")), QStringLiteral("log"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("...")), QString());

    // Reserved device names address the device, extension or not.
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("CON")), QStringLiteral("_CON"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("con.txt")), QStringLiteral("_con.txt"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("COM3")), QStringLiteral("_COM3"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("LPT9")), QStringLiteral("_LPT9"));
    // ...but only the real ones.
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("COM0")), QStringLiteral("COM0"));
    QCOMPARE(LogPath::sanitizeBaseName(QStringLiteral("console")), QStringLiteral("console"));

    // Capped so folder + name + extension stay inside MAX_PATH.
    QVERIFY(LogPath::sanitizeBaseName(QString(400, QLatin1Char('x'))).size() <= 100);
}

void CoreTests::logPathResolvesRelativeDirectories() {
    const QString fallback = QDir::toNativeSeparators(QDir::tempPath());
    QCOMPARE(LogPath::resolveDirectory(QString(), fallback), fallback);
    QCOMPARE(LogPath::resolveDirectory(QStringLiteral("   "), fallback), fallback);

    const QString absolute = QDir::toNativeSeparators(QDir::tempPath());
    QCOMPARE(LogPath::resolveDirectory(QStringLiteral("  %1  ").arg(absolute), fallback), absolute);

    // A relative path lands under the default folder, never under the process's
    // working directory (the install folder, possibly read-only).
    const QString resolved = QDir::cleanPath(LogPath::resolveDirectory(QStringLiteral("mysub"), fallback));
    QCOMPARE(resolved, QDir::cleanPath(QDir(fallback).filePath(QStringLiteral("mysub"))));
}

QTEST_APPLESS_MAIN(CoreTests)
#include "tst_core.moc"
