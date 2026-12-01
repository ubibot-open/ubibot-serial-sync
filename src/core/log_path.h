// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include <QString>

// Turning what the user typed into SaveLogDialog into a path that can actually
// be written. Kept out of AppController, and free of any "where should logs
// go by default" lookup, so the Windows-specific rules can be tested on every
// platform.
namespace LogPath {

// A file base name Windows accepts, or an empty string when nothing usable is
// left:
//
//  * path separators and the characters Windows forbids are dropped -- a base
//    name must never be able to steer the write outside the folder the user
//    picked ("./../x"), or fail with an "invalid file name" that names no
//    character;
//  * trailing dots and spaces are removed: Windows drops them silently, so the
//    file would otherwise not be the name that was shown or checked;
//  * reserved device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9) get a leading
//    underscore -- "CON.txt" is still the device, extension or not, and
//    creating it fails with a bare OS error;
//  * the length is capped so folder + name + extension stay inside MAX_PATH.
QString sanitizeBaseName(const QString &name);

// The folder to write into: `requested` when it is absolute (or a relative
// path, resolved under `fallback`), else `fallback`. A relative or empty field
// must never end up resolved against the process's working directory -- that
// is the install folder, which is at best surprising and at worst read-only.
QString resolveDirectory(const QString &requested, const QString &fallback);

}  // namespace LogPath
