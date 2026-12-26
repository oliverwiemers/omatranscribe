#include "videolist.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <algorithm>

#include "localfiles.h"
#include "savedfiles.h"

QVariant VideoList::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size())
        return {};
    const Entry &entry = m_entries[m_rows[index.row()]];
    switch (role) {
    case Qt::DisplayRole:
    case TitleRole:
        return entry.title;
    case DurationRole:
        // Hours only where there are some.
        return entry.durationMs <= 0 ? QString()
            : entry.durationMs < 3600000 ? timestamp(entry.durationMs).mid(3) : timestamp(entry.durationMs);
    case TickedRole:
        return entry.ticked;
    case StateRole:
        return entry.state;
    case NoteRole:
        return entry.note.isEmpty() ? entry.folder : entry.note;
    case SpeakersRole:
        return entry.speakers;
    case FormatsRole:
        return labelOf(entry.kinds);
    case FileRole:
        return entry.file;
    }
    return {};
}

QHash<int, QByteArray> VideoList::roleNames() const {
    return {{TitleRole, "title"}, {DurationRole, "duration"}, {TickedRole, "ticked"}, {StateRole, "videoState"}, {NoteRole, "note"},
            {SpeakersRole, "speakers"}, {FormatsRole, "formats"}, {FileRole, "file"}};
}

int VideoList::ticked() const {
    return int(std::count_if(m_entries.begin(), m_entries.end(), [](const Entry &entry) { return entry.ticked; }));
}

int VideoList::done() const {
    return int(std::count_if(m_entries.begin(), m_entries.end(), [](const Entry &entry) { return entry.state == There; }));
}

int VideoList::before() const {
    return int(std::count_if(m_rows.begin(), m_rows.end(), [this](int place) { return m_entries[place].state == Before; }));
}

QVariantList VideoList::sections() const {
    QList<int> count(m_sections.size()), can(m_sections.size()), ticked(m_sections.size());
    for (const Entry &entry : m_entries) {
        ++count[entry.section];
        can[entry.section] += entry.isDue() || entry.ticked;
        ticked[entry.section] += entry.ticked;
    }
    QVariantList list;
    for (qsizetype i = 0; i < m_sections.size(); ++i)
        list << QVariantMap{{"name", m_sections[i]},
                            {"count", count[i]},
                            {"ticked", ticked[i] == 0 ? 0 : ticked[i] < can[i] ? 1 : 2}};
    return list;
}

int VideoList::currentRow() const {
    for (int row = 0; row < m_rows.size(); ++row)
        if (m_entries[m_rows[row]].state == Working)
            return row;
    return -1;
}

bool VideoList::matches(const Entry &entry) const {
    if (m_finished == Hidden && entry.isFinished())
        return false;
    const QStringList words = m_filter.split(' ', Qt::SkipEmptyParts);
    return std::all_of(words.begin(), words.end(),
                       [&](const QString &word) { return entry.title.contains(word, Qt::CaseInsensitive); });
}

bool VideoList::isBefore(int place, int other) const {
    const bool done = m_entries[place].isFinished(), otherDone = m_entries[other].isFinished();
    return m_finished == Last && done != otherDone ? otherDone : place < other;
}

bool VideoList::isShown(int place) const {
    return std::binary_search(m_rows.begin(), m_rows.end(), place, [this](int a, int b) { return isBefore(a, b); });
}

void VideoList::arrange() {
    QList<int> rows;
    for (int place = 0; place < m_entries.size(); ++place)
        if (matches(m_entries[place]))
            rows << place;
    std::sort(rows.begin(), rows.end(), [this](int a, int b) { return isBefore(a, b); });
    if (rows == m_rows)
        return refresh();
    beginResetModel();
    m_rows = rows;
    endResetModel();
    emit totalsChanged();
    emit currentRowChanged();
}

void VideoList::setFilter(const QString &filter) {
    if (filter == m_filter)
        return;
    m_filter = filter;
    arrange();
    emit filterChanged();
}

void VideoList::setFinished(Finished finished) {
    if (finished == m_finished)
        return;
    m_finished = finished;
    arrange();
    emit finishedChanged();
}

void VideoList::clear() {
    beginResetModel();
    m_entries.clear();
    m_sections.clear();
    m_rows.clear();
    m_filter.clear();
    endResetModel();
    emit filterChanged();
    emit totalsChanged();
    emit currentRowChanged();
}

