#include "modelstore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>

ModelFile ModelStore::whisperTurbo() {
    return {"whisper-large-v3-turbo", "whisper-large-v3-turbo-Q8_0.gguf",
            QUrl("https://huggingface.co/handy-computer/whisper-large-v3-turbo-gguf/resolve/"
                 "18ada752005f5fddef499256f9a458d0b37a203a/whisper-large-v3-turbo-Q8_0.gguf"),
            886381728, "257aa7ec9121c22c167d5e2c49e3e76b4ba0e6e27ebc13074eba0a80f8190220"};
}

ModelStore::ModelStore(const ModelFile &model, const QString &directory, QObject *parent)
    : QObject(parent), m_model(model), m_directory(directory) {
    if (m_directory.isEmpty())
        m_directory = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/omatranscribe/models";
}

ModelStore::~ModelStore() {
    cancel();
    if (m_verifier)
        m_verifier->wait();
}

QString ModelStore::path() const { return m_directory + '/' + m_model.fileName; }

// Only a verified file ever gets this name, so its size is enough to look at.
bool ModelStore::isPresent() const { return QFileInfo(path()).size() == m_model.size; }

void ModelStore::cancel() {
    ++m_generation;
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_part.close();
}

void ModelStore::download() {
    cancel();
    if (!QDir().mkpath(m_directory)) {
        emit failed(tr("Can't create the folder %1.").arg(m_directory));
        return;
    }
    m_part.setFileName(path() + ".part");
    if (!m_part.open(QIODevice::WriteOnly | QIODevice::Append)) {
        emit failed(m_part.errorString());
        return;
    }
    if (m_part.size() > m_model.size)
        m_part.resize(0);
    if (m_part.size() == m_model.size) {
        verify();
        return;
    }
    if (QStorageInfo(m_directory).bytesAvailable() < m_model.size - m_part.size()) {
        m_part.close();
        emit failed(tr("There isn't enough free space for the speech model."));
        return;
    }

    QNetworkRequest request(m_model.url);
    if (m_part.size() > 0)
        request.setRawHeader("Range", "bytes=" + QByteArray::number(m_part.size()) + '-');
    // A connection that goes silent fails instead of waiting forever.
    request.setTransferTimeout(30000);
    m_reply = m_network.get(request);
    connect(m_reply, &QNetworkReply::metaDataChanged, this, [this] {
        // A server that ignores the range sends the file from its start.
        if (m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
            m_part.resize(0);
    });
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 300)
            return; // a redirect's or an error's page, not the model
        const QByteArray data = m_reply->readAll();
        if (m_part.write(data) != data.size()) {
            const QString reason = m_part.errorString();
            cancel();
            emit failed(reason);
            return;
        }
        emit progress(double(m_part.pos()) / double(m_model.size));
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            m_part.close();
            emit failed(reply->errorString());
            return;
        }
        verify();
    });
}

// Hashing close to a gigabyte takes seconds, so it happens on a thread.
void ModelStore::verify() {
    m_part.close();
    if (m_verifier)
        m_verifier->wait();
    const QString part = path() + ".part";
    auto matches = std::make_shared<bool>(false);
    m_verifier = QThread::create([part, matches, expected = m_model.sha256] {
        QFile file(part);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        *matches = file.open(QIODevice::ReadOnly) && hash.addData(&file) && hash.result().toHex() == expected;
    });
    connect(m_verifier, &QThread::finished, this, [this, part, matches, generation = m_generation, thread = m_verifier] {
        thread->deleteLater();
        if (m_verifier == thread)
            m_verifier = nullptr;
        if (generation != m_generation)
            return;
        if (!*matches) {
            QFile::remove(part);
            emit failed(tr("The downloaded speech model is damaged. Please try again."));
        } else if (QFile::remove(path()), !QFile::rename(part, path())) {
            emit failed(tr("Can't write to the folder %1.").arg(m_directory));
        } else {
            emit finished();
        }
    });
    m_verifier->start();
}
