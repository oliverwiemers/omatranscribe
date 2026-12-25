#pragma once

#include <QAbstractListModel>
#include <QTimer>

#include "background.h"
#include "library.h"

// What was found in the transcripts, a paragraph a row, as someone types.
class TranscriptSearch : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    // How many there are, of which the rows may be only the first.
    Q_PROPERTY(int passages READ passages NOTIFY changed)
    Q_PROPERTY(int transcripts READ transcripts NOTIFY changed)

public:
    // Title and Published are for the first row of each transcript, and empty
    // in the others. Passage has what was looked for in bold, as StyledText.
    // Playable tells that open() leads to the video.
    enum Role { TitleRole = Qt::UserRole + 1, PublishedRole, TimeRole, SpeakerRole, PassageRole, PlayableRole };

    explicit TranscriptSearch(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString text() const { return m_text; }
    void setText(const QString &text);
    bool busy() const { return m_background.running() || m_typing.isActive(); }
    int passages() const { return m_passages; }
    int transcripts() const { return int(m_found.size()); }
    // Where to look, from the next search on.
    void setFolder(const QString &folder) { m_folder = folder; }

    // Looks again, in what has come since.
    Q_INVOKABLE void refresh();
    // The video at that moment, or the transcript of a file of one's own.
    Q_INVOKABLE void open(int row) const;
    Q_INVOKABLE void openTranscript(int row) const;

signals:
    void textChanged();
    void changed();

private:
    void show(const SearchTerms &terms, const QList<Found> &found);

    struct Row {
        int transcript, passage;
    };
    QString m_text, m_folder;
    SearchTerms m_terms;
    QList<Found> m_found;
    QList<Row> m_rows;
    int m_passages = 0;
    QTimer m_typing;
    Background m_background;
};
