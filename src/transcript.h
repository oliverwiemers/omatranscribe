#pragma once

#include <QList>
#include <QString>

struct Word {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString text; // with the space that follows it, if one does
};

struct Segment {
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString text;
    int speaker = 0; // from 1, or 0 when nobody asked or there is only one
    QList<Word> words; // empty when the model times only whole segments
};

struct Transcript {
    QString language; // short code, empty when unknown
    QList<Segment> segments;
    // Where the model gave up on a passage, so the text may miss words there.
    QList<qint64> gapsMs;
};

// A stretch in which one voice is heard. Those of different voices may overlap.
struct SpeakerTurn {
    qint64 startMs = 0;
    qint64 endMs = 0;
    int speaker = 0; // from 1
};

bool endsSentence(const QString &text);

// The segment's words with their times. A model that times only the segment
// gets them estimated from their length.
QList<Word> wordsOf(const Segment &segment);

// Words as one segment per sentence. A long pause ends one too.
QList<Segment> sentences(const QList<Word> &words);

// The same text, cut where the speaker changes, with the speakers numbered in
// the order they first talk. Unchanged when only one voice is heard.
Transcript withSpeakers(const Transcript &transcript, const QList<SpeakerTurn> &turns);

// What tells a speaker from the others: how long they talk and something they say.
struct SpeakerSummary {
    qint64 talkMs = 0;
    QString sample;
};
QList<SpeakerSummary> summarizeSpeakers(const Transcript &transcript);
