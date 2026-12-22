#pragma once

#include <QFile>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QUrl>

class QNetworkReply;
class QThread;

struct ModelFile {
    QString name;     // as the transcripts name it
    QString fileName;
    QUrl url;
    qint64 size = 0;
    QByteArray sha256; // hex
};

// The speech models on this machine, and getting the ones it lacks.
class ModelStore : public QObject {
    Q_OBJECT

public:
    // Whisper large-v3-turbo: the most complete German transcripts of those
    // tried, at 80 times real time on a desktop GPU.
    static ModelFile whisperTurbo();

    explicit ModelStore(const ModelFile &model = whisperTurbo(), const QString &directory = {}, QObject *parent = nullptr);
    ~ModelStore() override;

    const ModelFile &model() const { return m_model; }
    QString path() const;
    bool isPresent() const;

    // Ends in finished() or failed(), unless cancelled. What arrived stays, so
    // the next try carries on from there.
    void download();
    void cancel();

signals:
    void progress(double fraction);
    void finished();
    void failed(const QString &reason);

private:
    void verify();

    ModelFile m_model;
    QString m_directory;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_reply;
    QFile m_part;
    QThread *m_verifier = nullptr;
    int m_generation = 0;
};
