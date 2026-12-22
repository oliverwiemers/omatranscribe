#include "audio.h"

#include <limits>

QList<qsizetype> quietCuts(const std::vector<qint16> &pcm, int pieceSeconds) {
    constexpr qsizetype window = kSampleRate / 5, step = kSampleRate / 20;
    const qsizetype size = qsizetype(pcm.size());
    const qsizetype piece = qsizetype(pieceSeconds) * kSampleRate;
    const qsizetype search = piece / 9;

    QList<qsizetype> cuts{0};
    // A short rest joins the last piece: a model hears a few lone seconds badly.
    while (size - cuts.last() > piece + piece / 6) {
        const qsizetype end = cuts.last() + piece;
        qsizetype best = end;
        double quietest = std::numeric_limits<double>::max();
        for (qsizetype start = end - search; start + window <= end; start += step) {
            double energy = 0;
            for (qsizetype i = start; i < start + window; ++i)
                energy += double(pcm[i]) * pcm[i];
            if (energy < quietest) {
                quietest = energy;
                best = start + window / 2;
            }
        }
        cuts << best;
    }
    cuts << size;
    return cuts;
}
