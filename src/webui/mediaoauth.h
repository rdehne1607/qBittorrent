// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <functional>
#include <QByteArray>
#include <QString>

class QObject;

namespace MediaOAuth
{
    QString loginUrl(QString &cookie);
    void login(QObject *owner, const QString &cookie, const QByteArray &state, const QByteArray &code, std::function<void(bool)> done);
    void authorize(QObject *owner, const QString &token, std::function<void(bool)> done);
}
