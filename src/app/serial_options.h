// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

#pragma once

#include <QObject>
#include <QObject>
#include <QVariantList>

// Stateless source of the option lists SerialSettingsPanel populates its
// dropdowns from. Keeping the QSerialPort enum values behind these
// Q_INVOKABLE methods (rather than hardcoding the ints in the panel) means
// the enum's actual integer values are an implementation detail no caller
// needs to know.
//
// Labels are translated (tr()), so callers must re-call these after
// AppController.currentLanguage changes to pick up the new text -- see
// SerialSettingsPanel's rebuildOptionCombos() slot.
class SerialOptions : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // Each entry is {label, value}.
    Q_INVOKABLE QVariantList dataBitsOptions() const;
    Q_INVOKABLE QVariantList parityOptions() const;
    Q_INVOKABLE QVariantList stopBitsOptions() const;
    Q_INVOKABLE QVariantList flowControlOptions() const;
    Q_INVOKABLE QVariantList baudRateOptions() const;
};
