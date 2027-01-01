#include "logins.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <sqlite3.h>

#include "collection.h"
#include "ytdlp.h"

namespace {

// Texts outside of a class, translated like the rest.
struct Texts {
    Q_DECLARE_TR_FUNCTIONS(Login)
};

// Runs a query over a browser's cookies and hands on each row; false when the
// file couldn't be read. A browser keeps its database locked while it runs, so
// this reads around the lock: just what is in the file, like yt-dlp, which
// copies it. A write at that very moment can garble it, so it tries again.
bool readCookies(const QString &path, const char *query, const std::function<void(sqlite3_stmt *)> &row) {
    const QByteArray address = "file:" + QUrl::toPercentEncoding(path, "/") + "?mode=ro&immutable=1";
    for (int attempt = 0; attempt < 3; ++attempt) {
        sqlite3 *database = nullptr;
        sqlite3_stmt *statement = nullptr;
        int result = sqlite3_open_v2(address.constData(), &database, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr);
        if (result == SQLITE_OK)
            result = sqlite3_prepare_v2(database, query, -1, &statement, nullptr);
        while (result == SQLITE_OK || result == SQLITE_ROW)
            if (result = sqlite3_step(statement); result == SQLITE_ROW)
                row(statement);
        sqlite3_finalize(statement);
        sqlite3_close(database);
        if (result == SQLITE_DONE)
            return true;
    }
    return false;
}

QString text(sqlite3_stmt *statement, int column) {
    return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(statement, column)));
}

// What yt-dlp takes for being signed in: this one, and one of the others.
bool isLogin(const QSet<QString> &names) {
    return names.contains("LOGIN_INFO")
        && (names.contains("SAPISID") || names.contains("__Secure-1PAPISID") || names.contains("__Secure-3PAPISID"));
}

struct Family {
    const char *key;
    const char *browser;
    QStringList folders; // the first that is there has the profiles
};

void findChromium(const Family &family, QList<Login> *logins) {
#ifdef Q_OS_MACOS
    // There is the one Keychain.
    const QString keyring;
#else
    // yt-dlp only knows the keyrings of the big desktops by itself.
    const QString keyring = qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("KDE") ? "" : "+gnomekeyring";
#endif
    // Its times count microseconds from 1601.
    const QByteArray query = "SELECT name, substr(encrypted_value, 1, 3) FROM cookies"
                             " WHERE host_key IN ('.youtube.com', 'www.youtube.com') AND (expires_utc = 0 OR expires_utc > "
        + QByteArray::number((QDateTime::currentMSecsSinceEpoch() + 11644473600000) * 1000) + ')';
    for (const QString &root : family.folders) {
        const QDir folder(root);
        QFile state(folder.filePath("Local State"));
        QJsonObject profiles;
        if (state.open(QIODevice::ReadOnly))
            profiles = QJsonDocument::fromJson(state.readAll()).object().value("profile").toObject().value("info_cache").toObject();
        for (const QString &name : folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            QString path = folder.filePath(name + "/Cookies");
            if (!QFile::exists(path))
                path = folder.filePath(name + "/Network/Cookies");
            if (!QFile::exists(path))
                continue;
            QSet<QString> names;
            bool locked = false; // with a key from the keyring rather than a known one
            readCookies(path, query, [&](sqlite3_stmt *row) {
                names << text(row, 0);
                locked = locked || text(row, 1) == "v11";
            });
            if (!isLogin(names))
                continue;
            const QString given = profiles.value(name).toObject().value("name").toString().simplified();
            // To yt-dlp every Brave is one.
            *logins << Login{QString(family.key) + ':' + name, family.browser, given.isEmpty() ? name : given,
                             QString(family.key).section('-', 0, 0) + (locked ? keyring : "") + ':' + folder.filePath(name)};
        }
    }
}

void findFirefox(const Family &family, QList<Login> *logins) {
    for (const QString &root : family.folders) {
        const QDir folder(root);
        for (const QString &name : folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString path = folder.filePath(name + "/cookies.sqlite");
            if (!QFile::exists(path))
                continue;
            // Newer ones count milliseconds, and older ones seconds.
            qint64 now = QDateTime::currentSecsSinceEpoch();
            readCookies(path, "PRAGMA user_version", [&now](sqlite3_stmt *row) {
                if (sqlite3_column_int(row, 0) >= 16)
                    now *= 1000;
            });
            // Containers are apart from the rest of the profile, and so is what
            // a site keeps while it is embedded in others.
            QSet<QString> plain, contained;
            readCookies(path,
                        "SELECT name, instr(originAttributes, 'userContextId=') FROM moz_cookies"
                        " WHERE host IN ('.youtube.com', 'www.youtube.com') AND NOT instr(originAttributes, 'partitionKey=')"
                        " AND expiry > " + QByteArray::number(now),
                        [&](sqlite3_stmt *row) { (sqlite3_column_int(row, 1) ? contained : plain) << text(row, 0); });
            if (!isLogin(plain) && !isLogin(contained))
                continue;
            // Named like "x1y2z3.default-release".
            *logins << Login{QString(family.key) + ':' + name, family.browser, name.section('.', 1).isEmpty() ? name : name.section('.', 1),
                             "firefox:" + folder.filePath(name) + (isLogin(plain) ? "::none" : "")};
        }
    }
}

} // namespace

