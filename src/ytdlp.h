#pragma once

#include <QStringList>

// What every call of yt-dlp starts with.
const QStringList &ytDlpBasics();

// The reason in what it printed, without its own prefixes.
QString ytDlpError(const QString &output);

// Whether it stopped because a video that comes in pieces lacks one of them.
bool ytDlpMissesAPiece(const QString &output);

// Whether it stopped because nobody answered, or no longer, which may be over in a while.
bool ytDlpIsOffline(const QString &output);

// Whether it stopped at something that would stop it at any other video too,
// like a network that is gone or a site that has had enough.
bool ytDlpIsStuck(const QString &output);
