#pragma once

#include <QCoreApplication>
#include <QFile>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <sys/types.h>
#include <thread>
#include <vector>

// The sound of a recording as the speech models take it, read from beginning to
// end while they work: ten hours of it would be more than a gigabyte.
//
// ffmpeg writes it into a pipe. A thread empties that a few minutes ahead of
// the reader, since ffmpeg would stand still during every piece the model works
// on, and then waits for the reader in turn.
//
// One thread at a time uses it; only stop() and fraction() may come from others.
class Sound {
    Q_DECLARE_TR_FUNCTIONS(Sound)

public:
    // durationMs is what the recording says of itself, which may be wrong, or 0.
    // Only fraction() goes by it.
    Sound(const QString &ffmpeg, const QString &media, qint64 durationMs);
    ~Sound();
    Sound(const Sound &) = delete;
    Sound &operator=(const Sound &) = delete;

    // Goes to the beginning, also when it was read before, and waits for the
    // first samples. A short recording is still there from the first time.
    void open();
    // Appends the next count samples; fewer only at the end, after an error or
    // once stopped.
    void read(std::vector<qint16> *to, size_t count);
    // Why it isn't all there. Empty until that is known, so to be sure read to
    // the end first.
    QString error() const;
    // How much of it the first samples are, 0 to 1, or -1 when nothing tells.
    double fraction(qsizetype samples) const;
    // Ends all reading for good, without waiting for it.
    void stop();
    // Ends ffmpeg and waits until it is gone.
    void close();

private:
    QString launch(int *out, int *errors);
    void load(int out, int errors);
    // Waits until there is room for them, or nobody wants them.
    void queue(std::vector<qint16> samples, bool last);
    QString fileProblem(bool complained);
    double guessedTotal() const;
    // How much of the file ffmpeg has read, or 0.
    qint64 bytesTaken() const;
    bool halted() const { return m_stopped || m_closing; }

    const QString m_ffmpeg, m_media;
    const qint64 m_durationMs;
    // Held open, so it is still there for the second time if it is moved.
    QFile m_file;
    qint64 m_fileSize = 0;

    std::thread m_loader;
    mutable std::mutex m_mutex; // for all below
    std::condition_variable m_moved;
    std::deque<std::vector<qint16>> m_blocks;
    size_t m_block = 0, m_offset = 0; // where the reader is
    qsizetype m_loaded = 0;           // samples that came from ffmpeg
    qsizetype m_total = -1;           // samples there are, once it was read
    pid_t m_pid = 0;
    bool m_allLoaded = false; // ffmpeg may still be on its way out
    bool m_ended = false, m_closing = false, m_stopped = false;
    QString m_error;
};
