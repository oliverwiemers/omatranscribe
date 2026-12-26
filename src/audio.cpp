#include "audio.h"

#include <limits>

qsizetype nextPiece(const std::vector<qint16> &ahead, int pieceSeconds) {
    constexpr qsizetype window = kSampleRate / 5, step = kSampleRate / 20;
    if (qsizetype(ahead.size()) <= longestPiece(pieceSeconds))
        return qsizetype(ahead.size());

    const qsizetype end = qsizetype(pieceSeconds) * kSampleRate;
    qsizetype best = end;
    double quietest = std::numeric_limits<double>::max();
    for (qsizetype start = end - end / 9; start + window <= end; start += step) {
        double energy = 0;
        for (qsizetype i = start; i < start + window; ++i)
            energy += double(ahead[i]) * ahead[i];
        if (energy < quietest) {
            quietest = energy;
            best = start + window / 2;
        }
    }
    return best;
}
