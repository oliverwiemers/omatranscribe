#include "videolist.h"

#include <algorithm>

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
        return entry.note;
    }
    return {};
}

QHash<int, QByteArray> VideoList::roleNames() const {
    return {{TitleRole, "title"}, {DurationRole, "duration"}, {TickedRole, "ticked"}, {StateRole, "videoState"}, {NoteRole, "note"}};
}

int VideoList::ticked() const {
    return int(std::count_if(m_entries.begin(), m_entries.end(), [](const Entry &entry) { return entry.ticked; }));
}

QVariantList VideoList::sections() const {
    QList<int> count(m_sections.size()), can(m_sections.size()), ticked(m_sections.size());
    for (const Entry &entry : m_entries) {
        ++count[entry.section];
        can[entry.section] += entry.canTick();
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
    const QStringList words = m_filter.split(' ', Qt::SkipEmptyParts);
    return std::all_of(words.begin(), words.end(),
                       [&](const QString &word) { return entry.title.contains(word, Qt::CaseInsensitive); });
}

void VideoList::setFilter(const QString &filter) {
    if (filter == m_filter)
        return;
    beginResetModel();
    m_filter = filter;
    m_rows.clear();
    for (int place = 0; place < m_entries.size(); ++place)
        if (matches(m_entries[place]))
            m_rows << place;
    endResetModel();
    emit filterChanged();
    emit totalsChanged();
    emit currentRowChanged();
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
    }
    return {};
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
        if (video.obstacle != ListedVideo::None)
            entry.state = Unavailable;
        // Someone who wants a channel hardly means its hundreds of Shorts, but
        // the first kind it has.
        entry.ticked = entry.canTick() && entry.section == 0;
        m_entries << entry;
        if (matches(entry))
            rows << place;
    }
    if (!rows.isEmpty()) {
        beginInsertRows({}, int(m_rows.size()), int(m_rows.size() + rows.size()) - 1);
        m_rows << rows;
        endInsertRows();
    }
    emit totalsChanged();
}

void VideoList::compare(const Collection &collection, const JobOptions &options) {
    // With nothing picked, nothing can be said about it.
    if (!options.wantsAnything())
        return;
    JobOptions here = options;
    here.outputDirectory = SavedFiles::folderFor(options.outputDirectory, collection);
    const SavedFiles files(here.outputDirectory);
    for (int place = 0; place < m_entries.size(); ++place) {
        Entry &entry = m_entries[place];
        const ListedVideo &video = collection.videos[place];
        const State state = !files.missing(here, video).wantsAnything() ? There : video.canGet(bool(options.login)) ? Open : Unavailable;
        if (state == entry.state || (state == Open && entry.state == Failed))
            continue;
        entry.state = state;
        entry.note = state == There ? QString() : noteOn(video.obstacle);
        // Not everyone with a login is a member, so those videos are to be chosen.
        entry.ticked = state == Open && entry.section == 0 && video.obstacle == ListedVideo::None;
    }
    refresh();
}

QList<int> VideoList::tickedPlaces() const {
    QList<int> places;
    for (int place = 0; place < m_entries.size(); ++place)
        if (m_entries[place].ticked)
            places << place;
    return places;
}

void VideoList::setState(int place, State state, const QString &note) {
    if (place < 0 || place >= m_entries.size())
        return;
    Entry &entry = m_entries[place];
    entry.state = state;
    entry.note = note;
    // One that failed stays ticked, to be tried again with the next start.
    entry.ticked = entry.ticked && state != There;
    if (const int row = int(m_rows.indexOf(place)); row >= 0)
        emit dataChanged(index(row), index(row));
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
        entry.ticked = entry.canTick() && count > 0;
        count -= entry.ticked;
    }
    refresh();
}

void VideoList::tickSection(int section, bool on) {
    for (Entry &entry : m_entries)
        if (entry.section == section)
            entry.ticked = on && entry.canTick();
    refresh();
}

void VideoList::refresh() {
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(int(m_rows.size()) - 1));
    emit totalsChanged();
}
