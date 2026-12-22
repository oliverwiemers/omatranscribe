#pragma once

#include <QVariantMap>

#include "folderpicker.h"

class QDBusPendingCallWatcher;

// The desktop's own folder dialog, through xdg-desktop-portal. Taken from
// Omacut's PortalFilePicker (https://github.com/omacom/omacut, MIT, Copyright
// (c) David Heinemeier Hansson), reduced to choosing a folder.
class PortalFolderPicker : public FolderPicker {
    Q_OBJECT

public:
    explicit PortalFolderPicker(QObject *parent = nullptr);
    ~PortalFolderPicker() override;

    void choose(const QString &current) override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    bool connectToRequestPath(const QString &path);
    void clearPending();
    // Best-effort Close of the pending portal request, if there is one.
    void closePendingRequest();

    QString m_pendingPath;
    // Bumped per request, so a late reply for a replaced request is ignored.
    int m_pendingGeneration = 0;
    QDBusPendingCallWatcher *m_pendingWatcher = nullptr;
};
