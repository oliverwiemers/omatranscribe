#include "modelstore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>

QList<ModelFile> ModelStore::known() {
    const auto hub = [](const char *repository, const char *revision, const char *file) {
        return QUrl(QString("https://huggingface.co/handy-computer/%1/resolve/%2/%3").arg(repository, revision, file));
    };
    return {
        // The most complete German transcripts of those tried, at 80 times real
        // time on a desktop GPU.
        {"whisper", "whisper-large-v3-turbo", "whisper-large-v3-turbo-Q8_0.gguf",
         hub("whisper-large-v3-turbo-gguf", "18ada752005f5fddef499256f9a458d0b37a203a", "whisper-large-v3-turbo-Q8_0.gguf"),
         886381728, "257aa7ec9121c22c167d5e2c49e3e76b4ba0e6e27ebc13074eba0a80f8190220"},
        // Twice as fast, for 25 European languages.
        {"parakeet", "parakeet-ultra", "parakeet-ultra-Q8_0.gguf",
         hub("parakeet-ultra-gguf", "a1539be1b849ea7463b88343e5277b373d0c4ea9", "parakeet-ultra-Q8_0.gguf"), 740363168,
         "007a59761e9258779f189df396b50d12b83bb5b79e66df4b955c230d2f2a0a59"},
        {"speakers", "nemotron-3-diarization", "Nemotron-3-Diarization-Q8_0.gguf",
         hub("Nemotron-3-Diarization-gguf", "dfb4385f5adcd8a108821404b787dbf3835b4590", "Nemotron-3-Diarization-Q8_0.gguf"),
         108664384, "8bb6dbb3de10c94f2b413e83e0219f6a7c4a86e3a9be3074e2b46e17b9770028"},
    };
}

ModelStore::ModelStore(const QList<ModelFile> &models, const QString &directory, QObject *parent)
    : QObject(parent), m_models(models), m_directory(directory) {
    // Another folder, as --models-dir and this variable name it.
    if (m_directory.isEmpty() && !qEnvironmentVariableIsEmpty("OMATRANSCRIBE_MODELS"))
        m_directory = QDir(qEnvironmentVariable("OMATRANSCRIBE_MODELS")).absolutePath();
    if (m_directory.isEmpty())
        m_directory = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/omatranscribe/models";
}

ModelStore::~ModelStore() {
    stop();
    if (m_verifier)
        m_verifier->wait();
}

ModelFile ModelStore::model(const QString &key) const {
    for (const ModelFile &model : m_models)
        if (model.key == key)
            return model;
    return {};
}

QString ModelStore::path(const QString &key) const { return m_directory + '/' + model(key).fileName; }

// Only a verified file ever gets this name, so its size is enough to look at.
bool ModelStore::isPresent(const QString &key) const {
    const ModelFile file = model(key);
    return !file.key.isEmpty() && QFileInfo(path(key)).size() == file.size;
}

QStringList ModelStore::missing(const QStringList &keys) const {
    QStringList missing;
    for (const QString &key : keys)
        if (!isPresent(key))
            missing << key;
    return missing;
}

qint64 ModelStore::bytes(const QStringList &keys) const {
    qint64 bytes = 0;
    for (const QString &key : keys)
        bytes += model(key).size;
    return bytes;
}

bool ModelStore::remove(const QString &key) {
    if (model(key).key.isEmpty())
        return false;
    if (downloading() == key)
        cancel();
    const QString file = path(key);
    bool gone = true;
    for (const QString &each : {file, file + ".part"})
        gone &= !QFile::exists(each) || QFile::remove(each);
    emit changed();
    return gone;
}

void ModelStore::stop() {
    ++m_generation;
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_part.close();
    m_lock.reset();
    m_queue.clear();
    m_progress = 0;
}

void ModelStore::cancel() {
    if (m_queue.isEmpty())
        return;
    stop();
    emit changed();
}

void ModelStore::fail(const QString &reason) {
    stop();
    emit changed();
    emit failed(reason);
}

void ModelStore::download(const QStringList &keys) {
    stop();
    m_queue = missing(keys);
    m_done = 0;
    m_total = bytes(m_queue);
    if (!QDir().mkpath(m_directory))
        return fail(tr("Can't create the folder %1.").arg(m_directory));
    // Two that write to one file would ruin it for both.
    m_lock = std::make_unique<QLockFile>(m_directory + "/.lock");
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock())
        return fail(tr("Another Omatranscribe is downloading right now. Please try again when it's done."));
    next();
}

double ModelStore::modelProgress() const {
    const qint64 size = model(downloading()).size;
    return size > 0 ? double(m_arrived) / double(size) : 0;
}

void ModelStore::report(qint64 arrived) {
    m_arrived = arrived;
    m_progress = m_total > 0 ? double(m_done + arrived) / double(m_total) : 0;
    emit progressed(m_progress);
}

void ModelStore::next() {
    if (m_queue.isEmpty()) {
        stop();
        emit changed();
        emit finished();
        return;
    }
    emit changed();

    const ModelFile model = this->model(m_queue.first());
    m_part.setFileName(path(model.key) + ".part");
    if (!m_part.open(QIODevice::WriteOnly | QIODevice::Append))
        return fail(m_part.errorString());
    if (m_part.size() > model.size)
        m_part.resize(0);
    if (m_part.size() == model.size)
        return verify();
    if (QStorageInfo(m_directory).bytesAvailable() < model.size - m_part.size())
        return fail(tr("There isn't enough free space for the speech model."));
    report(m_part.size());

    QNetworkRequest request(model.url);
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
        if (m_part.write(data) != data.size())
            return fail(m_part.errorString());
        report(m_part.pos());
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return fail(reply->errorString());
        verify();
    });
}

// Hashing close to a gigabyte takes seconds, so it happens on a thread.
void ModelStore::verify() {
    m_part.close();
    if (m_verifier)
        m_verifier->wait();
    const ModelFile model = this->model(m_queue.first());
    const QString file = path(model.key), part = file + ".part";
    auto matches = std::make_shared<bool>(false);
    m_verifier = QThread::create([part, matches, expected = model.sha256] {
        QFile file(part);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        *matches = file.open(QIODevice::ReadOnly) && hash.addData(&file) && hash.result().toHex() == expected;
    });
    connect(m_verifier, &QThread::finished, this,
            [this, file, part, matches, size = model.size, generation = m_generation, thread = m_verifier] {
                thread->deleteLater();
                if (m_verifier == thread)
                    m_verifier = nullptr;
                if (generation != m_generation)
                    return;
                if (!*matches) {
                    QFile::remove(part);
                    return fail(tr("The downloaded speech model is damaged. Please try again."));
                }
                QFile::remove(file);
                if (!QFile::rename(part, file))
                    return fail(tr("Can't write to the folder %1.").arg(m_directory));
                m_done += size;
                m_queue.removeFirst();
                next();
            });
    m_verifier->start();
}
