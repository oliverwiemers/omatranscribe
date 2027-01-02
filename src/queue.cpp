#include "queue.h"

#include <QDir>
#include <QFile>
#include <algorithm>

#include "localfiles.h"
#include "speakernames.h"

Queue::Queue(const QList<Job *> &jobs, int atOnce, QObject *parent)
    : QObject(parent), m_jobs(jobs), m_atOnce(std::clamp(atOnce, 1, int(jobs.size()))), m_current{jobs.first()} {
    m_timer.setSingleShot(true);
    m_aheadTimer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &Queue::next);
    connect(&m_aheadTimer, &QTimer::timeout, this, &Queue::lookAhead);
    for (Job *each : jobs) {
        connect(each, &Job::ended, this, [this, each] {
            if (m_stopsAs != Idle)
                stopped();
            // One that failed ahead of its time waits for its turn to say so.
            else if (m_state == Working && placeOf(each) >= 0)
                jobEnded(each);
        });
        connect(each, &Job::changed, this, [this] {
            if (!m_aheadTimer.isActive())
                lookAhead();
        });
    }
}

QList<Job *> Queue::jobs() const {
    QList<Job *> jobs;
    for (const Turn &turn : m_turns)
        jobs << turn.job;
    return jobs;
}

int Queue::placeOf(const Job *job) const {
    for (const Turn &turn : m_turns)
        if (turn.job == job)
            return m_places.value(turn.position, -1);
    return -1;
}

void Queue::start(const JobOptions &options, const Collection &collection, const QList<int> &places,
                  const std::shared_ptr<const SavedFiles> &justRead) {
    if (running() || std::any_of(m_jobs.begin(), m_jobs.end(), [](const Job *each) { return each->running(); }))
        return;
    m_stopsAs = Idle;
    m_turns.clear();
    m_ahead.clear();
    m_again.clear();
    m_options = options;
    if (m_options.outputDirectory.isEmpty())
        m_options.outputDirectory = JobOptions::defaultOutputDirectory();
    m_collection = collection;
    m_places = places;
    m_folder = SavedFiles::folderFor(m_options.outputDirectory, collection);
    m_options.outputDirectory = m_folder;
    m_there = SavedFiles::in(m_folder, justRead);
    m_indexPath.clear();
    m_failure.clear();
    m_offline.invalidate();
    m_current.position = m_next = m_lookedUp = m_saved = m_skipped = m_failed = m_failedInARow = 0;
    m_weights.clear();
    m_leftWeight = m_doneWeight = m_doneMs = 0;
    m_leftVideos = 0;
    for (const int each : places) {
        // A video takes time to be looked up and fetched, and then by its
        // length: the first is about as much as eight minutes of talk. Where
        // the next one is loaded meanwhile, the longer of the two counts. A
        // file is here already.
        const ListedVideo &video = collection.videos[each];
        const bool file = isLocal(video.url);
        const double loading = 8 * 60000, talk = double(video.durationMs);
        const double weight = !m_there->missing(m_options, video).wantsAnything() ? 0
            : file                                                               ? 60000 + talk
            : m_jobs.size() > 1 && m_options.transcript                          ? std::max(loading, 60000 + talk)
                                                                                 : loading + talk;
        m_weights << weight;
        m_leftWeight += weight;
        m_leftVideos += weight > 0 && !file;
    }
    m_sinceEnd.start();
    m_state = Working;
    emit changed();
    m_timer.start(0);
}

qint64 Queue::leftMs() const {
    if (m_doneWeight <= 0 || !running())
        return -1;
    const double work = m_leftWeight * m_doneMs / m_doneWeight - double(m_sinceEnd.elapsed());
    // Short ones have to wait for each other.
    const Pace &pace = m_options.login ? m_accountsPace : m_anyonesPace;
    const int toWait = m_leftVideos - int(m_turns.size() + m_ahead.size()) - std::max(0, pace.free - m_lookedUp);
    const double waiting = toWait > 0 ? double(toWait) * pace.spacingMs - double(m_sinceStart.elapsed()) : 0;
    return qint64(std::max({0.0, work, waiting}));
}

void Queue::cancel() { stop(Cancelled); }

void Queue::stop(State as) {
    if (!running() || m_stopsAs != Idle)
        return;
    m_stopsAs = as;
    m_timer.stop();
    m_aheadTimer.stop();
    // Each may end at once, or once what it runs has stopped.
    for (Job *each : m_jobs)
        each->cancel();
    stopped();
}

