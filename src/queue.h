#pragma once

#include <QElapsedTimer>
#include <QTimer>

#include "collection.h"
#include "job.h"
#include "savedfiles.h"

// Several videos, one after the other or a few at a time: skips what is already
// there, carries on past one that fails, and leaves an index.md. Run again, it
// goes on where it stopped, because what is there is skipped.
class Queue : public QObject {
    Q_OBJECT

public:
    enum State { Idle, Working, Pausing, Done, Failed, Cancelled };

    // The jobs do the work. So many of them are at a video whose turn it is, and
    // the others load those after them, because transcribing waits for nobody
    // then.
    explicit Queue(const QList<Job *> &jobs, int atOnce = 1, QObject *parent = nullptr);
    explicit Queue(Job *job, Job *second = nullptr, QObject *parent = nullptr)
        : Queue(second ? QList<Job *>{job, second} : QList<Job *>{job}, 1, parent) {}
    // The one at the current video, the first of several, and at the end the one
    // that had the last.
    Job *job() const { return m_current.job; }
    // All whose turn it is, in the order of their videos.
    QList<Job *> jobs() const;
    // The place of the video a job has its turn at, or -1.
    int placeOf(const Job *job) const;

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
    int position() const { return m_current.position; } // of the current one, from 0
    int place() const { return m_places.value(m_current.position, -1); }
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
    static constexpr Pace kAnyonesPace{20, 15000}, kAccountsPace{0, 10000};
    // For whoever takes the risk: 720 an hour, where yt-dlp's wiki says that
    // about 2,000 are allowed and asks for 5 to 10 seconds.
    static constexpr Pace kFasterPace{0, 5000};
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
    // A job, and the position of the video it is at.
    struct Turn {
        Job *job = nullptr;
        int position = 0;
        // It asked the site for it after the network was gone.
        bool triesAgain = false;
    };

    // Gives the videos their turns, as long as there are any to give.
    void next();
    // How long until the site may be asked for another video.
    qint64 pauseMs() const;
    // Says that the site is asked for another video now.
    void ask();
    void lookAhead();
    // How many jobs are at the site, or about to be.
    int loading() const;
    Job *idle() const;
    void jobEnded(Job *job);
    // Waits for the network, or for the site, unless others are at work.
    void pause(int ms);
    // Ends like that once neither job is at anything anymore.
    void stop(State as);
    void stopped();
    void end(State state);
    void writeIndex();

    const QList<Job *> m_jobs;
    const int m_atOnce;
    // Those whose turn it is, and those that load what comes after them.
    QList<Turn> m_turns, m_ahead;
    Turn m_current;
    int m_next = 0;      // the position that has its turn next
    QList<int> m_again;  // those before it that the network was gone for
    State m_stopsAs = Idle; // while it is stopping
    JobOptions m_options;
    Collection m_collection;
    QList<int> m_places;
    std::shared_ptr<const SavedFiles> m_there;
    QString m_folder, m_indexPath, m_failure;
    State m_state = Idle;
    int m_lookedUp = 0, m_saved = 0, m_skipped = 0, m_failed = 0, m_failedInARow = 0;
    Pace m_anyonesPace = kAnyonesPace, m_accountsPace = kAccountsPace;
    int m_offlinePauseMs = 30000, m_offlineMostMs = 600000;
    QElapsedTimer m_sinceStart, m_sinceEnd;
    QElapsedTimer m_offline; // since a video first failed for that, and none since got an answer
    QElapsedTimer m_sinceTry; // since one last did
    // What each takes compared to the others; 0 for one that is there.
    QList<double> m_weights;
    double m_leftWeight = 0, m_doneWeight = 0, m_doneMs = 0;
    int m_leftVideos = 0; // to be fetched, unlike files
    QTimer m_timer, m_aheadTimer;
};
