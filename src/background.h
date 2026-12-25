#pragma once

#include <QObject>
#include <atomic>
#include <functional>
#include <memory>

class QThread;

// Work on a thread beside the window, one thing at a time. Only the latest
// counts: what is still at work then is told to stop, and never heard of again.
class Background : public QObject {
    Q_OBJECT

public:
    using Work = std::function<void(const std::atomic<bool> &cancel)>;

    using QObject::QObject;
    ~Background() override;

    // Calls done here once the work is.
    void start(Work work, std::function<void()> done);
    void cancel();
    bool running() const { return m_thread && !m_cancel; }

private:
    void run();

    QThread *m_thread = nullptr;
    std::atomic<bool> m_cancel{false};
    Work m_next;
    std::function<void()> m_done, m_nextDone;
};
