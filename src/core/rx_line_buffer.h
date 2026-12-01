// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include <QByteArray>
#include <QList>

// Reassembles the serial byte stream into log lines.
//
// A QSerialPort read() hands over whatever the driver had buffered, not one
// line -- so "one log entry per read" both splits a long line (a 100-byte
// response takes ~104 ms to arrive at 9600 baud, as several chunks) and merges
// several short ones. The rules here:
//
//   * '\n' ends a line; a trailing '\r' is dropped (CRLF).
//   * A tail with no '\n' is only considered a line of its own once the
//     stream has been quiet for kQuietMs. AppController restarts its
//     single-shot timer on every chunk, so the timer firing *is* "quiet".
//   * Because that alone never fires for a device that never sends '\n'
//     (dribbling telemetry, a binary stream), feed() also hands the tail over
//     once it has been buffered for kMaxPartialMs, and a pathological stream
//     is capped by kMaxBufferedLine.
//
// The clock is passed in as `nowMs` (any monotonic millisecond source) rather
// than read here, so tests can drive the exact same rules without waiting.
class RxLineBuffer {
public:
    // How long the stream has to be idle before an unterminated tail is
    // treated as a complete line.
    static constexpr int kQuietMs = 80;
    // ...and how long a tail may be buffered at all when the stream never
    // goes idle (but also never sends '\n').
    static constexpr int kMaxPartialMs = 1000;
    // Hard cap for a stream with no line structure at all.
    static constexpr int kMaxBufferedLine = 8192;

    // Appends `chunk` and returns, in order, the lines that are complete now.
    // The pending tail is included as a final element when it has been
    // buffered for kMaxPartialMs or has reached kMaxBufferedLine -- the two
    // cases where waiting longer would hide data.
    QList<QByteArray> feed(const QByteArray &chunk, qint64 nowMs);

    // The buffered tail (empty when nothing is pending), consuming it. Also
    // drops a trailing '\r', the same way a '\n'-terminated line does.
    QByteArray takeRemainder();

    // True when the buffered tail has been idle for kQuietMs as of `nowMs`,
    // i.e. the flush timer should hand it over now. The timer is re-armed on
    // every chunk, so this normally always holds when it fires; AppController
    // asks anyway so a chunk that landed in between cannot end a line early.
    bool quietElapsed(qint64 nowMs) const;

    bool isEmpty() const { return buffer_.isEmpty(); }
    int size() const { return buffer_.size(); }

private:
    QByteArray buffer_;
    // When the current unterminated tail started accumulating; -1 when there
    // is no tail. Only used for the kMaxPartialMs limit.
    qint64 partialSinceMs_ = -1;
    // When the most recent chunk arrived; -1 when the buffer is empty. This is
    // what "quiet" is measured from.
    qint64 lastChunkMs_ = -1;
};
