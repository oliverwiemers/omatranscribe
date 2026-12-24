#pragma once

#include <atomic>
#include <functional>
#include <vector>

#include <QString>

#include "transcript.h"

// Turns speech into text and hears who is talking. Abstract so the tests need
// neither a model nor a GPU.
//
// Both run on a worker thread and take as long as they take. progress reports
// 0 to 1; cancel is looked at often.
class Transcriber {
public:
    struct Result {
        Transcript transcript;
        QString error; // empty when it worked or was cancelled
        bool cancelled = false;
        // The model was never taught the language it was told to expect.
        bool foreignLanguage = false;
    };
    struct Voices {
        QList<SpeakerTurn> turns;
        QString error;
        bool cancelled = false;
    };
    using Progress = std::function<void(double)>;

    virtual ~Transcriber() = default;

    // language is a hint, empty to detect it.
    virtual Result run(const QString &modelPath, const std::vector<qint16> &pcm, const QString &language,
                       const std::atomic<bool> &cancel, const Progress &progress) = 0;
    virtual Voices findSpeakers(const QString &modelPath, const std::vector<qint16> &pcm, const std::atomic<bool> &cancel,
                                const Progress &progress) = 0;
};

// The real one: transcribe.cpp, on the GPU when there is one it can use.
class EngineTranscriber : public Transcriber {
public:
    Result run(const QString &modelPath, const std::vector<qint16> &pcm, const QString &language,
               const std::atomic<bool> &cancel, const Progress &progress) override;
    Voices findSpeakers(const QString &modelPath, const std::vector<qint16> &pcm, const std::atomic<bool> &cancel,
                        const Progress &progress) override;
};
