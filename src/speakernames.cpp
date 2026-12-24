#include "speakernames.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace {

const QString kGap = QStringLiteral("\n\n");

// What introduces a speaker at the start of a paragraph or subtitle.
struct Label {
    QString name;
    QString time; // "[00:00:00] ", or nothing
    QString rest;
};

bool readLabel(const QString &block, TranscriptFormat format, Label *label) {
    static const QRegularExpression markdown("^\\*\\*([^*\\n]+)\\*\\*(?: (\\[[\\d:]+\\]))?\\n");
    static const QRegularExpression text("^(?:(\\[[\\d:]+\\]) )?([^:\\n]{1,80}): ");
    static const QRegularExpression subtitle("^(\\d+\\n[^\\n]*-->[^\\n]*\\n)([^:\\n]{1,80}):[ \\n]");
    const QRegularExpression &pattern = format == TranscriptFormat::Markdown ? markdown
                                        : format == TranscriptFormat::Text   ? text
                                                                             : subtitle;
    const QRegularExpressionMatch match = pattern.match(block);
    if (!match.hasMatch())
        return false;
    const bool nameFirst = format == TranscriptFormat::Markdown;
    label->name = match.captured(nameFirst ? 1 : 2);
    label->time = match.captured(nameFirst ? 2 : 1);
    if (format != TranscriptFormat::Subtitles && !label->time.isEmpty())
        label->time += ' ';
    label->rest = block.mid(match.capturedLength());
    return true;
}

QString withLabel(const Label &label, TranscriptFormat format) {
    if (format == TranscriptFormat::Markdown)
        return "**" + label.name + "**" + (label.time.isEmpty() ? "" : ' ' + label.time.trimmed()) + '\n' + label.rest;
    return label.time + label.name + ": " + label.rest;
}

// The names listed under "speakers:" at the top of a Markdown transcript: the
// position of the first line, and that after the last.
QStringList listedNames(const QString &markdown, qsizetype *from = nullptr, qsizetype *to = nullptr) {
    static const QRegularExpression list("\\nspeakers:\\n((?:  - [^\\n]*\\n)+)");
    const qsizetype end = markdown.startsWith("---\n") ? markdown.indexOf("\n---\n", 3) : -1;
    const QRegularExpressionMatch match = list.match(markdown.left(end + 1));
    QStringList names;
    if (!match.hasMatch())
        return names;
    for (const QString &line : match.captured(1).split('\n', Qt::SkipEmptyParts)) {
        const QString value = line.mid(4).trimmed();
        // As the app writes it, or as someone may have by hand.
        const QJsonArray parsed = QJsonDocument::fromJson('[' + value.toUtf8() + ']').array();
        names << (parsed.isEmpty() ? value : parsed.first().toString());
    }
    if (from)
        *from = match.capturedStart(1);
    if (to)
        *to = match.capturedEnd(1);
    return names;
}

} // namespace

bool formatOf(const QString &path, TranscriptFormat *format) {
    const QString ending = QFileInfo(path).suffix().toLower();
    for (const TranscriptFormat each : kTranscriptFormats) {
        if (ending == fileEnding(each)) {
            *format = each;
            return true;
        }
    }
    return false;
}

QStringList speakersIn(const QString &markdown) { return listedNames(markdown); }

QList<Voice> voicesIn(const QString &markdown) {
    constexpr qsizetype telling = 40;
    static const QRegularExpression time("^\\[[\\d:]+\\] ");
    QList<Voice> voices;
    qsizetype end = 0;
    for (const QString &name : listedNames(markdown, nullptr, &end))
        voices << Voice{name, 0, {}};
    if (voices.isEmpty())
        return voices;
    Voice *speaking = nullptr;
    const qsizetype body = markdown.indexOf("\n---\n", end - 1);
    for (const QString &block : markdown.mid(body + 5).split(kGap)) {
        QString said = block;
        Label label;
        if (block.trimmed().startsWith("## ")) {
            speaking = nullptr;
            continue;
        }
        if (readLabel(block.startsWith('\n') ? block.mid(1) : block, TranscriptFormat::Markdown, &label)) {
            const auto voice = std::find_if(voices.begin(), voices.end(), [&](const Voice &each) { return each.name == label.name; });
            speaking = voice == voices.end() ? nullptr : &*voice;
            said = label.rest;
        }
        if (!speaking)
            continue;
        said = said.remove(time).simplified();
        speaking->talk += said.size();
        // The first that is long enough to know someone by, or else the longest.
        if (speaking->sample.size() < telling && said.size() > speaking->sample.size())
            speaking->sample = said.left(200);
    }
    return voices;
}

int mainVoice(const QList<Voice> &voices) {
    int most = -1;
    for (int i = 0; i < voices.size(); ++i)
        if (most < 0 || voices[i].talk > voices[most].talk)
            most = i;
    for (int i = 0; i < voices.size(); ++i)
        if (i != most && voices[i].talk * 2 > voices[most].talk)
            return -1;
    return most;
}