void Queue::stopped() {
    if (running() && std::none_of(m_jobs.begin(), m_jobs.end(), [](const Job *each) { return each->running(); }))
        end(m_stopsAs);
}

void Queue::reset() {
    if (running())
        return;
    m_state = Idle;
    m_places.clear();
    m_weights.clear();
    m_indexPath.clear();
    m_failure.clear();
    m_current.position = m_next = m_saved = m_skipped = m_failed = 0;
}

qint64 Queue::pauseMs() const {
    const Pace &pace = m_options.login ? m_accountsPace : m_anyonesPace;
    if (m_lookedUp < pace.free || !m_sinceStart.isValid())
        return 0;
    return std::max<qint64>(0, pace.spacingMs - m_sinceStart.elapsed());
}

void Queue::ask() {
    ++m_lookedUp;
    m_sinceStart.start();
}

int Queue::loading() const {
    int count = 0;
    for (const QList<Turn> *turns : {&m_turns, &m_ahead})
        for (const Turn &turn : *turns)
            count += turn.job->running() && turn.job->stage() < Job::Preparing && turn.job->stage() != Job::Waiting;
    return count;
}

Job *Queue::idle() const {
    for (Job *job : m_jobs) {
        const auto has = [job](const Turn &turn) { return turn.job == job; };
        if (std::none_of(m_turns.begin(), m_turns.end(), has) && std::none_of(m_ahead.begin(), m_ahead.end(), has))
            return job;
    }
    return nullptr;
}

// While some are transcribed, the site has nothing to do for us. Files of one's
// own are here already.
void Queue::lookAhead() {
    // No more at a time than are transcribed, and none before all turns are given.
    while (m_state == Working && m_stopsAs == Idle && m_again.isEmpty() && m_turns.size() == m_atOnce
           && m_turns.size() + m_ahead.size() < m_jobs.size() && loading() < m_atOnce) {
        // One that just ended has to be heard first. What a site has against us,
        // or a network that is gone, is no better for the next.
        if (std::any_of(m_turns.begin(), m_turns.end(), [](const Turn &turn) { return !turn.job->running(); })
            || std::any_of(m_ahead.begin(), m_ahead.end(), [](const Turn &turn) { return turn.job->isStuck() || turn.job->isOffline(); }))
            return;
        int position = m_ahead.isEmpty() ? m_next : m_ahead.last().position + 1;
        JobOptions options;
        for (; position < m_places.size(); ++position) {
            options = m_there->missing(m_options, m_collection.videos[m_places[position]]);
            if (options.wantsAnything())
                break;
        }
        if (position >= m_places.size())
            return;
        const ListedVideo &video = m_collection.videos[m_places[position]];
        if (isLocal(video.url))
            return;
        if (const qint64 pause = pauseMs(); pause > 0)
            return m_aheadTimer.start(int(pause));
        ask();
        options.url = video.url;
        Job *job = idle();
        m_ahead << Turn{job, position, m_offline.isValid()};
        job->startAhead(options);
    }
}

void Queue::next() {
    m_aheadTimer.stop();
    while (m_turns.size() < m_atOnce) {
        // The network had its time to come back.
        const bool again = !m_again.isEmpty() && m_sinceTry.elapsed() >= m_offlinePauseMs;
        if (!again && m_next == m_places.size())
            break;
        const int position = again ? m_again.first() : m_next;
        const ListedVideo &video = m_collection.videos[m_places[position]];
        JobOptions options = m_there->missing(m_options, video);
        if (!options.wantsAnything()) {
            ++m_next;
            ++m_skipped;
            emit skippedOne(m_places[position], m_there->transcripts(video), m_there->media(video));
            continue;
        }
        const bool loaded = !again && !m_ahead.isEmpty() && m_ahead.first().position == position;
        const bool file = isLocal(video.url);
        if (!loaded && !file) {
            if (!m_again.isEmpty() && !again)
                break;
            if (const qint64 pause = pauseMs(); pause > 0) {
                if (m_turns.isEmpty())
                    m_current.position = position;
                return this->pause(int(pause));
            }
            ask();
        }
        const Turn turn = loaded ? m_ahead.takeFirst() : Turn{idle(), position, m_offline.isValid()};
        if (again)
            m_again.removeFirst();
        else
            ++m_next;
        m_turns << turn;
        std::sort(m_turns.begin(), m_turns.end(), [](const Turn &a, const Turn &b) { return a.position < b.position; });
        m_current = m_turns.first();
        m_state = Working;
        options.url = video.url;
        emit started(m_places[position]);
        if (loaded) {
            turn.job->goOn();
            emit changed();
            // It may have failed already, without anyone listening.
            if (!turn.job->running() && placeOf(turn.job) >= 0)
                jobEnded(turn.job);
        } else {
            emit changed();
            turn.job->start(options);
        }
        // It may have ended at once, and everything with it.
        if (m_state != Working || m_stopsAs != Idle)
            return;
    }
    if (!m_again.isEmpty() && m_turns.size() < m_atOnce)
        return pause(int(std::max<qint64>(0, m_offlinePauseMs - m_sinceTry.elapsed())));
    if (!m_turns.isEmpty())
        return lookAhead();
    m_current.position = m_next;
    end(Done);
}

