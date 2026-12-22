#pragma once

#include <atomic>
#include <functional>
#include <vector>

#include <QString>

#include "transcript.h"

// Turns speech into text. Abstract so the tests need neither a model nor a GPU.
class Transcriber {
public:
    struct Result {
        Transcript transcript;
        QString error; // empty when it worked or was cancelled
        bool cancelled = false;
    };

    virtual ~Transcriber() = default;

    // Runs on a worker thread and takes as long as it takes. language is a hint,
    // empty to detect it; progress reports 0 to 1; cancel is looked at often.
    virtual Result run(const QString &modelPath, const std::vector<qint16> &pcm, const QString &language,
                       const std::atomic<bool> &cancel, const std::function<void(double)> &progress) = 0;
};

// The real one: transcribe.cpp, on the GPU when there is one it can use.
class EngineTranscriber : public Transcriber {
public:
    Result run(const QString &modelPath, const std::vector<qint16> &pcm, const QString &language,
               const std::atomic<bool> &cancel, const std::function<void(double)> &progress) override;
};
