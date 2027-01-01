#include "sound.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef Q_OS_MACOS
#include <libproc.h>
#endif

#include "audio.h"

#ifdef Q_OS_MACOS
extern "C" char **environ;
#endif

namespace {

constexpr size_t kBlock = 1 << 17; // samples, 8 seconds
constexpr size_t kBlocksAhead = 24;
// Up to this much stays for the second time, which spares a short recording
// another ffmpeg.
constexpr qsizetype kKept = 240 * kSampleRate;

QString systemError(int number) { return QString::fromLocal8Bit(std::strerror(number)); }

// A pipe that no program started meanwhile gets to keep open.
bool openPipe(int ends[2]) {
#ifdef Q_OS_MACOS
    // There is no pipe2() here. What QProcess starts is told to close all it
    // doesn't need, see command.cpp.
    if (::pipe(ends) != 0)
        return false;
    ::fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    return true;
#else
    return ::pipe2(ends, O_CLOEXEC) == 0;
#endif
}

} // namespace

Sound::Sound(const QString &ffmpeg, const QString &media, qint64 durationMs)
    : m_ffmpeg(ffmpeg), m_media(media), m_durationMs(durationMs), m_file(media) {}

Sound::~Sound() { close(); }

void Sound::open() {
    close();
    std::unique_lock lock(m_mutex);
    m_closing = false;
    m_block = m_offset = 0;
    if (m_stopped || (m_total >= 0 && m_total <= kKept))
        return;
    m_blocks.clear();
    m_loaded = 0;
    m_ended = m_allLoaded = false;
    m_error.clear();
    // If it can't be opened, ffmpeg will say why.
    if (!m_file.isOpen() && m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        m_fileSize = m_file.size();
    int out = -1, errors = -1;
    m_error = launch(&out, &errors);
    if (!m_error.isEmpty()) {
        m_ended = true;
        return;
    }
    m_loader = std::thread(&Sound::load, this, out, errors);
    m_moved.wait(lock, [this] { return m_stopped || m_ended || !m_blocks.empty(); });
}

// Not a QProcess: that belongs to a thread with an event loop, and takes in all
// it is sent.
QString Sound::launch(int *out, int *errors) {
    int sound[2], text[2];
    if (!openPipe(sound))
        return systemError(errno);
    if (!openPipe(text)) {
        const int problem = errno;
        ::close(sound[0]);
        ::close(sound[1]);
        return systemError(problem);
    }

    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, sound[1], 1);
    posix_spawn_file_actions_adddup2(&files, text[1], 2);
    // The second time it may have been moved. By its name otherwise, since
    // ffmpeg also goes by the ending.
    QByteArray media = QFile::encodeName(m_media);
    struct stat held, named;
    if (m_total >= 0 && m_file.isOpen() && ::fstat(m_file.handle(), &held) == 0
        && (::stat(media.constData(), &named) != 0 || named.st_ino != held.st_ino || named.st_dev != held.st_dev)) {
#ifdef Q_OS_MACOS
        // Here /dev/fd shares the position with us, and a dup2() of a
        // descriptor onto its own number doesn't hand it on.
        ::lseek(m_file.handle(), 0, SEEK_SET);
        posix_spawn_file_actions_addinherit_np(&files, m_file.handle());
        media = "/dev/fd/" + QByteArray::number(m_file.handle());
#else
        posix_spawn_file_actions_adddup2(&files, m_file.handle(), 3);
        media = "/proc/self/fd/3";
#endif
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    // A session of its own: Ctrl+C in a terminal reaches the app alone.
    short flags = POSIX_SPAWN_SETSID;
#ifdef Q_OS_MACOS
    // Or it could inherit a pipe that Qt is just making, and keep it open.
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attributes, flags);

    QList<QByteArray> arguments{QFile::encodeName(m_ffmpeg), "-nostdin", "-v", "error", "-i", media, "-map", "0:a:0", "-ac", "1",
                                "-ar", QByteArray::number(kSampleRate), "-f", "s16le", "-"};
    std::vector<char *> pointers;
    for (QByteArray &argument : arguments)
        pointers.push_back(argument.data());
    pointers.push_back(nullptr);
    pid_t pid = 0;
    const int problem = ::posix_spawnp(&pid, pointers[0], &files, &attributes, pointers.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attributes);
    ::close(sound[1]);
    ::close(text[1]);
    if (problem != 0) {
        ::close(sound[0]);
        ::close(text[0]);
        return systemError(problem);
    }
    m_pid = pid;
    *out = sound[0];
    *errors = text[0];
    return {};
}

