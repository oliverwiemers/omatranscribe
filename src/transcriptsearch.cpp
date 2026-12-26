#include "transcriptsearch.h"

#include <QDesktopServices>
#include <QUrl>

#include "render.h"

namespace {

// More than anyone reads, and quickly shown.
constexpr int kMostRows = 1000;

} // namespace

TranscriptSearch::TranscriptSearch(QObject *parent) : QAbstractListModel(parent) {
    m_typing.setSingleShot(true);
    m_typing.setInterval(200);
    connect(&m_typing, &QTimer::timeout, this, &TranscriptSearch::refresh);
}

QHash<int, QByteArray> TranscriptSearch::roleNames() const {
    return {{TitleRole, "title"}, {PublishedRole, "published"}, {TimeRole, "time"}, {SpeakerRole, "speaker"}, {PassageRole, "passage"},
            {PlayableRole, "playable"}};
}

QVariant TranscriptSearch::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size())
        return {};
    const Row &row = m_rows[index.row()];
    const SavedTranscript &transcript = m_found[row.transcript].transcript;
    const Passage &passage = m_found[row.transcript].passages[row.passage];
    switch (role) {
    case TitleRole:
        return row.passage == 0 ? transcript.title : QString();
    case PublishedRole:
        return row.passage == 0 ? transcript.published : QString();
    case TimeRole:
        return passage.timeMs < 0 ? QString() : timestamp(passage.timeMs);
    case SpeakerRole:
        return passage.speaker;
    case PlayableRole:
        return !linkAt(transcript.url, passage.timeMs).isEmpty();
    case PassageRole: {
        const QString text = m_terms.excerpt(passage.text, 260);
        QString styled;
        qsizetype from = 0;
        for (const auto &place : m_terms.places(text)) {
            styled += text.mid(from, place.first - from).toHtmlEscaped() + "<b>" + text.mid(place.first, place.second - place.first).toHtmlEscaped() + "</b>";
            from = place.second;
        }
        return styled + text.mid(from).toHtmlEscaped();
    }
    }
    return {};
}

void TranscriptSearch::setText(const QString &text) {
    if (text == m_text)
        return;
    m_text = text;
    m_typing.start();
    emit textChanged();
    emit changed();
}

void TranscriptSearch::refresh() {
    m_typing.stop();
    const SearchTerms terms(m_text);
    // One letter is in all of them.
    if (m_text.trimmed().size() < 2 || terms.isEmpty()) {
        m_background.cancel();
        return show(terms, {});
    }
    auto found = std::make_shared<QList<Found>>();
    m_background.start([found, terms, folder = m_folder](const std::atomic<bool> &cancel) { *found = searchTranscripts(folder, terms, cancel, kMostRows); },
                       [this, found, terms] { show(terms, *found); });
    emit changed();
}

void TranscriptSearch::show(const SearchTerms &terms, const QList<Found> &found) {
    beginResetModel();
    m_terms = terms;
    m_found = found;
    m_rows.clear();
    m_passages = 0;
    for (int i = 0; i < found.size(); ++i) {
        for (int j = 0; j < found[i].passages.size() && m_rows.size() < kMostRows; ++j)
            m_rows << Row{i, j};
        m_passages += int(found[i].count);
    }
    endResetModel();
    emit changed();
}

void TranscriptSearch::open(int row) const {
    if (row < 0 || row >= m_rows.size())
        return;
    const Found &found = m_found[m_rows[row].transcript];
    const QString link = linkAt(found.transcript.url, found.passages[m_rows[row].passage].timeMs);
    if (link.isEmpty())
        openTranscript(row);
    else
        QDesktopServices::openUrl(QUrl(link));
}

void TranscriptSearch::openTranscript(int row) const {
    if (row >= 0 && row < m_rows.size())
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_found[m_rows[row].transcript].transcript.path));
}
