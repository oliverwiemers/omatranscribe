#pragma once

#include <QList>
#include <QString>

struct Language {
    QString code; // as the speech models take it
    QString name; // in the language itself
};

// Those the speech model knows, by name, after the user's own and English.
QList<Language> languagesOf(const QString &model, const QString &own);
