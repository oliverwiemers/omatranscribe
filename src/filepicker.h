#pragma once

#include <QObject>
#include <QStringList>

// Asks for a folder or for files. Abstract so the tests can answer in the
// user's place.
class FilePicker : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void chooseFolder(const QString &current) = 0;
    // Sound and video, one or more.
    virtual void chooseFiles() = 0;

signals:
    void folderChosen(const QString &folder);
    void filesChosen(const QStringList &files);
    void failed(const QString &message);
};
