#include "queue.h"

#include <QDir>
#include <QFile>
#include <algorithm>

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
    m_state = Working;
    emit changed();
    m_timer.start(0);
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
        if (m_lookedUp >= pace.free && m_sinceStart.isValid() && m_sinceStart.elapsed() < pace.spacingMs) {
            m_state = Pausing;
            emit changed();
            m_timer.start(int(pace.spacingMs - m_sinceStart.elapsed()));
            return;
        }
        ++m_lookedUp;
        m_sinceStart.start();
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
    // Members' videos fail together for who isn't one, and say nothing about
    // the others.
    m_failedInARow = ok ? 0 : m_failedInARow + (m_collection.videos[place()].obstacle == ListedVideo::None);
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
