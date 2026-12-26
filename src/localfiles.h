#pragma once

#include <QStringList>
#include <atomic>

#include "videoinfo.h"

// The user's own files. They are read, and never changed, moved or deleted.
// Wherever there is a link, there can be the absolute path of one instead.

// The path in what was typed, pasted or dropped, or nothing when it isn't one.
// Whether there is anything at it is another matter.
QString localPath(const QString &text);
inline bool isLocal(const QString &url) { return !localPath(url).isEmpty(); }

// What an argument on the command line names: a path, also one from the current
// folder, or else a link. Nothing when it is neither.
QString sourceIn(const QString &argument);

// With the home folder as "~", for showing.
QString shortPath(const QString &path);

// An id that goes by what is in the file, so that it is known again under
// another name and in another place. Empty when it can't be read.
QString contentId(const QString &path);
// One for a folder, which goes by where it is.
QString folderId(const QString &path);

// Whether its name is that of a sound or video file.
bool looksLikeMedia(const QString &path);

QStringList ffprobeArguments(const QString &path);
// What ffprobe says about the file. Its title is the name it has.
Probe readFileProbe(const QByteArray &json, const QString &path);
// The same without ffprobe, which takes far longer to start than to look. For
// any thread; gives up soon once cancelled is set. A file that only leads to
// others, as a playlist does, is not followed and can't be read.
Probe readFile(const QString &path, const std::atomic<bool> &cancelled);
// Whether the libraries for that are there. Loads them, which takes a moment.
bool canReadFiles();