QString VideoList::noteOn(ListedVideo::Obstacle obstacle) {
    switch (obstacle) {
    case ListedVideo::None:
        break;
    case ListedVideo::Live:
        return tr("Still live");
    case ListedVideo::Upcoming:
        return tr("Not out yet");
    case ListedVideo::Gone:
        return tr("Private or deleted");
    case ListedVideo::Private:
        return tr("Private");
    case ListedVideo::Members:
        return tr("Members only");
    case ListedVideo::Silent:
        return tr("No sound in it");
    }
    return {};
}

QString VideoList::labelOf(Kinds kinds) {
    QStringList labels;
    for (const Kind kind : kKinds) {
        if (!kinds.testFlag(kind))
            continue;
        const QString name = kindName(kind);
        labels << (kind == Kind::Sound ? tr("Audio") : kind == Kind::Picture || kind == Kind::SilentPicture ? tr("Video") : name.toUpper());
    }
    labels.removeDuplicates();
    return labels.join(" · ");
}

QString VideoList::noteOn(const History::Entry &before) {
    if (before.nobodySpeaks && !(before.kinds & (Kind::Markdown | Kind::Text | Kind::Subtitles)))
        return tr("There is no speech in it, so there is no transcript.");
    const QString day = QLocale().toString(before.when.date(), QLocale::ShortFormat);
    const QMap<Kind, QString> files = before.present();
    return files.isEmpty() ? tr("Done before, on %1").arg(day)
                           : tr("Done before, on %1, in %2").arg(day, shortPath(QFileInfo(files.first()).path()));
}

void VideoList::grow(const Collection &collection) {
    m_sections = collection.sections;
    QList<int> rows;
    for (int place = int(m_entries.size()); place < collection.videos.size(); ++place) {
        const ListedVideo &video = collection.videos[place];
        Entry entry;
        entry.title = video.title.isEmpty() ? video.id : video.title;
        entry.durationMs = video.durationMs;
        entry.section = video.section;
        entry.note = noteOn(video.obstacle);
        // Each "CD 2" has its own "01.mp3".
        if (isLocal(collection.url) && QFileInfo(video.url).path() != collection.url)
            entry.folder = QDir(collection.url).relativeFilePath(QFileInfo(video.url).path());
        if (video.obstacle != ListedVideo::None)
            entry.state = Unavailable;
        // Someone who wants a channel hardly means its hundreds of Shorts, but
        // the first kind it has.
        entry.ticked = entry.canTick() && entry.section == 0;
        m_entries << entry;
        if (matches(entry))
            rows << place;
    }
    if (!rows.isEmpty() && !m_rows.isEmpty() && isBefore(rows.first(), m_rows.last())) {
        arrange();
    } else if (!rows.isEmpty()) {
        beginInsertRows({}, int(m_rows.size()), int(m_rows.size() + rows.size()) - 1);
        m_rows << rows;
        endInsertRows();
    }
    emit totalsChanged();
}

void VideoList::compare(const Collection &collection, const JobOptions &options, History *history,
                        const std::shared_ptr<const SavedFiles> &justRead) {
    // With nothing picked, nothing can be said about it.
    if (!options.wantsAnything())
        return;
    JobOptions here = options;
    here.outputDirectory = SavedFiles::folderFor(options.outputDirectory, collection);
    const std::shared_ptr<const SavedFiles> there = SavedFiles::in(here.outputDirectory, justRead);
    const SavedFiles &files = *there;
    if (history)
        history->learn(files);
    for (int place = 0; place < m_entries.size(); ++place) {
        Entry &entry = m_entries[place];
        const ListedVideo &video = collection.videos[place];
        entry.speakers = files.speakers(video);
        const History::Entry *before = history ? history->find(video) : nullptr;
        entry.kinds = before ? before->kinds : files.kinds(video);
        const State state = !files.missing(here, video).wantsAnything() ? There
            : !video.canGet(bool(options.login))                        ? Unavailable
            : before && before->covers(here, video)                     ? Before
                                                                        : Open;
        entry.file = state == Before ? before->present().values().value(0) : QString();
        if (state == entry.state || (entry.state == Failed && entry.canTick() && (state == Open || state == Before)))
            continue;
        entry.state = state;
        entry.note = state == There ? QString() : state == Before ? noteOn(*before) : noteOn(video.obstacle);
        // Not everyone with a login is a member, so those videos are to be chosen.
        entry.ticked = state == Open && entry.section == 0 && video.obstacle == ListedVideo::None;
    }
    arrange();
}

