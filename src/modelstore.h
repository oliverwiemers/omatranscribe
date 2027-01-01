#pragma once

#include <QFile>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QUrl>
#include <memory>

class QLockFile;
class QNetworkReply;
class QThread;

struct ModelFile {
    QString key;      // as the settings and the command line name it
    QString name;     // as the transcripts name it
    QString fileName;
    QUrl url;
    qint64 size = 0;
    QByteArray sha256; // hex
};

// The models on this machine, and getting the ones it lacks.
class ModelStore : public QObject {
    Q_OBJECT

public:
    // "whisper" and "parakeet" write down what is said, "speakers" hears who says it.
    static QList<ModelFile> known();

    explicit ModelStore(const QList<ModelFile> &models = known(), const QString &directory = {}, QObject *parent = nullptr);
    ~ModelStore() override;

    const QList<ModelFile> &models() const { return m_models; }
    // Without a key when there is no such model.
    ModelFile model(const QString &key) const;
    QString path(const QString &key) const;
    bool isPresent(const QString &key) const;
    QStringList missing(const QStringList &keys) const;
    qint64 bytes(const QStringList &keys) const;

    // Gets those of the models that are missing, one after the other, in place
    // of any download under way. Ends in finished() or failed(), unless
    // cancelled. What arrived stays, so the next try carries on from there.
    void download(const QStringList &keys);
    void cancel();
    // The one being downloaded, or nothing.
    QString downloading() const { return m_queue.value(0); }
    double progress() const { return m_progress; }
    // Of that one alone.
    double modelProgress() const;

    // Also what is there of an unfinished download.
    bool remove(const QString &key);

signals:
    void progressed(double fraction);
    void finished();
    void failed(const QString &reason);
    // A model came or went, or a download began or ended.
    void changed();

private:
    void next();
    void verify();
    void fail(const QString &reason);
    void stop();
    void report(qint64 arrived);

    QList<ModelFile> m_models;
    QString m_directory;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_reply;
    QFile m_part;
    std::unique_ptr<QLockFile> m_lock;
    QThread *m_verifier = nullptr;
    QStringList m_queue;
    qint64 m_done = 0, m_total = 0, m_arrived = 0;
    double m_progress = 0;
    int m_generation = 0;
};