void Sound::load(int out, int errors) {
    pollfd pipes[]{{out, POLLIN, 0}, {errors, POLLIN, 0}};
    std::vector<qint16> block(kBlock);
    constexpr size_t blockBytes = kBlock * sizeof(qint16);
    size_t filled = 0; // bytes
    QByteArray said;
    // Both at once: ffmpeg would stop at a full pipe of complaints, too.
    while (pipes[0].fd >= 0 || pipes[1].fd >= 0) {
        if (::poll(pipes, 2, -1) < 0)
            continue; // interrupted
        if (pipes[1].revents) {
            char text[4096];
            const ssize_t count = ::read(errors, text, sizeof text);
            if (count > 0)
                said = (said + QByteArray(text, count)).right(sizeof text); // only the last line counts
            else if (count == 0 || errno != EINTR)
                pipes[1].fd = -1;
        }
        if (pipes[0].revents) {
            const ssize_t count = ::read(out, reinterpret_cast<char *>(block.data()) + filled, blockBytes - filled);
            if (count > 0)
                filled += size_t(count);
            else if (count == 0 || errno != EINTR)
                pipes[0].fd = -1;
            if (filled < blockBytes && pipes[0].fd >= 0)
                continue;
            block.resize(filled / sizeof(qint16));
            queue(std::move(block), pipes[0].fd < 0);
            block = std::vector<qint16>(kBlock);
            filled = 0;
        }
    }
    ::close(out);
    ::close(errors);

    // Its number stays taken until the lock is held, so nobody signals another.
    siginfo_t info{};
    while (::waitid(P_PID, id_t(m_pid), &info, WEXITED | WNOWAIT) != 0 && errno == EINTR) {}
    said = said.trimmed();
    QString problem;
    if (info.si_code != CLD_EXITED || info.si_status != 0) {
        problem = QString::fromUtf8(said).section('\n', -1);
        if (problem.isEmpty())
            problem = info.si_code == CLD_EXITED ? QString("ffmpeg: exit code %1").arg(info.si_status)
                                                 : "ffmpeg: " + QString::fromLocal8Bit(::strsignal(info.si_status));
    } else {
        problem = fileProblem(!said.isEmpty());
    }
    const std::lock_guard lock(m_mutex);
    ::waitpid(m_pid, nullptr, 0);
    m_pid = 0;
    if (!halted()) {
        if (problem.isEmpty() && m_loaded < m_total)
            problem = tr("The file has changed in the meantime.");
        m_error = problem;
        if (problem.isEmpty() && m_total < 0)
            m_total = m_loaded;
        m_ended = true;
    }
    m_moved.notify_all();
}

void Sound::queue(std::vector<qint16> samples, bool last) {
    std::unique_lock lock(m_mutex);
    m_moved.wait(lock, [this] { return halted() || m_blocks.size() - m_block < kBlocksAhead; });
    if (halted())
        return;
    m_loaded += qsizetype(samples.size());
    m_allLoaded = last;
    if (!samples.empty())
        m_blocks.push_back(std::move(samples));
    m_moved.notify_all();
}

// ffmpeg takes a file that can't be read any further for one that ends there,
// and is content. It reads for as long as the model works, so a drive that is
// unplugged meanwhile would leave half a transcript that looks whole.
QString Sound::fileProblem(bool complained) {
    if (!m_file.isOpen())
        return {};
    if (m_file.size() < m_fileSize)
        return tr("The file has changed in the meantime.");
    // It complains about damaged files as well, which are to be transcribed as
    // far as they go. Those can be read.
    if (!complained || !m_file.seek(0))
        return {};
    std::vector<char> piece(1 << 20);
    for (;;) {
        const qint64 count = m_file.read(piece.data(), qint64(piece.size()));
        if (count < 0)
            return m_file.errorString();
        const std::lock_guard lock(m_mutex);
        if (count == 0 || halted())
            return {};
    }
}

