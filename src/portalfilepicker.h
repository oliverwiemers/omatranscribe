#pragma once

#include <QVariantMap>

#include "filepicker.h"

class QDBusPendingCallWatcher;

// The desktop's own file dialog, through xdg-desktop-portal. Taken from Omacut's
// PortalFilePicker (https://github.com/omacom/omacut, MIT, Copyright (c) David
// Heinemeier Hansson), for a folder to save to and files to read.
class PortalFilePicker : public FilePicker {
    Q_OBJECT

public:
    explicit PortalFilePicker(QObject *parent = nullptr);
    ~PortalFilePicker() override;

    void chooseFolder(const QString &current) override;
    void chooseFiles() override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    void request(const QString &title, QVariantMap options);
    bool connectToRequestPath(const QString &path);
    void clearPending();
    // Best-effort Close of the pending portal request, if there is one.
    void closePendingRequest();

    QString m_pendingPath;
    bool m_forFolder = false;
    // Bumped per request, so a late reply for a replaced request is ignored.
    int m_pendingGeneration = 0;
    QDBusPendingCallWatcher *m_pendingWatcher = nullptr;
};
