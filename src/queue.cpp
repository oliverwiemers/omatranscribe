#include "queue.h"

#include <QDir>
#include <QFile>
#include <algorithm>

#include "localfiles.h"
#include "speakernames.h"

Queue::Queue(Job *job, QObject *parent) : QObject(parent), m_job(job) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &Queue::next);
    connect(m_job, &Job::ended, this, [this] {
        if (m_state == Working)
            jobEnded();
    });
}

void Queue::start(const JobOptions &options, const Collection &collection, const QList<int> &places) {
    if (running() || m_job->running())
        return;
    m_options = options;
    if (m_options.outputDirectory.isEmpty())
        m_options.outputDirectory = JobOptions::defaultOutputDirectory();
    m_collection = collection;
    m_places = places;
    m_folder = SavedFiles::folderFor(m_options.outputDirectory, collection);
    m_options.outputDirectory = m_folder;
    m_there = std::make_unique<SavedFiles>(m_folder);
    m_indexPath.clear();
    m_failure.clear();
    m_position = m_lookedUp = m_saved = m_skipped = m_failed = m_failedInARow = 0;
    m_weights.clear();
    m_leftWeight = m_doneWeight = m_doneMs = 0;
    m_leftVideos = 0;
    for (const int each : places) {
        // A video takes time to be looked up and fetched, and then by its
        // length: the first is about as much as eight minutes of talk. A file
        // is here already.
        const ListedVideo &video = collection.videos[each];
        const bool file = isLocal(video.url);
        const double weight = m_there->missing(m_options, video).wantsAnything() ? (file ? 1 : 8) * 60000 + double(video.durationMs) : 0;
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
    const int toWait = m_leftVideos - m_job->running() - std::max(0, pace.free - m_lookedUp);
    const double waiting = toWait > 0 ? double(toWait) * pace.spacingMs - double(m_sinceStart.elapsed()) : 0;
    return qint64(std::max({0.0, work, waiting}));
}

void Queue::cancel() {
    if (m_state == Pausing || (m_state == Working && !m_job->running()))
        end(Cancelled);
    else if (m_state == Working)
        m_job->cancel();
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

void Queue::next() {
    const Pace &pace = m_options.login ? m_accountsPace : m_anyonesPace;
    for (; m_position < m_places.size(); ++m_position) {
        const ListedVideo &video = m_collection.videos[place()];
        JobOptions options = m_there->missing(m_options, video);
        if (!options.wantsAnything()) {
            ++m_skipped;
            emit skippedOne(place(), m_there->transcripts(video), m_there->media(video));
            continue;
        }
        const bool file = isLocal(video.url);
        if (!file && m_lookedUp >= pace.free && m_sinceStart.isValid() && m_sinceStart.elapsed() < pace.spacingMs) {
            m_state = Pausing;
            emit changed();
            m_timer.start(int(pace.spacingMs - m_sinceStart.elapsed()));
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
    if (m_job->stage() == Job::Cancelled)
        return end(Cancelled);
    const bool ok = m_job->stage() == Job::Done;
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
        return end(Failed);
    }
    // Something is wrong that isn't about one video; a thousand more tries
    // would only annoy the site.
    if (m_failedInARow == 5 && m_position + 1 < m_places.size()) {
        m_failure = tr("Five videos in a row didn't work, the last one because: %1").arg(m_job->failure());
        return end(Failed);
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
