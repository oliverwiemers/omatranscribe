#pragma once

#include <QElapsedTimer>
#include <QTimer>

#include "collection.h"
#include "job.h"
#include "savedfiles.h"

// Several videos, one after the other: skips what is already there, carries on
// past one that fails, and leaves an index.md. Run again, it goes on where it
// stopped, because what is there is skipped.
class Queue : public QObject {
    Q_OBJECT

public:
    enum State { Idle, Working, Pausing, Done, Failed, Cancelled };

    // The jobs do the work. With a second one, the next video is loaded while
    // the one before it is transcribed.
    explicit Queue(Job *job, Job *second = nullptr, QObject *parent = nullptr);
    // The one at the current video, and at the end the one that had the last.
    Job *job() const { return m_job; }

    // The videos at these places in the collection. They go into a folder of
    // their own inside the options' one if the collection has an id. That is
    // read to see what is there already, unless it just was.
    void start(const JobOptions &options, const Collection &collection, const QList<int> &places,
               const std::shared_ptr<const SavedFiles> &justRead = {});
    void cancel();
    // Forgets the last run.
    void reset();

    State state() const { return m_state; }
    bool running() const { return m_state == Working || m_state == Pausing; }
    // It pauses because the network is gone, not to be polite.
    bool isOffline() const { return m_state == Pausing && m_offline.isValid(); }
    const Collection &collection() const { return m_collection; }
    QString folder() const { return m_folder; }
    // The index of all transcripts in the folder; empty when there is none.
    QString indexPath() const { return m_indexPath; }

    int count() const { return int(m_places.size()); }
    int position() const { return m_position; } // of the current one, from 0
    int place() const { return m_places.value(m_position, -1); }
    int saved() const { return m_saved; }
    int skipped() const { return m_skipped; }
    int failed() const { return m_failed; }
    // How long the rest takes, going by the videos so far; -1 before the first.
    qint64 leftMs() const;
    // Why it ended early.
    QString failure() const { return m_failure; }

    // YouTube turns away who asks too fast: it allows about 300 videos an hour
    // to someone not signed in. A few in a row don't matter. An account may ask
    // for more, but it can also be suspended, so with one it never hurries.
    struct Pace {
        int free;
        int spacingMs; // between the starts of two after that
    };
    void setPace(const Pace &anyone, const Pace &account) {
        m_anyonesPace = anyone;
        m_accountsPace = account;
    }
    // Once a video was saved, a network that goes away is waited for: how long
    // between two tries, and for how long in all.
    void setPatience(int pauseMs, int mostMs) {
        m_offlinePauseMs = pauseMs;
        m_offlineMostMs = mostMs;
    }

signals:
    void changed();
    void started(int place);
    // It is there already, all that was asked for.
    void skippedOne(int place, const QStringList &transcripts, const QString &media);
    // job() still holds what came of it.
    void finishedOne(int place);
    void ended();

private:
    void next();
    // How long until the site may be asked for another video.
    qint64 pauseMs() const;
    void lookAhead();
    void jobEnded();
    // Ends like that once neither job is at anything anymore.
    void stop(State as);
    void stopped();
    void end(State state);
    void writeIndex();

    Job *m_job;
    Job *m_second;
    int m_ahead = -1; // the position the second one is at, or -1
    State m_stopsAs = Idle; // while it is stopping
    JobOptions m_options;
    Collection m_collection;
    QList<int> m_places;
    std::shared_ptr<const SavedFiles> m_there;
    QString m_folder, m_indexPath, m_failure;
    State m_state = Idle;
    int m_position = 0, m_lookedUp = 0, m_saved = 0, m_skipped = 0, m_failed = 0, m_failedInARow = 0;
    Pace m_anyonesPace{20, 15000}, m_accountsPace{0, 10000};
    int m_offlinePauseMs = 30000, m_offlineMostMs = 600000;
    QElapsedTimer m_sinceStart, m_sinceEnd;
    QElapsedTimer m_offline; // since a video first failed for that, and none since got an answer
    // What each takes compared to the others; 0 for one that is there.
    QList<double> m_weights;
    double m_leftWeight = 0, m_doneWeight = 0, m_doneMs = 0;
    int m_leftVideos = 0; // to be fetched, unlike files
    QTimer m_timer, m_aheadTimer;
};
