#include "ytdlp.h"

#include <QRegularExpression>

const QStringList &ytDlpBasics() {
    // The user's own yt-dlp configuration could rename or convert what the app
    // expects to find, so it is left out, and with it any runtime it names:
    // YouTube needs one of these to be read at all.
    static const QStringList basics{"--ignore-config", "--js-runtimes", "deno", "--js-runtimes", "node",
                                    "--js-runtimes",   "quickjs",       "--no-playlist",
                                    // It tries again when the network fails, but at once, and is through with
                                    // that before a dropout of a second is over. Waiting less for each answer
                                    // makes up for the pauses where there is no network at all.
                                    "--socket-timeout", "10", "--retry-sleep", "extractor:exp=1:10"};
    return basics;
}

bool ytDlpMissesAPiece(const QString &output) {
    static const QRegularExpression sign("^ERROR: fragment \\d+ not found", QRegularExpression::MultilineOption);
    return sign.match(output).hasMatch();
}

QString ytDlpError(const QString &output) {
    // It ends some with advice for its own command line.
    static const QRegularExpression prefix("^ERROR: \\s*(?:\\[[^\\]]+\\]\\s*)?(?:Got error: )?(?:[\\w-]+: )?"),
        advice("\\s*Use --cookies.*$");
    QString reason;
    for (const QString &line : output.split('\n', Qt::SkipEmptyParts))
        // That a piece is missing comes last, and why it is before that.
        if (line.startsWith("ERROR: ") && (reason.isEmpty() || !ytDlpMissesAPiece(line)))
            reason = line.trimmed().remove(prefix).remove(advice);
    return reason.isEmpty() ? output.trimmed().section('\n', -1) : reason;
}

bool ytDlpIsOffline(const QString &output) {
    static const QRegularExpression signs("Failed to resolve|name resolution|Network is unreachable|No route to host"
                                          "|Connection refused|Connection reset|timed out",
                                          QRegularExpression::CaseInsensitiveOption);
    return signs.match(ytDlpError(output)).hasMatch();
}

bool ytDlpIsStuck(const QString &output) {
    static const QRegularExpression signs("not a bot|rate-limited|try again later|HTTP Error 429|Failed to resolve|name resolution"
                                          "|Network is unreachable|No route to host|Connection refused|No space left on device",
                                          QRegularExpression::CaseInsensitiveOption);
    return signs.match(ytDlpError(output)).hasMatch();
}
