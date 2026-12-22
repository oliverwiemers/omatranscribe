#include "portalfolderpicker.h"

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QRandomGenerator>
#include <QUrl>

namespace {

const QString kService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kRequest = QStringLiteral("org.freedesktop.portal.Request");

QByteArray portalPathBytes(const QString &path) {
    QByteArray bytes = path.toUtf8();
    bytes.append('\0');
    return bytes;
}

} // namespace

PortalFolderPicker::PortalFolderPicker(QObject *parent) : FolderPicker(parent) {}

PortalFolderPicker::~PortalFolderPicker() { closePendingRequest(); }

void PortalFolderPicker::choose(const QString &current) {
    // A request whose Response never arrives (the portal crashed or was
    // killed with the dialog up) must not wedge every later dialog behind
    // it: close the stuck one best-effort and replace it.
    if (!m_pendingPath.isEmpty()) {
        closePendingRequest();
        clearPending();
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    QDBusInterface portal(kService, QStringLiteral("/org/freedesktop/portal/desktop"),
                          QStringLiteral("org.freedesktop.portal.FileChooser"), bus);
    if (!portal.isValid()) {
        emit failed(tr("The desktop's file dialog isn't available."));
        return;
    }

    // Subscribe to the Response signal at the request path the portal will
    // derive from our handle_token *before* making the call, so a response
    // can't slip past while our match rule is still being installed.
    const QString token = QStringLiteral("omatranscribe_%1").arg(QRandomGenerator::global()->generate());
    QString sender = bus.baseService().mid(1);
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    if (!connectToRequestPath(QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token))) {
        clearPending();
        emit failed(tr("The desktop's file dialog isn't available."));
        return;
    }

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), token);
    options.insert(QStringLiteral("accept_label"), tr("Choose"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("directory"), true);
    options.insert(QStringLiteral("current_folder"),
                   portalPathBytes(QDir(current).exists() ? current : QDir::homePath()));

    const int generation = ++m_pendingGeneration;
    auto *watcher = new QDBusPendingCallWatcher(
        portal.asyncCall(QStringLiteral("OpenFile"), QString(), tr("Save to"), options), this);
    m_pendingWatcher = watcher;
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation] {
        QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        watcher->deleteLater();
        if (m_pendingWatcher == watcher)
            m_pendingWatcher = nullptr;

        // Superseded by a newer request, or a response may already have
        // been handled while the reply was in flight.
        if (generation != m_pendingGeneration || m_pendingPath.isEmpty())
            return;

        if (reply.isError()) {
            clearPending();
            emit failed(reply.error().message());
            return;
        }

        // Old portal versions can hand back a different request path than the
        // handle_token predicts; move our subscription over if so.
        const QString actualPath = reply.value().path();
        if (actualPath != m_pendingPath) {
            QDBusConnection::sessionBus().disconnect(kService, m_pendingPath, kRequest, QStringLiteral("Response"), this,
                                                     SLOT(handleResponse(uint,QVariantMap)));
            if (!connectToRequestPath(actualPath)) {
                clearPending();
                emit failed(tr("The desktop's file dialog isn't available."));
            }
        }
    });
}

bool PortalFolderPicker::connectToRequestPath(const QString &path) {
    m_pendingPath = path;
    return QDBusConnection::sessionBus().connect(kService, m_pendingPath, kRequest, QStringLiteral("Response"), this,
                                                 SLOT(handleResponse(uint,QVariantMap)));
}

void PortalFolderPicker::closePendingRequest() {
    if (m_pendingPath.isEmpty())
        return;
    // Send directly rather than through QDBusInterface, whose constructor
    // blocks on synchronous Introspect and could stall shutdown if the portal hung.
    QDBusConnection::sessionBus().send(
        QDBusMessage::createMethodCall(kService, m_pendingPath, kRequest, QStringLiteral("Close")));
}

void PortalFolderPicker::handleResponse(uint response, const QVariantMap &results) {
    clearPending();
    const QStringList uris = results.value(QStringLiteral("uris")).toStringList();
    if (response == 0 && !uris.isEmpty())
        emit chosen(QUrl(uris.first()).toLocalFile());
}

void PortalFolderPicker::clearPending() {
    // A caller that never gets its reply must not outlive the request it
    // belonged to (repeated stuck requests would otherwise pile them up).
    if (m_pendingWatcher) {
        m_pendingWatcher->deleteLater();
        m_pendingWatcher = nullptr;
    }
    if (!m_pendingPath.isEmpty())
        QDBusConnection::sessionBus().disconnect(kService, m_pendingPath, kRequest, QStringLiteral("Response"), this,
                                                 SLOT(handleResponse(uint,QVariantMap)));
    m_pendingPath.clear();
}
