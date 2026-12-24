#include "portalfilepicker.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QRandomGenerator>
#include <QUrl>

namespace {

const QString kService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kRequest = QStringLiteral("org.freedesktop.portal.Request");

// What the dialog offers, as the portal's "a(sa(us))": by names it takes 0 and a
// pattern, by kinds 1 and a MIME type.
struct FilterRule {
    uint type;
    QString pattern;
};
using FilterRules = QList<FilterRule>;
struct FileFilter {
    QString name;
    FilterRules rules;
};
using FileFilters = QList<FileFilter>;

QDBusArgument &operator<<(QDBusArgument &argument, const FilterRule &rule) {
    argument.beginStructure();
    argument << rule.type << rule.pattern;
    argument.endStructure();
    return argument;
}
const QDBusArgument &operator>>(const QDBusArgument &argument, FilterRule &rule) {
    argument.beginStructure();
    argument >> rule.type >> rule.pattern;
    argument.endStructure();
    return argument;
}
QDBusArgument &operator<<(QDBusArgument &argument, const FileFilter &filter) {
    argument.beginStructure();
    argument << filter.name << filter.rules;
    argument.endStructure();
    return argument;
}
const QDBusArgument &operator>>(const QDBusArgument &argument, FileFilter &filter) {
    argument.beginStructure();
    argument >> filter.name >> filter.rules;
    argument.endStructure();
    return argument;
}

QByteArray portalPathBytes(const QString &path) {
    QByteArray bytes = path.toUtf8();
    bytes.append('\0');
    return bytes;
}

} // namespace

PortalFilePicker::PortalFilePicker(QObject *parent) : FilePicker(parent) {
    qDBusRegisterMetaType<FilterRule>();
    qDBusRegisterMetaType<FilterRules>();
    qDBusRegisterMetaType<FileFilter>();
    qDBusRegisterMetaType<FileFilters>();
}

PortalFilePicker::~PortalFilePicker() { closePendingRequest(); }

void PortalFilePicker::chooseFolder(const QString &current) {
    m_forFolder = true;
    request(tr("Save to"), {{QStringLiteral("directory"), true},
                            {QStringLiteral("current_folder"), portalPathBytes(QDir(current).exists() ? current : QDir::homePath())}});
}

void PortalFilePicker::chooseFiles() {
    m_forFolder = false;
    const FileFilter media{tr("Audio and video"), {{1, QStringLiteral("audio/*")}, {1, QStringLiteral("video/*")}}};
    const FileFilter all{tr("All files"), {{0, QStringLiteral("*")}}};
    // Where it opens is up to the desktop, which knows where it was last.
    request(tr("Choose files"), {{QStringLiteral("multiple"), true},
                                 {QStringLiteral("filters"), QVariant::fromValue(FileFilters{media, all})},
                                 {QStringLiteral("current_filter"), QVariant::fromValue(media)}});
}

void PortalFilePicker::request(const QString &title, QVariantMap options) {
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

    options.insert(QStringLiteral("handle_token"), token);
    options.insert(QStringLiteral("accept_label"), tr("Choose"));
    options.insert(QStringLiteral("modal"), true);

    const int generation = ++m_pendingGeneration;
    auto *watcher = new QDBusPendingCallWatcher(
        portal.asyncCall(QStringLiteral("OpenFile"), QString(), title, options), this);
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

bool PortalFilePicker::connectToRequestPath(const QString &path) {
    m_pendingPath = path;
    return QDBusConnection::sessionBus().connect(kService, m_pendingPath, kRequest, QStringLiteral("Response"), this,
                                                 SLOT(handleResponse(uint,QVariantMap)));
}

void PortalFilePicker::closePendingRequest() {
    if (m_pendingPath.isEmpty())
        return;
    // Send directly rather than through QDBusInterface, whose constructor
    // blocks on synchronous Introspect and could stall shutdown if the portal hung.
    QDBusConnection::sessionBus().send(
        QDBusMessage::createMethodCall(kService, m_pendingPath, kRequest, QStringLiteral("Close")));
}

void PortalFilePicker::handleResponse(uint response, const QVariantMap &results) {
    clearPending();
    const QStringList uris = results.value(QStringLiteral("uris")).toStringList();
    if (response != 0 || uris.isEmpty())
        return;
    QStringList paths;
    for (const QString &uri : uris)
        paths << QUrl(uri).toLocalFile();
    if (m_forFolder)
        emit folderChosen(paths.first());
    else
        emit filesChosen(paths);
}

void PortalFilePicker::clearPending() {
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
