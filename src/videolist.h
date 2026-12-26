#pragma once

#include <QAbstractListModel>
#include <QVariantList>

#include "collection.h"
#include "history.h"
#include "job.h"

// A collection as the window shows it: ticked or not, filtered by words, and
// with what became of each video.
class VideoList : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int total READ total NOTIFY totalsChanged)
    Q_PROPERTY(int ticked READ ticked NOTIFY totalsChanged)
    Q_PROPERTY(int shown READ shown NOTIFY totalsChanged)
    Q_PROPERTY(int done READ done NOTIFY totalsChanged)
    // Of those shown, how many were done before.
    Q_PROPERTY(int before READ before NOTIFY totalsChanged)
    // As { name, count, ticked }, with ticked being 0, 1 for some, or 2 for all.
    Q_PROPERTY(QVariantList sections READ sections NOTIFY totalsChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(Finished finished READ finished WRITE setFinished NOTIFY finishedChanged)
    // The row of the video being worked on, or -1.
    Q_PROPERTY(int currentRow READ currentRow NOTIFY currentRowChanged)

public:
    enum Role { TitleRole = Qt::UserRole + 1, DurationRole, TickedRole, StateRole, NoteRole, SpeakersRole, FormatsRole, FileRole };
    // Open can be ticked, and so can Failed, to try it again. Before is what was
    // done already and isn't in the folder: it is only done again if it is
    // ticked by itself.
    enum State { Open, There, Working, Failed, Unavailable, Before };
    Q_ENUM(State)
    // Where the videos go that are There or were done Before.
    enum Finished { InPlace, Last, Hidden };
    Q_ENUM(Finished)

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int total() const { return int(m_entries.size()); }
    int ticked() const;
    int shown() const { return int(m_rows.size()); }
    int done() const; // that are There
    int before() const;
    QVariantList sections() const;
    QString filter() const { return m_filter; }
    void setFilter(const QString &filter);
    Finished finished() const { return m_finished; }
    void setFinished(Finished finished);
    int currentRow() const;

    void clear();
    // Adds the videos the collection has beyond those already here.
    void grow(const Collection &collection);
    // Looks in the folder which are already there with these options, and in the
    // history which were done before. The folder isn't read again if it just was.
    void compare(const Collection &collection, const JobOptions &options, History *history = nullptr,
                 const std::shared_ptr<const SavedFiles> &justRead = {});
    QList<int> tickedPlaces() const;
    // Those and no others, as far as they can be.
    void tick(const QList<int> &places);
    void setState(int place, State state, const QString &note = {});
    void setTitle(int place, const QString &title);
    QString titleAt(int place) const { return m_entries.value(place).title; }
    void setSpeakers(int place, int speakers);
    void setKinds(int place, Kinds kinds);
    // The places of those with several speakers.
    QList<int> withSpeakers() const;
    int placeOf(int row) const { return m_rows.value(row, -1); }
    // As the list shows them, like "MD · SRT · Audio".
    static QString labelOf(Kinds kinds);

    Q_INVOKABLE void toggle(int row);
    // Ticks the first so many of those shown, and nothing else.
    Q_INVOKABLE void tickFirst(int count);
    Q_INVOKABLE void tickSection(int section, bool on);
    // Ticks those shown that were done before, and nothing else.
    Q_INVOKABLE void tickBefore();

signals:
    void totalsChanged();
    void filterChanged();
    void finishedChanged();
    void currentRowChanged();

private:
    struct Entry {
        QString title, note;
        QString folder; // of a file, inside the one that is listed
        QString file;   // that was made of it before and is still somewhere
        Kinds kinds;    // that were ever made of it
        qint64 durationMs = 0;
        int section = 0;
        int speakers = 0; // in its transcript
        State state = Open;
        bool ticked = false;
        bool isDue() const { return state == Open || state == Failed; }
        bool canTick() const { return isDue() || state == Before; }
        bool isFinished() const { return state == There || state == Before; }
    };
    static QString noteOn(ListedVideo::Obstacle obstacle);
    static QString noteOn(const History::Entry &before);
    bool matches(const Entry &entry) const;
    // Whether the first place comes before the second.
    bool isBefore(int place, int other) const;
    bool isShown(int place) const;
    // Builds the rows anew, if they are to change.
    void arrange();
    void refresh();

    QList<Entry> m_entries;
    QStringList m_sections;
    QList<int> m_rows; // places of those shown
    QString m_filter;
    Finished m_finished = InPlace;
};
