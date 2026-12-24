#pragma once

#include <QList>
#include <QObject>
#include <QStringList>

#include "command.h"

// A browser profile that is signed in to YouTube. An empty one stands for none.
struct Login {
    QString key;     // "firefox", or "brave:Default" when several of one browser are signed in
    QString browser; // "Brave"
    QString profile; // as it is called in the browser
    QString cookies; // where they are, as yt-dlp's --cookies-from-browser takes it

    explicit operator bool() const { return !cookies.isEmpty(); }
    // The browser, with the profile when that alone doesn't tell.
    QString label() const { return key.contains(':') ? browser + " · " + profile : browser; }
};

// The profiles that hold YouTube's login cookies. Only the names of the cookies
// are read, never what is in them.
QList<Login> findLogins();
// The one meant by its key, or by "brave:Name of the profile".
Login loginNamed(const QList<Login> &logins, const QString &name);

// What yt-dlp takes to use the login: nothing for a link to another site, which
// it has no business with.
QStringList loginArguments(const Login &login, const QString &url);
// Why the login was of no use, from what yt-dlp printed; it goes on without it
// and says so in a warning at most. Nothing when all is well.
QString loginProblem(const Login &login, const QString &output);
// Whether a login could have helped with what it failed at.
bool wantsLogin(const QString &url, const QString &output);

// Asks YouTube whether a login still holds, before anything relies on it.
class LoginCheck : public QObject {
    Q_OBJECT

public:
    enum State { None, Checking, Good, Bad };
    Q_ENUM(State)

    explicit LoginCheck(const QString &ytDlp, QObject *parent = nullptr);

    // Leaves the one before it; without a login there is nothing to check.
    void start(const Login &login);
    State state() const { return m_state; }
    QString problem() const { return m_problem; }

signals:
    void changed();

private:
    void run();

    QString m_ytDlp;
    Login m_login;
    State m_state = None;
    bool m_again = false;
    QString m_problem;
    Command m_command;
};
