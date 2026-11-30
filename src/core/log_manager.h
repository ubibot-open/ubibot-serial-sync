// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include "core/log_entry.h"

#include <QDate>
#include <QFile>
#include <QObject>
#include <QTextStream>
#include <QVector>

// Format used both by SaveLogDialog's one-shot export and by continuous
// (auto-rotating) file logging.
enum class LogFileFormat { PlainText, Csv, HexDump };

// Owns the in-memory scrollback for the data monitor plus RX/TX byte
// counters, and optionally mirrors every entry to disk in real time with a
// daily-rotating file (see setContinuousLogging()).
class LogManager : public QObject {
    Q_OBJECT
public:
    explicit LogManager(QObject *parent = nullptr);

    void append(LogKind kind, const QByteArray &data);
    // Same as calling append() once per line, but as ONE mutation + ONE set
    // of signals instead of `lines.size()` of each -- see the appendBatch()
    // comment below for why that difference matters. AppController's RX
    // line-splitter is the only caller that can realistically hand this
    // more than a handful of lines at once (a device dumping a large stored
    // log all at once, say), but nothing stops any other bursty caller from
    // using it too.
    void appendBatch(LogKind kind, const QList<QByteArray> &lines);
    void clear();

    const QVector<LogEntry> &entries() const { return entries_; }
    qint64 rxBytes() const { return rxBytes_; }
    qint64 txBytes() const { return txBytes_; }
    // Total lines ever appended, regardless of kind -- unlike entries().
    // size() (what the data monitor actually keeps/renders), this never
    // stops climbing once the scrollback fills up to capacity_, the same
    // way rxBytes()/txBytes() already count everything ever received/sent
    // rather than just what's currently in memory.
    qint64 totalLineCount() const { return totalLines_; }

    // One-shot export of everything currently in memory. Returns false (and
    // fills *error) when the folder can't be created, the file can't be
    // opened, or any byte of the write itself fails -- a "saved" that leaves
    // a truncated or empty file behind would be worse than an error message.
    bool exportToFile(const QString &path, LogFileFormat format, QString *error = nullptr) const;

    // When enabled, every appended entry is also written to
    // "<dir>/<baseName>-YYYYMMDD.log" (plain text), rolling to a new file the
    // first time an entry lands on a new local date.
    //
    // Continuous logging stays enabled only for as long as it actually works:
    // if the file can't be opened (folder removed, permissions, a lock, a full
    // disk) or a write fails, continuousLoggingFailed() is emitted once, the
    // feature switches itself off (so it doesn't retry -- and stay silent --
    // on every following line), and callers are expected to tell the user.
    void setContinuousLogging(bool enabled, const QString &dir = QString(),
                               const QString &baseName = QString());
    bool continuousLoggingEnabled() const { return continuousEnabled_; }

signals:
    void cleared();
    void countersChanged(qint64 rxBytes, qint64 txBytes);
    // Emitted (at most once per enable) when continuous logging had to be
    // turned off because the file could not be opened or written -- see
    // setContinuousLogging()'s comment. Never emitted while it is working.
    void continuousLoggingFailed(const QString &message);

    // `count` new entries were just pushed onto the back of entries() --
    // i.e. entries()[entries().size() - count .. entries().size() - 1].
    // Was a single entryAdded(const LogEntry &) fired once per line; a
    // device firehosing hundreds of thousands of lines in one go (a stored
    // log dumped over serial, say) turned that into hundreds of thousands
    // of separate QAbstractListModel row-insert cycles AND hundreds of
    // thousands of separate single-line inserts into the data monitor's
    // TextEdit document -- each individually cheap, but a
    // QTextDocument::remove() at position 0 (see the eviction signals
    // below) is not O(1) in document size, and paying that cost once per
    // line rather than once per *batch* is what actually froze the UI.
    // LogListModel batches every kept line's text into one string and
    // fires one lineAppended() for the lot, rather than once per entry.
    void entriesAppended(int count);

    // Bracket the removal of entries()[0 .. count-1] when appendBatch()
    // trims the scrollback to capacity_, so a QAbstractListModel view
    // (LogListModel) can call beginRemoveRows()/endRemoveRows() around the
    // actual mutation instead of guessing, and so it can compute the
    // combined rendered length of every evicted line while they're still
    // present (entriesAboutToBeEvicted fires before the erase; the
    // corresponding entriesAppended for whatever's replacing them always
    // follows, same as the old single-entry version did).
    void entriesAboutToBeEvicted(int count);
    void entriesEvicted();

    // Bracket a wholesale replacement of the scrollback -- what appendBatch()
    // does when one call adds and/or evicts more than kBulkThreshold lines.
    // The pair straddles the actual mutation (began -> entries_ rewritten ->
    // ended) so a QAbstractItemModel can hold beginResetModel()/
    // endResetModel() around it. Firing only afterwards would leave a window
    // in which rowCount() has already changed while every view still holds
    // the old one -- a plain contract violation, and the reason this used to
    // be one signal that a 50 ms timer acted on.
    //
    // The expensive half (re-rendering the data monitor's whole document) is
    // still debounced on top of this; only the reset itself is synchronous.
    // See LogListModel's handling.
    void bulkChangeBegan();
    void bulkChangeEnded();

private:
    // `flush` is false when called from a loop that will flush once itself
    // after -- appendBatch() writing a few hundred thousand lines to the
    // continuous log file one fsync-ing QTextStream::flush() at a time
    // would trade the freeze this whole change is fixing for a slower one.
    void writeContinuous(const LogEntry &entry, bool flush = true);
    void rotateContinuousFile(const QDate &date);
    // Turns continuous logging off for good and reports why, once -- see
    // setContinuousLogging()'s comment. A no-op when it's already off.
    void failContinuous(const QString &message);
    static QString formatLine(const LogEntry &e, LogFileFormat format);
    static QString dirTag(LogKind k);

    QVector<LogEntry> entries_;
    int capacity_ = 5000;
    qint64 rxBytes_ = 0;
    qint64 txBytes_ = 0;
    qint64 totalLines_ = 0;

    bool continuousEnabled_ = false;
    QString continuousDir_;
    QString continuousBaseName_;
    QDate continuousDate_;
    QFile continuousFile_;
    QTextStream continuousStream_;
};
