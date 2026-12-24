#pragma once

#include <QStringList>

#include "transcript.h"
#include "videoinfo.h"

enum class TranscriptFormat { Markdown = 1, Text = 2, Subtitles = 4 };
Q_DECLARE_FLAGS(TranscriptFormats, TranscriptFormat)
Q_DECLARE_OPERATORS_FOR_FLAGS(TranscriptFormats)

inline const QList<TranscriptFormat> kTranscriptFormats{TranscriptFormat::Markdown, TranscriptFormat::Text,
                                                        TranscriptFormat::Subtitles};

// "md", "txt" or "srt".
QString fileEnding(TranscriptFormat format);

struct TranscriptStyle {
    QString model;
    QStringList speakers;   // their names, the first speaker's first
    bool timestamps = true; // subtitles have them regardless
};

// "01:02:03", as the transcripts write times.
QString timestamp(qint64 ms);

// The transcript as a file for people and language models alike.
//
// Markdown says what the video is in YAML front matter, has its chapters as
// headings, and gives each turn and each paragraph one timestamp, which costs
// far fewer tokens than one a line. Text is the same without the front matter
// and the markup. Subtitles are SubRip.
QString render(TranscriptFormat format, const VideoInfo &video, const Transcript &transcript, const TranscriptStyle &style);

// A string as YAML and JSON both write it.
QString quoted(const QString &text);