void Sound::read(std::vector<qint16> *to, size_t count) {
    std::unique_lock lock(m_mutex);
    while (count > 0) {
        m_moved.wait(lock, [this] { return halted() || m_ended || m_block < m_blocks.size(); });
        if (halted() || m_block == m_blocks.size())
            return;
        const std::vector<qint16> &block = m_blocks[m_block];
        const size_t part = std::min(count, block.size() - m_offset);
        to->insert(to->end(), block.begin() + qsizetype(m_offset), block.begin() + qsizetype(m_offset + part));
        count -= part;
        m_offset += part;
        if (m_offset < block.size())
            continue;
        m_offset = 0;
        ++m_block;
        if (m_loaded > kKept) {
            m_blocks.erase(m_blocks.begin(), m_blocks.begin() + qsizetype(m_block));
            m_block = 0;
        }
        m_moved.notify_all();
    }
}

QString Sound::error() const {
    const std::lock_guard lock(m_mutex);
    return m_error;
}

double Sound::fraction(qsizetype samples) const {
    const std::lock_guard lock(m_mutex);
    double total = double(m_allLoaded ? m_loaded : m_total);
    if (total < 0) {
        total = double(m_durationMs) * kSampleRate / 1000;
        // Recordings from a browser don't know how long they are, and one that
        // was cut off still says how long it was.
        const double guessed = guessedTotal();
#ifdef Q_OS_MACOS
        // A position in the file says too little to doubt the length: where the
        // sound lies behind the picture, it is far along from the start.
        const bool tooLong = false;
#else
        const bool tooLong = guessed > 0 && total > 2 * guessed;
#endif
        if (total < double(m_loaded) || tooLong)
            total = guessed;
        if (total <= 0)
            return -1;
    }
    return total > 0 ? std::min(1.0, double(samples) / total) : 1;
}

// From how much of the file ffmpeg took for what it has given so far.
double Sound::guessedTotal() const {
    if (m_pid <= 0 || m_fileSize <= 0)
        return -1;
    const double taken = double(bytesTaken());
    return taken > 0 ? double(m_loaded) * std::max(1.0, double(m_fileSize) / taken) : -1;
}

#ifdef Q_OS_MACOS
// A Mac doesn't count what a program has read, but tells how far it is in each
// file it has open.
qint64 Sound::bytesTaken() const {
    struct stat held;
    if (!m_file.isOpen() || ::fstat(m_file.handle(), &held) != 0)
        return 0;
    proc_fdinfo open[64];
    const int size = ::proc_pidinfo(m_pid, PROC_PIDLISTFDS, 0, open, sizeof open);
    for (int i = 0; i < size / int(sizeof *open); ++i) {
        vnode_fdinfo file;
        if (open[i].proc_fdtype == PROX_FDTYPE_VNODE
            && ::proc_pidfdinfo(m_pid, open[i].proc_fd, PROC_PIDFDVNODEINFO, &file, sizeof file) == int(sizeof file)
            && file.pvi.vi_stat.vst_ino == held.st_ino && file.pvi.vi_stat.vst_dev == uint32_t(held.st_dev))
            return file.pfi.fi_offset;
    }
    return 0;
}
#else
qint64 Sound::bytesTaken() const {
    QFile counts(QString("/proc/%1/io").arg(m_pid));
    if (!counts.open(QIODevice::ReadOnly))
        return 0;
    return counts.readLine().mid(int(std::strlen("rchar: "))).trimmed().toLongLong();
}
#endif

void Sound::stop() {
    const std::lock_guard lock(m_mutex);
    m_stopped = true;
    m_moved.notify_all();
}

void Sound::close() {
    if (!m_loader.joinable())
        return;
    {
        const std::lock_guard lock(m_mutex);
        m_closing = true;
        if (m_pid > 0)
            ::kill(-m_pid, SIGKILL);
        m_moved.notify_all();
    }
    m_loader.join();
}
