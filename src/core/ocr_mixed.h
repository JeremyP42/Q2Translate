#pragma once

#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>

QJsonObject mergeMixedLanguageResults(
    const QList<QPair<QString, QJsonObject>>& results);
