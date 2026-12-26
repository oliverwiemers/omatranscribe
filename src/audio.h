#pragma once

#include <QtTypes>
#include <vector>

// The sample rate the speech models take, mono.
constexpr int kSampleRate = 16000;

// The most samples a piece of about pieceSeconds has. A short rest joins the
// last piece: a model hears a few lone seconds badly.
constexpr qsizetype longestPiece(int pieceSeconds) {
    const qsizetype piece = qsizetype(pieceSeconds) * kSampleRate;
    return piece + piece / 6;
}

// How many of these samples the next piece takes: all, or up to the quietest
// moment near its end, so no cut lands inside a word. ahead is all that is left
// of the audio, or more than the longest piece.
qsizetype nextPiece(const std::vector<qint16> &ahead, int pieceSeconds);
