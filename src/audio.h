#pragma once

#include <QList>
#include <vector>

// The sample rate the speech models take, mono.
constexpr int kSampleRate = 16000;

// Where to cut audio into pieces of about pieceSeconds: each cut is at the
// quietest moment near the end of its piece, so none lands inside a word. The
// result starts with 0 and ends with the number of samples.
QList<qsizetype> quietCuts(const std::vector<qint16> &pcm, int pieceSeconds);