bool isUnnamed(const QString &name) {
    static const QRegularExpression numbered("^\\S+ \\d{1,2}$");
    return numbered.match(name).hasMatch();
}

QString nameMainVoice(const QStringList &paths, const QString &name, bool *named) {
    *named = false;
    QString markdown;
    if (paths.isEmpty() || !paths.first().endsWith(".md"))
        return {};
    if (const QString problem = readText(paths.first(), &markdown); !problem.isEmpty())
        return problem;
    const QList<Voice> voices = voicesIn(markdown);
    const int main = mainVoice(voices);
    QStringList names;
    for (const Voice &voice : voices)
        names << voice.name;
    // Someone else in there who has the name is a sign that this isn't them.
    if (main < 0 || !isUnnamed(names[main]) || names.contains(cleanName(name)) || cleanName(name).isEmpty())
        return {};
    const QString problem = SpeakerNames(paths, names).rename(main, name);
    *named = problem.isEmpty();
    return problem;
}

QString cleanName(const QString &name) {
    static const QRegularExpression marks("[*:\\[\\]\\\\`\\x{0}-\\x{1f}\\x{7f}]");
    return QString(name).replace(marks, " ").simplified().left(60).trimmed();
}

QString renameSpeakers(const QString &text, TranscriptFormat format, const QHash<QString, QString> &names,
                       QSet<QString> *found) {
    const QStringList targets = names.values();
    QString source = text;
    if (format == TranscriptFormat::Markdown) {
        qsizetype from = 0, to = 0;
        QString list;
        QSet<QString> listed;
        for (const QString &name : listedNames(text, &from, &to)) {
            if (found && names.contains(name))
                *found << name;
            const QString now = names.value(name, name);
            if (!listed.contains(now))
                list += "  - " + quoted(now) + '\n';
            listed << now;
        }
        source.replace(from, to - from, list);
    }

    QStringList result;
    QString speaker; // who talks as the text goes on
    for (const QString &block : source.split(kGap)) {
        const bool heading = format == TranscriptFormat::Markdown ? block.startsWith("## ")
                                                                  : format == TranscriptFormat::Text && block.startsWith('\n');
        Label label;
        if (heading)
            speaker.clear();
        if (heading || !readLabel(block, format, &label)) {
            result << block;
            continue;
        }
        if (found && names.contains(label.name))
            *found << label.name;
        label.name = names.value(label.name, label.name);
        const bool goesOn = label.name == speaker && targets.contains(speaker);
        speaker = label.name;
        if (!goesOn) {
            result << withLabel(label, format);
        } else if (format == TranscriptFormat::Subtitles) {
            result << label.time + label.rest;
        } else if (const QString before = result.last(); !endsSentence(before) || before.size() + label.rest.size() < 400) {
            // Two short turns that are now one read better as one paragraph.
            result.last() += ' ' + label.rest;
        } else {
            result << label.time + label.rest;
        }
    }
    return result.join(kGap);
}

SpeakerNames::SpeakerNames(const QStringList &paths, const QStringList &names)
    : m_defaults(names), m_base(names), m_names(names) {
    for (const QString &path : paths) {
        QString text;
        // One that can't be read now is reported when it is to be changed.
        readText(path, &text);
        m_files << File{path, text, text};
    }
}

QString SpeakerNames::rename(int index, const QString &name) {
    if (index < 0 || index >= m_names.size())
        return {};
    QStringList now;
    bool edited = false;
    for (const File &file : std::as_const(m_files)) {
        QString text;
        if (const QString problem = readText(file.path, &text); !problem.isEmpty())
            return problem;
        edited |= text != file.written;
        now << text;
    }
    // Someone worked on the files since. What they hold now is what counts from
    // here on, including who was merged.
    if (edited) {
        for (qsizetype i = 0; i < m_files.size(); ++i)
            m_files[i].base = m_files[i].written = now[i];
        m_base = m_names;
    }

    QStringList names = m_names;
    names[index] = cleanName(name).isEmpty() ? m_defaults[index] : cleanName(name);
    QHash<QString, QString> changes;
    changes.insert(m_base[index], names[index]);
    for (qsizetype i = 0; i < names.size(); ++i) {
        if (!changes.contains(m_base[i]))
            changes.insert(m_base[i], names[i]);
        names[i] = changes.value(m_base[i]);
    }

    for (File &file : m_files) {
        TranscriptFormat format;
        if (!formatOf(file.path, &format))
            continue;
        const QString text = renameSpeakers(file.base, format, changes);
        if (const QString problem = writeText(file.path, text); !problem.isEmpty())
            return problem;
        file.written = text;
    }
    m_names = names;
    return {};
}

QString readText(const QString &path, QString *text) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return file.errorString();
    *text = QString::fromUtf8(file.readAll());
    return {};
}

QString writeText(const QString &path, const QString &text) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const QByteArray bytes = text.toUtf8();
    const bool written = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
    return written ? QString() : file.errorString();
}
