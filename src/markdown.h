#pragma once

#include "transcript.h"
#include "videoinfo.h"

// "01:02:03", as the transcripts write times.
QString timestamp(qint64 ms);

// The transcript as Markdown for people and language models alike: what the
// video is as YAML front matter, its chapters as headings, and paragraphs that
// each start with one timestamp, which costs far fewer tokens than one a line.
QString renderMarkdown(const VideoInfo &video, const Transcript &transcript, const QString &model);