void Queue::pause(int ms) {
    if (m_turns.isEmpty()) {
        m_state = Pausing;
        emit changed();
    }
    m_timer.start(ms);
}

void Queue::jobEnded(Job *job) {
    const auto found = std::find_if(m_turns.begin(), m_turns.end(), [job](const Turn &turn) { return turn.job == job; });
    const Turn turn = m_current = *found;
    const bool ok = job->stage() == Job::Done;
    // The network was there a moment ago, so it is worth waiting for. Where it
    // never was, the user hears of it soon.
    if (!ok && job->isOffline() && m_saved > 0 && (!m_offline.isValid() || m_offline.elapsed() < m_offlineMostMs)) {
        if (!m_offline.isValid())
            m_offline.start();
        // This time says nothing about how long the others take.
        m_sinceEnd.start();
        m_sinceTry.start();
        m_turns.erase(found);
        m_again << turn.position;
        std::sort(m_again.begin(), m_again.end());
        if (!m_turns.isEmpty())
            m_current = m_turns.first();
        // What is loaded already needs no network.
        return m_ahead.isEmpty() ? pause(m_offlinePauseMs) : m_timer.start(0);
    }
    // The next one isn't waited for all over again, unless somebody answered.
    // One that was loaded before says nothing about that.
    if (turn.triesAgain && (ok || !job->isOffline()))
        m_offline.invalidate();
    ++(ok ? m_saved : m_failed);
    const ListedVideo &video = m_collection.videos[place()];
    const bool file = isLocal(video.url);
    m_leftWeight -= m_weights[turn.position];
    m_leftVideos -= !file;
    // One that fails does so soon, which says nothing about the others.
    if (ok) {
        m_doneWeight += m_weights[turn.position];
        m_doneMs += double(m_sinceEnd.elapsed());
    }
    m_sinceEnd.start();
    // Members' videos fail together for who isn't one, and say nothing about
    // the others. Nor does a broken file.
    m_failedInARow = ok ? 0 : m_failedInARow + (!file && video.obstacle == ListedVideo::None);
    emit finishedOne(place());
    m_turns.removeIf([job](const Turn &turn) { return turn.job == job; });
    if (!ok && job->isStuck()) {
        m_failure = job->failure();
        return stop(Failed);
    }
    // Something is wrong that isn't about one video; a thousand more tries
    // would only annoy the site.
    if (m_failedInARow == 5 && m_next < m_places.size()) {
        m_failure = tr("Five videos in a row didn't work, the last one because: %1").arg(job->failure());
        return stop(Failed);
    }
    if (m_turns.isEmpty())
        m_current.position = m_next;
    else
        m_current = m_turns.first();
    // Not from in here: the job is still telling others that it ended.
    m_timer.start(0);
}

void Queue::end(State state) {
    m_timer.stop();
    writeIndex();
    m_state = state;
    emit changed();
    emit ended();
}

void Queue::writeIndex() {
    // Links that were merely given together make no list.
    if (m_collection.id.isEmpty() || !m_options.transcript || !QDir(m_folder).exists())
        return;
    const QString path = QDir(m_folder).filePath("index.md");
    QString previous;
    if (QFile::exists(path))
        readText(path, &previous);
    const QString index = SavedFiles(m_folder).index(m_collection, previous);
    if (index.contains("\n- ") && writeText(path, index).isEmpty())
        m_indexPath = path;
}