QList<Login> findLogins() {
#ifdef Q_OS_MACOS
    // By HOME, which Qt's standard folders don't go by on a Mac.
    const QString support = QDir::homePath() + "/Library/Application Support/";
    const QList<Family> chromium{{"brave", "Brave", {support + "BraveSoftware/Brave-Browser"}},
                                 {"brave-origin", "Brave Origin", {support + "BraveSoftware/Brave-Origin"}},
                                 {"chrome", "Chrome", {support + "Google/Chrome"}},
                                 {"chromium", "Chromium", {support + "Chromium"}},
                                 {"edge", "Edge", {support + "Microsoft Edge"}},
                                 {"vivaldi", "Vivaldi", {support + "Vivaldi"}}};
    const QList<Family> firefox{{"firefox", "Firefox", {support + "Firefox/Profiles"}},
                                {"librewolf", "LibreWolf", {support + "librewolf/Profiles"}},
                                {"zen", "Zen", {support + "zen/Profiles"}}};
#else
    const QString config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + '/', home = QDir::homePath() + '/';
    const QList<Family> chromium{{"brave", "Brave", {config + "BraveSoftware/Brave-Browser"}},
                                 {"brave-origin", "Brave Origin", {config + "BraveSoftware/Brave-Origin"}},
                                 {"chrome", "Chrome", {config + "google-chrome"}},
                                 {"chromium", "Chromium", {config + "chromium"}},
                                 {"edge", "Edge", {config + "microsoft-edge"}},
                                 {"vivaldi", "Vivaldi", {config + "vivaldi"}}};
    const QList<Family> firefox{{"firefox", "Firefox",
                                 {config + "mozilla/firefox", home + ".mozilla/firefox", home + ".var/app/org.mozilla.firefox/config/mozilla/firefox",
                                  home + ".var/app/org.mozilla.firefox/.mozilla/firefox"}},
                                {"librewolf", "LibreWolf", {config + "librewolf/librewolf", home + ".librewolf"}},
                                {"zen", "Zen", {config + "zen", home + ".zen"}}};
#endif
    QList<Login> logins;
    for (const Family &family : chromium)
        findChromium(family, &logins);
    for (const Family &family : firefox)
        findFirefox(family, &logins);
    std::stable_sort(logins.begin(), logins.end(), [](const Login &a, const Login &b) { return a.browser < b.browser; });
    // The browser alone is enough when it has just one.
    for (Login &login : logins)
        if (std::count_if(logins.begin(), logins.end(), [&](const Login &each) { return each.browser == login.browser; }) == 1)
            login.key = login.key.section(':', 0, 0);
    return logins;
}

Login loginNamed(const QList<Login> &logins, const QString &name) {
    for (const Login &login : logins)
        if (login.key.compare(name, Qt::CaseInsensitive) == 0
            || (login.key.section(':', 0, 0) + ':' + login.profile).compare(name, Qt::CaseInsensitive) == 0)
            return login;
    return {};
}

QStringList loginArguments(const Login &login, const QString &url) {
    return login && isYouTube(url) ? QStringList{"--cookies-from-browser", login.cookies} : QStringList();
}

QString loginProblem(const Login &login, const QString &output) {
    static const QRegularExpression unreadable("cannot decrypt v1\\d cookies|failed to read from keyring|kwallet-query"
                                               "|could not find \\S+ cookies database|failed to load cookies");
    if (!login)
        return {};
    if (output.contains("secretstorage not available"))
        return Texts::tr("Reading the login from %1 takes one more package. Install it in a terminal: omarchy pkg add python-secretstorage").arg(login.browser);
    if (output.contains("cookies are no longer valid"))
        return Texts::tr("YouTube no longer accepts the login from %1. Open YouTube there once, then try again.").arg(login.browser);
    if (unreadable.match(output).hasMatch())
        return Texts::tr("The login from %1 couldn't be read.").arg(login.browser);
    return {};
}

bool wantsLogin(const QString &url, const QString &output) {
    static const QRegularExpression signs("Sign in|Login details|members-only|Private video|playlist does not exist");
    if (!isYouTube(url))
        return false;
    // "Watch later", the liked videos and the feeds are always someone's own.
    const QUrl link(url);
    const QString list = QUrlQuery(link).queryItemValue("list");
    return list == "WL" || list == "LL" || link.path().startsWith("/feed/") || signs.match(ytDlpError(output)).hasMatch();
}

LoginCheck::LoginCheck(const QString &ytDlp, QObject *parent) : QObject(parent), m_ytDlp(ytDlp) {}

void LoginCheck::start(const Login &login) {
    m_login = login;
    m_problem.clear();
    m_state = login ? Checking : None;
    emit changed();
    m_again = m_command.running();
    if (m_again)
        m_command.stop();
    else
        run();
}

void LoginCheck::run() {
    if (m_state != Checking)
        return;
    // The liked videos can't be opened without a login, so this fails without
    // one that holds. It asks for none of them.
    const QStringList arguments = ytDlpBasics()
        + QStringList{"--extractor-retries", "0", "--flat-playlist", "--playlist-items", "0", "-J", "--cookies-from-browser",
                      m_login.cookies, ":ytfav"};
    m_command.start(m_ytDlp, arguments, [this](bool ok, const QByteArray &, const QString &errors) {
        if (std::exchange(m_again, false))
            return run();
        m_state = ok ? Good : Bad;
        if (!ok)
            m_problem = loginProblem(m_login, errors);
        if (!ok && m_problem.isEmpty())
            m_problem = tr("The login from %1 couldn't be checked: %2").arg(m_login.browser, ytDlpError(errors));
        emit changed();
    });
}
