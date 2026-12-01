// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/rx_line_buffer.h"

QList<QByteArray> RxLineBuffer::feed(const QByteArray &chunk, qint64 nowMs) {
    QList<QByteArray> lines;
    // A readyRead with nothing to read is not stream activity, and counting it
    // as such would keep pushing the quiet-spell flush back.
    if (chunk.isEmpty()) return lines;

    lastChunkMs_ = nowMs;
    const bool hadTail = !buffer_.isEmpty();
    buffer_ += chunk;
    // A tail that starts with this chunk is timestamped now; one that was
    // already accumulating keeps its original start time, so a line spread
    // over many chunks is still measured from when it began.
    if (!hadTail && !buffer_.isEmpty()) partialSinceMs_ = nowMs;

    int start = 0;
    while (true) {
        const int newlineAt = buffer_.indexOf('\n', start);
        if (newlineAt < 0) break;
        QByteArray line = buffer_.mid(start, newlineAt - start);
        if (line.endsWith('\r')) line.chop(1);
        lines.push_back(line);
        start = newlineAt + 1;
    }
    if (start > 0) buffer_ = buffer_.mid(start);

    if (buffer_.isEmpty()) {
        partialSinceMs_ = -1;
        return lines;
    }

    // Whatever is left started after the last '\n' in this chunk.
    if (!hadTail || start > 0) partialSinceMs_ = nowMs;

    const bool tooLong = buffer_.size() >= kMaxBufferedLine;
    const bool waitedTooLong = partialSinceMs_ >= 0 && nowMs - partialSinceMs_ >= kMaxPartialMs;
    if (tooLong || waitedTooLong) lines.push_back(takeRemainder());

    return lines;
}

QByteArray RxLineBuffer::takeRemainder() {
    QByteArray tail = buffer_;
    buffer_.clear();
    partialSinceMs_ = -1;
    lastChunkMs_ = -1;
    if (tail.endsWith('\r')) tail.chop(1);
    return tail;
}

bool RxLineBuffer::quietElapsed(qint64 nowMs) const {
    return !buffer_.isEmpty() && lastChunkMs_ >= 0 && nowMs - lastChunkMs_ >= kQuietMs;
}
