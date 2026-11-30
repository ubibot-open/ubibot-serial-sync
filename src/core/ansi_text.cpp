// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#include "core/ansi_text.h"

namespace AnsiText {

QString stripToPlain(const QString &raw) {
    QString out;
    out.reserve(raw.size());

    int i = 0;
    const int n = raw.size();
    while (i < n) {
        const QChar ch = raw.at(i);

        if (ch.unicode() == 0x1b) {
            int j = i + 1;
            if (j < n && raw.at(j) == QLatin1Char('[')) {
                // CSI sequence: ESC [ <parameter/intermediate bytes> <final>.
                // The final byte is anything in 0x40-0x7E -- not just letters:
                // '@' (insert), '~' (function keys), '`' and friends are all
                // valid finals, and scanning for a letter instead used to run
                // straight past them and swallow the text that followed.
                // Consumed and dropped regardless of what it actually is
                // (color, cursor movement, clear-line, ...); none of it means
                // anything once rendered as plain text.
                ++j;
                while (j < n && (raw.at(j).unicode() < 0x40 || raw.at(j).unicode() > 0x7E)) ++j;
                if (j >= n) break;  // unterminated at the end of the buffer -- stop, don't emit it
                i = j + 1;
            } else if (j < n && raw.at(j) == QLatin1Char(']')) {
                // OSC: ESC ] <text> terminated by BEL or ST (ESC \). Devices
                // use it for window titles and boot banners; the payload is
                // not meant to be displayed. Dropping only the ESC byte used to
                // leak "]0;ubibot" into the middle of the log.
                ++j;
                while (j < n) {
                    if (raw.at(j) == QLatin1Char('\a')) {  // BEL
                        ++j;
                        break;
                    }
                    if (raw.at(j) == QLatin1Char('\x1b') && j + 1 < n && raw.at(j + 1) == QLatin1Char('\\')) {
                        j += 2;  // ST
                        break;
                    }
                    ++j;
                }
                if (j >= n) break;  // unterminated: same policy as CSI above
                i = j;
            } else {
                // Any other ESC sequence: optional intermediate bytes
                // (0x20-0x2F), then one final byte (0x30-0x7E) -- e.g.
                // ESC ( B, the charset selection some boot ROMs emit.
                while (j < n && raw.at(j).unicode() >= 0x20 && raw.at(j).unicode() <= 0x2F) ++j;
                if (j >= n) break;
                i = j + 1;
            }
            continue;
        }

        switch (ch.unicode()) {
        case '\r':
            ++i;
            continue;  // bare \r dropped -- a paired \r\n is already handled by the caller
        case '\t':
            out += QStringLiteral("    ");
            ++i;
            continue;
        default:
            // Other C0 control bytes are dropped rather than passed
            // through -- a noisy line or a mid-frame baud mismatch can
            // drop stray NUL/BEL/etc. bytes into the stream, and Qt's text
            // renderer draws those as visible tofu glyphs instead of
            // silently ignoring them the way a real terminal would.
            if (ch.unicode() >= 0x20) out += ch;
            ++i;
        }
    }
    return out;
}

}  // namespace AnsiText
