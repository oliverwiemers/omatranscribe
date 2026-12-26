#include "background.h"

#include <QThread>
#include <utility>

Background::~Background() {
    m_cancel = true;
    if (m_thread)
        m_thread->wait();
    delete m_thread;
}

void Background::start(Work work, std::function<void()> done) {
    m_next = std::move(work);
    m_nextDone = std::move(done);
    if (m_thread)
        m_cancel = true;
    else
        run();
}

void Background::cancel() {
    m_next = {};
    m_cancel = m_thread != nullptr;
}

void Background::run() {
    m_cancel = false;
    m_done = std::move(m_nextDone);
    m_thread = QThread::create([this, work = std::exchange(m_next, {})] { work(m_cancel); });
    connect(m_thread, &QThread::finished, this, [this] {
        m_thread->deleteLater();
        m_thread = nullptr;
        const bool counts = !m_cancel;
        if (m_next)
            run();
        else if (counts)
            // Not from where it is kept: it may start something else, and what
            // it holds isn't needed after that.
            std::exchange(m_done, {})();
    });
    m_thread->start();
}
