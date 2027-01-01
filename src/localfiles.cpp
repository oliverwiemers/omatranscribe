#include "localfiles.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QUrl>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

QString localPath(const QString &text) {
    const QString path = text.trimmed();
    if (path.startsWith("file:/"))
        return QDir::cleanPath(QUrl(path).toLocalFile());
    if (path == "~" || path.startsWith("~/"))
        return QDir::cleanPath(QDir::homePath() + path.mid(1));
    return path.startsWith('/') ? QDir::cleanPath(path) : QString();
}

QString sourceIn(const QString &argument) {
    if (const QString path = localPath(argument); !path.isEmpty())
        return path;
    if (!argument.isEmpty() && QFileInfo::exists(argument))
        return QDir::cleanPath(QFileInfo(argument).absoluteFilePath());
    return normalizedUrl(argument);
}

QString shortPath(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

namespace {

QString shortHash(const QCryptographicHash &hash) { return QString::fromLatin1(hash.result().toHex().left(10)); }

// Only a real file: opening a pipe waits for someone to write to it, and a
// device may never end.
bool openFile(const QString &path, QFile *file) {
    if (!QFileInfo(path).isFile())
        return false;
    // Doesn't wait either should it have become a pipe just now.
    const int descriptor = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (descriptor < 0)
        return false;
    if (file->open(descriptor, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return true;
    ::close(descriptor);
    return false;
}

QString contentId(QFile &file) {
    // Pieces from all over it: a film would take seconds to read as a whole,
    // and the tracks of one recording can begin and end in the same silence.
    constexpr qint64 piece = 1 << 16;
    constexpr int pieces = 16;
    const qint64 size = file.size();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArray::number(size) + '\n');
    if (size <= piece * pieces) {
        hash.addData(file.readAll());
    } else {
        for (int i = 0; i < pieces; ++i) {
            file.seek((size - piece) / (pieces - 1) * i);
            hash.addData(file.read(piece));
        }
    }
    return shortHash(hash);
}

} // namespace

QString contentId(const QString &path) {
    QFile file;
    return openFile(path, &file) ? contentId(file) : QString();
}

QString folderId(const QString &path) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(path.toUtf8());
    return shortHash(hash);
}

bool looksLikeMedia(const QString &path) {
    // Not "ts": a folder with those is more likely one of source code.
    static const QStringList endings{"3gp", "aac", "ac3", "aif", "aiff", "amr", "avi",  "caf",  "flac", "flv", "m2ts", "m4a",  "m4b", "m4v",
                                     "mka", "mkv", "mov", "mp3", "mp4",  "mpeg", "mpg", "mts", "oga",  "ogg",  "ogv", "opus", "wav",  "webm", "wma", "wmv"};
    return endings.contains(QFileInfo(path).suffix().toLower());
}

QStringList ffprobeArguments(const QString &path) {
    return {"-v", "error", "-show_entries", "format=duration:stream=codec_type:chapter=start_time:chapter_tags=title", "-of", "json", path};
}

namespace {

VideoInfo named(const QString &path) {
    VideoInfo file;
    file.title = QFileInfo(path).completeBaseName().simplified();
    if (file.title.isEmpty())
        file.title = QFileInfo(path).fileName();
    file.url = path;
    return file;
}

} // namespace

Probe readFileProbe(const QByteArray &json, const QString &path) {
    Probe probe;
    VideoInfo &file = probe.video;
    file = named(path);
    file.id = contentId(path);

    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonArray streams = root.value("streams").toArray();
    if (streams.isEmpty() || file.id.isEmpty())
        return probe;
    probe.problem = Probe::Silent;
    for (const QJsonValue &stream : streams)
        if (stream.toObject().value("codec_type") == "audio")
            probe.problem = Probe::None;
    file.durationMs = qint64(root.value("format").toObject().value("duration").toString().toDouble() * 1000);
    for (const QJsonValue &value : root.value("chapters").toArray()) {
        const QJsonObject chapter = value.toObject();
        const QString title = chapter.value("tags").toObject().value("title").toString().simplified();
        if (!title.isEmpty())
            file.chapters << Chapter{qint64(chapter.value("start_time").toString().toDouble() * 1000), title};
    }
    return probe;
}

namespace {

QString avformatName() {
#ifdef Q_OS_MACOS
    // Homebrew's folder isn't one that is searched by itself. The links in its
    // lib stay when ffmpeg gets a new revision.
    for (const char *folder : {"/opt/homebrew/lib", "/usr/local/lib", OMATRANSCRIBE_LIBAV_DIR}) {
        const QString path = QString::fromUtf8(folder) + "/libavformat";
        if (QFileInfo::exists(path + QString(".%1.dylib").arg(LIBAVFORMAT_VERSION_MAJOR)))
            return path;
    }
#endif
    return "avformat";
}

// The libraries ffprobe is made of. Loaded when the first file is read: they
// bring so many others that the app would take twice as long to start.
struct Libav {
    QLibrary library{avformatName(), LIBAVFORMAT_VERSION_MAJOR};
    bool isThere = true;

    template <typename Function> Function find(const char *name) {
        const auto function = reinterpret_cast<Function>(library.resolve(name));
        isThere = isThere && function;
        return function;
    }
    // Those of libavcodec and libavutil are found through it, too.
#define FROM_LIBAV(name) decltype(&::name) name = find<decltype(&::name)>(#name)
    FROM_LIBAV(av_dict_free);
    FROM_LIBAV(av_dict_get);
    FROM_LIBAV(av_dict_set);
    FROM_LIBAV(av_free);
    FROM_LIBAV(av_log_set_level);
    FROM_LIBAV(av_malloc);
    FROM_LIBAV(av_rescale_q);
    FROM_LIBAV(avcodec_alloc_context3);
    FROM_LIBAV(avcodec_find_decoder);
    FROM_LIBAV(avcodec_free_context);
    FROM_LIBAV(avcodec_open2);
    FROM_LIBAV(avcodec_parameters_to_context);
    FROM_LIBAV(avformat_alloc_context);
    FROM_LIBAV(avformat_close_input);
    FROM_LIBAV(avformat_find_stream_info);
    FROM_LIBAV(avformat_open_input);
    FROM_LIBAV(avio_alloc_context);
    FROM_LIBAV(avio_context_free);
#undef FROM_LIBAV

    Libav() {
        // They would write about broken files to the terminal.
        if (isThere)
            av_log_set_level(AV_LOG_QUIET);
    }
};

const Libav &libav() {
    static const Libav loaded;
    return loaded;
}

struct Source {
    int descriptor;
    const std::atomic<bool> &cancelled;
};

int readSource(void *opaque, uint8_t *to, int size) {
    const auto *source = static_cast<const Source *>(opaque);
    if (source->cancelled)
        return AVERROR_EXIT;
    ssize_t got;
    do
        got = ::read(source->descriptor, to, size_t(size));
    while (got < 0 && errno == EINTR);
    return got < 0 ? AVERROR(errno) : got == 0 ? AVERROR_EOF : int(got);
}

int64_t seekSource(void *opaque, int64_t to, int whence) {
    const int descriptor = static_cast<const Source *>(opaque)->descriptor;
    if (whence & AVSEEK_SIZE) {
        struct stat about;
        return ::fstat(descriptor, &about) < 0 ? AVERROR(errno) : about.st_size;
    }
    const off_t at = ::lseek(descriptor, to, whence & ~AVSEEK_FORCE);
    return at < 0 ? AVERROR(errno) : at;
}

int isCancelled(void *opaque) { return static_cast<const Source *>(opaque)->cancelled; }

int openNothing(AVFormatContext *, AVIOContext **, const char *, int, AVDictionary **) { return AVERROR(EPERM); }

struct FreeInput {
    void operator()(AVIOContext *input) const {
        libav().av_free(input->buffer);
        libav().avio_context_free(&input);
    }
    void operator()(AVFormatContext *format) const { libav().avformat_close_input(&format); }
    void operator()(AVCodecContext *decoder) const { libav().avcodec_free_context(&decoder); }
};

// ffprobe has nothing to say about a file with a stream it knows but can't
// decode, like one whose header is broken.
bool canDecode(const AVStream *stream) {
    const AVCodec *codec = libav().avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec)
        return true;
    const std::unique_ptr<AVCodecContext, FreeInput> decoder(libav().avcodec_alloc_context3(codec));
    if (!decoder || libav().avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0)
        return false;
    decoder->pkt_timebase = stream->time_base;
    return libav().avcodec_open2(decoder.get(), codec, nullptr) >= 0;
}

// Cut to the millisecond as readFileProbe() does with what ffprobe prints.
qint64 milliseconds(int64_t microseconds) { return qint64(double(microseconds) / AV_TIME_BASE * 1000); }

} // namespace

