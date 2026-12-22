#pragma once

#include <QObject>

// Asks for a folder. Abstract so the tests can answer in the user's place.
class FolderPicker : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void choose(const QString &current) = 0;

signals:
    void chosen(const QString &folder);
    void failed(const QString &message);
};
