#include "transcriber.h"

#include <memory>
#include <mutex>

#include <transcribe.h>

#include "audio.h"

namespace {

// The engine reports no progress and can't stop inside a pass, so it gets the
// audio in pieces of a few minutes: seconds of work on a GPU.
constexpr int kPieceSeconds = 180;

transcribe_status startEngine() {
    static std::once_flag once;
    static transcribe_status status = TRANSCRIBE_OK;
    std::call_once(once, [] {
        if (!qEnvironmentVariableIsSet("OMATRANSCRIBE_DEBUG"))
            transcribe_log_set(nullptr, nullptr);
        status = transcribe_init_backends_default();
    });
    return status;
}

QString describe(transcribe_status status) { return QString::fromUtf8(transcribe_status_string(status)); }

} // namespace

Transcriber::Result EngineTranscriber::run(const QString &modelPath, const std::vector<qint16> &pcm,
                                           const QString &language, const std::atomic<bool> &cancel,
                                           const std::function<void(double)> &progress) {
    Result result;
    if (const auto status = startEngine(); status != TRANSCRIBE_OK) {
        result.error = describe(status);
        return result;
    }

    transcribe_model *loaded = nullptr;
    if (const auto status = transcribe_model_load_file(modelPath.toUtf8().constData(), nullptr, &loaded);
        status != TRANSCRIBE_OK) {
        result.error = describe(status);
        return result;
    }
    const std::unique_ptr<transcribe_model, decltype(&transcribe_model_free)> model(loaded, transcribe_model_free);

    transcribe_session *opened = nullptr;
    if (const auto status = transcribe_session_init(model.get(), nullptr, &opened); status != TRANSCRIBE_OK) {
        result.error = describe(status);
        return result;
    }
    const std::unique_ptr<transcribe_session, decltype(&transcribe_session_free)> session(opened, transcribe_session_free);
    transcribe_set_abort_callback(
        session.get(), [](void *flag) { return static_cast<const std::atomic<bool> *>(flag)->load(); },
        const_cast<std::atomic<bool> *>(&cancel));

    // A language the model doesn't know would fail the run; it detects instead.
    QByteArray hint;
    transcribe_capabilities capabilities;
    transcribe_capabilities_init(&capabilities);
    if (transcribe_model_get_capabilities(model.get(), &capabilities) == TRANSCRIBE_OK)
        for (int i = 0; i < capabilities.n_languages; ++i)
            if (language == QLatin1String(capabilities.languages[i]))
                hint = language.toUtf8();

    const QList<qsizetype> cuts = quietCuts(pcm, kPieceSeconds);
    std::vector<float> samples;
    for (qsizetype piece = 0; piece + 1 < cuts.size(); ++piece) {
        if (cancel) {
            result.cancelled = true;
            return result;
        }
        samples.assign(pcm.begin() + cuts[piece], pcm.begin() + cuts[piece + 1]);
        for (float &sample : samples)
            sample /= 32768.0f;

        transcribe_run_params params;
        transcribe_run_params_init(&params);
        params.language = hint.isEmpty() ? nullptr : hint.constData();
        const auto status = transcribe_run(session.get(), samples.data(), int(samples.size()), &params);
        const qint64 offset = qint64(cuts[piece]) * 1000 / kSampleRate;
        if (status == TRANSCRIBE_ERR_ABORTED) {
            result.cancelled = true;
            return result;
        }
        // These two still carry the text up to where the model lost its way.
        if (status == TRANSCRIBE_ERR_OUTPUT_TRUNCATED || status == TRANSCRIBE_ERR_OUTPUT_REPETITION) {
            result.transcript.gapsMs << offset;
        } else if (status != TRANSCRIBE_OK && status != TRANSCRIBE_ERR_INPUT_TOO_SHORT) {
            result.error = describe(status);
            return result;
        }

        if (status != TRANSCRIBE_ERR_INPUT_TOO_SHORT) {
            for (int i = 0; i < transcribe_n_segments(session.get()); ++i) {
                transcribe_segment row;
                transcribe_segment_init(&row);
                if (transcribe_get_segment(session.get(), i, &row) != TRANSCRIBE_OK || !row.text)
                    continue;
                if (const QString text = QString::fromUtf8(row.text).trimmed(); !text.isEmpty())
                    result.transcript.segments << Segment{offset + row.t0_ms, offset + row.t1_ms, text};
            }
            // What the first piece with speech was in holds for the rest, or a
            // foreign quote could flip the language halfway.
            if (hint.isEmpty() && !result.transcript.segments.isEmpty())
                hint = transcribe_detected_language(session.get());
        }
        progress(double(cuts[piece + 1]) / double(cuts.last()));
    }
    result.transcript.language = QString::fromUtf8(hint);
    return result;
}
