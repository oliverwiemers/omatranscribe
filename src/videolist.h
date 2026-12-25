#pragma once

#include <QAbstractListModel>
#include <QVariantList>

#include "collection.h"
#include "job.h"

// A collection as the window shows it: ticked or not, filtered by words, and
// with what became of each video.
class VideoList : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int total READ total NOTIFY totalsChanged)
    Q_PROPERTY(int ticked READ ticked NOTIFY totalsChanged)
    Q_PROPERTY(int shown READ shown NOTIFY totalsChanged)
    Q_PROPERTY(int done READ done NOTIFY totalsChanged)
    // As { name, count, ticked }, with ticked being 0, 1 for some, or 2 for all.
    Q_PROPERTY(QVariantList sections READ sections NOTIFY totalsChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(Finished finished READ finished WRITE setFinished NOTIFY finishedChanged)
    // The row of the video being worked on, or -1.
    Q_PROPERTY(int currentRow READ currentRow NOTIFY currentRowChanged)

public:
    enum Role { TitleRole = Qt::UserRole + 1, DurationRole, TickedRole, StateRole, NoteRole, SpeakersRole };
    // Open can be ticked, and so can Failed, to try it again.
    enum State { Open, There, Working, Failed, Unavailable };
    Q_ENUM(State)
    // Where the videos go that are There.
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
    QVariantList sections() const;
    QString filter() const { return m_filter; }
    void setFilter(const QString &filter);
    Finished finished() const { return m_finished; }
    void setFinished(Finished finished);
    int currentRow() const;

    void clear();
    // Adds the videos the collection has beyond those already here.
    void grow(const Collection &collection);
    // Looks in the folder which are already there with these options.
    void compare(const Collection &collection, const JobOptions &options);
    QList<int> tickedPlaces() const;
    // Those and no others, as far as they can be.
    void tick(const QList<int> &places);
    void setState(int place, State state, const QString &note = {});
    void setTitle(int place, const QString &title);
    QString titleAt(int place) const { return m_entries.value(place).title; }
    void setSpeakers(int place, int speakers);
    // The places of those with several speakers.
    QList<int> withSpeakers() const;
    int placeOf(int row) const { return m_rows.value(row, -1); }

    Q_INVOKABLE void toggle(int row);
    // Ticks the first so many of those shown, and nothing else.
    Q_INVOKABLE void tickFirst(int count);
    Q_INVOKABLE void tickSection(int section, bool on);

signals:
    void totalsChanged();
    void filterChanged();
    void finishedChanged();
    void currentRowChanged();

private:
    struct Entry {
        QString title, note;
        QString folder; // of a file, inside the one that is listed
        qint64 durationMs = 0;
        int section = 0;
        int speakers = 0; // in its transcript
        State state = Open;
        bool ticked = false;
        bool canTick() const { return state == Open || state == Failed; }
    };
    static QString noteOn(ListedVideo::Obstacle obstacle);
    bool matches(const Entry &entry) const;
    // Whether the first place comes before the second.
    bool isBefore(int place, int other) const;
    // Builds the rows anew, if they are to change.
    void arrange();
    void refresh();

    QList<Entry> m_entries;
    QStringList m_sections;
    QList<int> m_rows; // places of those shown
    QString m_filter;
    Finished m_finished = InPlace;
};
