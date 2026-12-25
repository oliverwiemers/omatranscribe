#pragma once

#include <QVariantList>

#include "background.h"
#include "library.h"

// Puts the transcripts of a list together for the window: how big that gets, and
// then the files.
class Joiner : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int transcripts READ transcripts NOTIFY changed)
    // What to choose from, as { most, tokens, files }: at most so many tokens
    // to a file, or 0 for a single one, how many the biggest one could have, and
    // how many files that takes.
    Q_PROPERTY(QVariantList choices READ choices NOTIFY changed)
    // The names of the files, once they are written.
    Q_PROPERTY(QStringList saved READ saved NOTIFY changed)

public:
    using QObject::QObject;

    bool busy() const { return m_background.running(); }
    int transcripts() const { return m_compilation ? m_compilation->transcripts() : 0; }
    QVariantList choices() const { return m_choices; }
    QStringList saved() const { return m_saved; }

    Q_INVOKABLE void measure(const QString &folder, bool timestamps);
    Q_INVOKABLE void save(double most);

signals:
    void changed();
    void failed(const QString &reason);

private:
    std::shared_ptr<Compilation> m_compilation;
    QVariantList m_choices;
    QStringList m_saved;
    Background m_background;
};
