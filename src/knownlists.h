#pragma once

#include <QDateTime>

#include "collection.h"

// The videos of channels as they were last read, because a big one takes more
// than a minute, and a look at what is new only a moment. It is in the cache:
// what isn't there is read again.
class KnownLists {
public:
    explicit KnownLists(const QString &folder = {});

    // False when the channel isn't known, or was last read as a whole so long
    // ago that it is time to do that again: what was deleted or changed further
    // down shows only then.
    bool read(const QString &url, Collection *collection, QDateTime *whole) const;
    void write(const QString &url, const Collection &collection, const QDateTime &whole) const;

private:
    QString path(const QString &url) const;
    QString m_folder;
};