bool canReadFiles() { return libav().isThere; }

Probe readFile(const QString &path, const std::atomic<bool> &cancelled) {
    Probe probe;
    VideoInfo &file = probe.video;
    file = named(path);
    QFile opened;
    if (!openFile(path, &opened))
        return probe;
    file.id = contentId(opened);
    if (!canReadFiles())
        return probe;

    Source source{opened.handle(), cancelled};
    if (::lseek(source.descriptor, 0, SEEK_SET) != 0)
        return probe;
    constexpr int bufferSize = 1 << 15;
    auto *buffer = static_cast<unsigned char *>(libav().av_malloc(bufferSize));
    const std::unique_ptr<AVIOContext, FreeInput> input(
        buffer ? libav().avio_alloc_context(buffer, bufferSize, 0, &source, readSource, nullptr, seekSource) : nullptr);
    if (!input) {
        libav().av_free(buffer);
        return probe;
    }
    AVFormatContext *context = libav().avformat_alloc_context();
    if (!context)
        return probe;
    context->pb = input.get();
    context->interrupt_callback = {isCancelled, &source};
    // The file is open, so there is nothing else to be opened: not what a
    // playlist names, be it on this machine or on the network.
    context->io_open = openNothing;
    AVDictionary *options = nullptr;
    libav().av_dict_set(&options, "protocol_whitelist", "none", 0);
    // As ffprobe has it. How much is looked at is left as it is there, too.
    libav().av_dict_set(&options, "scan_all_pmts", "1", 0);
    // The name counts when the content leaves it open what it is.
    const int isOpen = libav().avformat_open_input(&context, QFile::encodeName(path).constData(), nullptr, &options);
    libav().av_dict_free(&options);
    if (isOpen < 0)
        return probe; // and context is gone
    const std::unique_ptr<AVFormatContext, FreeInput> format(context);
    if (libav().avformat_find_stream_info(context, nullptr) < 0 || context->nb_streams == 0)
        return probe;

    bool hasSound = false;
    for (unsigned i = 0; i < context->nb_streams; ++i) {
        if (!canDecode(context->streams[i]))
            return probe;
        hasSound = hasSound || context->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO;
    }
    probe.problem = hasSound ? Probe::None : Probe::Silent;
    if (context->duration != AV_NOPTS_VALUE)
        file.durationMs = milliseconds(context->duration);
    for (unsigned i = 0; i < context->nb_chapters; ++i) {
        const AVChapter *chapter = context->chapters[i];
        const AVDictionaryEntry *tag = libav().av_dict_get(chapter->metadata, "title", nullptr, AV_DICT_MATCH_CASE);
        const QString title = tag ? QString::fromUtf8(tag->value).simplified() : QString();
        if (!title.isEmpty())
            file.chapters << Chapter{chapter->start == AV_NOPTS_VALUE ? 0 : milliseconds(libav().av_rescale_q(chapter->start, chapter->time_base, AV_TIME_BASE_Q)), title};
    }
    return probe;
}
