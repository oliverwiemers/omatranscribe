#pragma once

#include <QList>
#include <QString>

struct Segment {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString text;
};

struct Transcript {
    QString language; // short code, empty when unknown
    QList<Segment> segments;
    // Where the model gave up on a passage, so the text may miss words there.
    QList<qint64> gapsMs;
};