QList<int> VideoList::tickedPlaces() const {
    QList<int> places;
    for (int place = 0; place < m_entries.size(); ++place)
        if (m_entries[place].ticked)
            places << place;
    return places;
}

void VideoList::tick(const QList<int> &places) {
    for (Entry &entry : m_entries)
        entry.ticked = false;
    for (const int place : places)
        if (place >= 0 && place < m_entries.size())
            m_entries[place].ticked = m_entries[place].canTick();
    refresh();
}

void VideoList::setState(int place, State state, const QString &note) {
    if (place < 0 || place >= m_entries.size())
        return;
    Entry &entry = m_entries[place];
    // Who goes on with a list skips what is There, which may be thousands. What
    // follows looks at the whole list, so not for each of those.
    if (entry.state == state && entry.note == note && !(entry.ticked && state == There) && isShown(place) == matches(entry))
        return;
    entry.state = state;
    entry.note = note;
    // One that failed stays ticked, to be tried again with the next start.
    entry.ticked = entry.ticked && state != There;
    // One row at a time, so that the list doesn't jump under someone's eyes.
    const int row = int(m_rows.indexOf(place));
    if (!matches(entry)) {
        if (row >= 0) {
            beginRemoveRows({}, row, row);
            m_rows.removeAt(row);
            endRemoveRows();
        }
    } else {
        QList<int> rows = m_rows;
        rows.removeOne(place);
        const auto at = std::lower_bound(rows.begin(), rows.end(), place, [this](int a, int b) { return isBefore(a, b); });
        const int now = int(at - rows.begin());
        rows.insert(now, place);
        if (row < 0) {
            beginInsertRows({}, now, now);
            m_rows = rows;
            endInsertRows();
        } else if (now != row) {
            beginMoveRows({}, row, row, {}, now > row ? now + 1 : now);
            m_rows = rows;
            endMoveRows();
        }
        emit dataChanged(index(now), index(now));
    }
    emit totalsChanged();
    emit currentRowChanged();
}

void VideoList::setTitle(int place, const QString &title) {
    if (place < 0 || place >= m_entries.size() || title.isEmpty())
        return;
    m_entries[place].title = title;
    if (const int row = int(m_rows.indexOf(place)); row >= 0)
        emit dataChanged(index(row), index(row), {TitleRole});
}

void VideoList::setSpeakers(int place, int speakers) {
    if (place < 0 || place >= m_entries.size())
        return;
    m_entries[place].speakers = speakers;
    if (const int row = int(m_rows.indexOf(place)); row >= 0)
        emit dataChanged(index(row), index(row), {SpeakersRole});
}

void VideoList::setKinds(int place, Kinds kinds) {
    if (place < 0 || place >= m_entries.size())
        return;
    m_entries[place].kinds = kinds;
    if (const int row = int(m_rows.indexOf(place)); row >= 0)
        emit dataChanged(index(row), index(row), {FormatsRole});
}

QList<int> VideoList::withSpeakers() const {
    QList<int> places;
    for (int place = 0; place < m_entries.size(); ++place)
        if (m_entries[place].speakers > 1)
            places << place;
    return places;
}

void VideoList::toggle(int row) {
    const int place = placeOf(row);
    if (place < 0 || !m_entries[place].canTick())
        return;
    m_entries[place].ticked = !m_entries[place].ticked;
    emit dataChanged(index(row), index(row), {TickedRole});
    emit totalsChanged();
}

void VideoList::tickFirst(int count) {
    for (Entry &entry : m_entries)
        entry.ticked = false;
    for (const int place : std::as_const(m_rows)) {
        Entry &entry = m_entries[place];
        entry.ticked = entry.isDue() && count > 0;
        count -= entry.ticked;
    }
    refresh();
}

void VideoList::tickBefore() {
    for (Entry &entry : m_entries)
        entry.ticked = false;
    for (const int place : std::as_const(m_rows))
        m_entries[place].ticked = m_entries[place].state == Before;
    refresh();
}

void VideoList::tickSection(int section, bool on) {
    for (Entry &entry : m_entries)
        if (entry.section == section)
            entry.ticked = on && entry.isDue();
    refresh();
}

void VideoList::refresh() {
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(int(m_rows.size()) - 1));
    emit totalsChanged();
}
