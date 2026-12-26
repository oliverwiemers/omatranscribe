#include "queue.h"

#include <QDir>
#include <QFile>
#include <algorithm>

#include "localfiles.h"
#include "speakernames.h"

Queue::Queue(Job *job, Job *second, QObject *parent) : QObject(parent), m_job(job), m_second(second) {
    m_timer.setSingleShot(true);
    m_aheadTimer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &Queue::next);
    connect(&m_aheadTimer, &QTimer::timeout, this, &Queue::lookAhead);
    for (Job *each : {job, second}) {
        if (!each)
            continue;
        connect(each, &Job::ended, this, [this, each] {
            if (m_stopsAs != Idle)
                stopped();
            // One that failed ahead of its time waits for its turn to say so.
            else if (m_state == Working && each == m_job)
                jobEnded();
        });
        connect(each, &Job::changed, this, [this, each] {
            if (each == m_job && m_state == Working && m_ahead < 0 && m_job->stage() >= Job::Preparing && m_job->running()
                && !m_aheadTimer.isActive())
                lookAhead();
        });
    }
}

void Queue::start(const JobOptions &options, const Collection &collection, const QList<int> &places,
                  const std::shared_ptr<const SavedFiles> &justRead) {
    if (running() || m_job->running() || (m_second && m_second->running()))
        return;
    m_stopsAs = Idle;
    m_ahead = -1;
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
    m_position = m_lookedUp = m_saved = m_skipped = m_failed = m_failedInARow = 0;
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
            : m_second && m_options.transcript                                   ? std::max(loading, 60000 + talk)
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
    const int toWait = m_leftVideos - m_job->running() - (m_ahead >= 0) - std::max(0, pace.free - m_lookedUp);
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
    // Either may end at once, or once what it runs has stopped.
    m_job->cancel();
    if (m_second)
        m_second->cancel();
    stopped();
}

void Queue::stopped() {
    if (running() && !m_job->running() && !(m_second && m_second->running()))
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
    m_position = m_saved = m_skipped = m_failed = 0;
}

qint64 Queue::pauseMs() const {
    const Pace &pace = m_options.login ? m_accountsPace : m_anyonesPace;
    if (m_lookedUp < pace.free || !m_sinceStart.isValid())
        return 0;
    return std::max<qint64>(0, pace.spacingMs - m_sinceStart.elapsed());
}

// While one is transcribed, the site has nothing to do for us. Files of one's
// own are here already.
void Queue::lookAhead() {
    if (!m_second || m_second->running() || m_ahead >= 0 || m_state != Working || m_stopsAs != Idle)
        return;
    for (int position = m_position + 1; position < m_places.size(); ++position) {
        const ListedVideo &video = m_collection.videos[m_places[position]];
        JobOptions options = m_there->missing(m_options, video);
        if (!options.wantsAnything())
            continue;
        if (isLocal(video.url))
            return;
        if (const qint64 pause = pauseMs(); pause > 0)
            return m_aheadTimer.start(int(pause));
        ++m_lookedUp;
        m_sinceStart.start();
        m_ahead = position;
        options.url = video.url;
        m_second->startAhead(options);
        return;
    }
}

void Queue::next() {
    m_aheadTimer.stop();
    for (; m_position < m_places.size(); ++m_position) {
        const ListedVideo &video = m_collection.videos[place()];
        JobOptions options = m_there->missing(m_options, video);
        if (!options.wantsAnything()) {
            ++m_skipped;
            emit skippedOne(place(), m_there->transcripts(video), m_there->media(video));
            continue;
        }
        if (m_ahead == m_position) {
            std::swap(m_job, m_second);
            m_ahead = -1;
            m_state = Working;
            emit started(place());
            m_job->goOn();
            emit changed();
            // It may have failed already.
            if (!m_job->running())
                jobEnded();
            return;
        }
        const bool file = isLocal(video.url);
        if (const qint64 pause = file ? 0 : pauseMs(); pause > 0) {
            m_state = Pausing;
            emit changed();
            m_timer.start(int(pause));
            return;
        }
        if (!file) {
            ++m_lookedUp;
            m_sinceStart.start();
        }
        m_state = Working;
        options.url = video.url;
        emit started(place());
        emit changed();
        m_job->start(options);
        return;
    }
    end(Done);
}

void Queue::jobEnded() {
    const bool ok = m_job->stage() == Job::Done;
    // The network was there a moment ago, so it is worth waiting for. Where it
    // never was, the user hears of it soon.
    if (!ok && m_job->isOffline() && m_saved > 0 && (!m_offline.isValid() || m_offline.elapsed() < m_offlineMostMs)) {
        if (!m_offline.isValid())
            m_offline.start();
        // This time says nothing about how long the others take.
        m_sinceEnd.start();
        m_state = Pausing;
        emit changed();
        m_timer.start(m_offlinePauseMs);
        return;
    }
    // The next one isn't waited for all over again, unless somebody answered.
    if (ok || !m_job->isOffline())
        m_offline.invalidate();
    ++(ok ? m_saved : m_failed);
    const ListedVideo &video = m_collection.videos[place()];
    const bool file = isLocal(video.url);
    m_leftWeight -= m_weights[m_position];
    m_leftVideos -= !file;
    // One that fails does so soon, which says nothing about the others.
    if (ok) {
        m_doneWeight += m_weights[m_position];
        m_doneMs += double(m_sinceEnd.elapsed());
    }
    m_sinceEnd.start();
    // Members' videos fail together for who isn't one, and say nothing about
    // the others. Nor does a broken file.
    m_failedInARow = ok ? 0 : m_failedInARow + (!file && video.obstacle == ListedVideo::None);
    emit finishedOne(place());
    if (!ok && m_job->isStuck()) {
        m_failure = m_job->failure();
        return stop(Failed);
    }
    // Something is wrong that isn't about one video; a thousand more tries
    // would only annoy the site.
    if (m_failedInARow == 5 && m_position + 1 < m_places.size()) {
        m_failure = tr("Five videos in a row didn't work, the last one because: %1").arg(m_job->failure());
        return stop(Failed);
    }
    ++m_position;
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
