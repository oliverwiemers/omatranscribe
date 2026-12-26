#include "knownlists.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

// YouTube leaves some out now and then and doesn't say so. A week is how long that can last.
constexpr int kVersion = 1, kDays = 7;

} // namespace

KnownLists::KnownLists(const QString &folder)
    : m_folder(folder.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/omatranscribe/lists" : folder) {}

QString KnownLists::path(const QString &url) const {
    const QString channel = channelOf(url);
    if (channel.isEmpty())
        return {};
    // "@Name" is the same in any case, an id isn't.
    const QByteArray name = (channel.startsWith("/@") ? channel.toLower() : channel).toUtf8();
    return m_folder + '/' + QString::fromLatin1(QCryptographicHash::hash(name, QCryptographicHash::Sha256).toHex().left(16)) + ".json";
}

bool KnownLists::read(const QString &url, Collection *collection, QDateTime *whole) const {
    QFile file(path(url));
    if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    *whole = QDateTime::fromString(root.value("whole").toString(), Qt::ISODate);
    const qint64 days = whole->daysTo(QDateTime::currentDateTime());
    return root.value("version").toInt() == kVersion && whole->isValid() && days >= 0 && days < kDays
        && fromJson(root.value("list").toObject(), collection) && !collection->videos.isEmpty();
}

void KnownLists::write(const QString &url, const Collection &collection, const QDateTime &whole) const {
    // It says what someone watches, so it is for their eyes only.
    if (path(url).isEmpty() || !QDir().mkpath(m_folder) || !QFile::setPermissions(m_folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return;
    QSaveFile file(path(url));
    const QByteArray bytes = QJsonDocument(QJsonObject{{"version", kVersion}, {"whole", whole.toString(Qt::ISODate)}, {"list", toJson(collection)}})
                                 .toJson(QJsonDocument::Compact);
    if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size())
        file.commit();
}
