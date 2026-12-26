#include "transcriber.h"

#include <memory>
#include <mutex>
#include <vector>

#include <transcribe.h>
#include <transcribe/diarize.h>

#include "audio.h"
#include "sound.h"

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

using Model = std::unique_ptr<transcribe_model, decltype(&transcribe_model_free)>;

Model loadModel(const QString &path, QString *error) {
    transcribe_model *model = nullptr;
    auto status = startEngine();
    if (status == TRANSCRIBE_OK)
        status = transcribe_model_load_file(path.toUtf8().constData(), nullptr, &model);
    if (status != TRANSCRIBE_OK)
        *error = describe(status);
    return Model(model, transcribe_model_free);
}

bool wasCancelled(void *flag) { return static_cast<const std::atomic<bool> *>(flag)->load(); }

void copySamples(const std::vector<qint16> &pcm, qsizetype count, std::vector<float> *samples) {
    samples->assign(pcm.begin(), pcm.begin() + count);
    for (float &sample : *samples)
        sample /= 32768.0f;
}

} // namespace

Transcriber::Result EngineTranscriber::run(const QString &modelPath, Sound &sound, const QString &language,
                                           const std::atomic<bool> &cancel, const Progress &progress) {
    Result result;
    const Model model = loadModel(modelPath, &result.error);
    if (!model)
        return result;

    QByteArray hint;
    transcribe_capabilities capabilities;
    transcribe_capabilities_init(&capabilities);
    if (transcribe_model_get_capabilities(model.get(), &capabilities) == TRANSCRIBE_OK && !language.isEmpty()) {
        for (int i = 0; i < capabilities.n_languages; ++i)
            if (language == QLatin1String(capabilities.languages[i]))
                hint = language.toUtf8();
        // It would write down nonsense in a language it does know. Whisper with
        // its hundred knows it by another code at worst, and detects it.
        if (hint.isEmpty() && capabilities.n_languages > 0 && capabilities.n_languages < 90) {
            result.foreignLanguage = true;
            result.error = describe(TRANSCRIBE_ERR_UNSUPPORTED_LANGUAGE);
            return result;
        }
    }

    transcribe_session *opened = nullptr;
    if (const auto status = transcribe_session_init(model.get(), nullptr, &opened); status != TRANSCRIBE_OK) {
        result.error = describe(status);
        return result;
    }
    const std::unique_ptr<transcribe_session, decltype(&transcribe_session_free)> session(opened, transcribe_session_free);
    transcribe_set_abort_callback(session.get(), wasCancelled, const_cast<std::atomic<bool> *>(&cancel));

    constexpr size_t enough = size_t(longestPiece(kPieceSeconds)) + 1;
    std::vector<qint16> ahead;
    ahead.reserve(enough);
    std::vector<float> samples;
    QList<Word> words;
    qsizetype done = 0;
    do {
        // One sample more than the longest piece tells that this isn't the last.
        sound.read(&ahead, enough - ahead.size());
        if (cancel) {
            result.cancelled = true;
            return result;
        }
        if (!sound.error().isEmpty())
            return result;
        const qsizetype piece = nextPiece(ahead, kPieceSeconds);
        copySamples(ahead, piece, &samples);
        ahead.erase(ahead.begin(), ahead.begin() + piece);

        transcribe_run_params params;
        transcribe_run_params_init(&params);
        params.language = hint.isEmpty() ? nullptr : hint.constData();
        const auto status = transcribe_run(session.get(), samples.data(), int(samples.size()), &params);
        const qint64 offset = qint64(done) * 1000 / kSampleRate;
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
            // Parakeet times every word, but its segments are half a minute
            // long; Whisper times only segments, of a sentence or so.
            for (int i = 0; i < transcribe_n_words(session.get()); ++i) {
                transcribe_word row;
                transcribe_word_init(&row);
                if (transcribe_get_word(session.get(), i, &row) != TRANSCRIBE_OK || !row.text)
                    continue;
                if (const QString text = QString::fromUtf8(row.text).trimmed(); !text.isEmpty())
                    words << Word{offset + row.t0_ms, offset + row.t1_ms, text + ' '};
            }
            for (int i = 0; words.isEmpty() && i < transcribe_n_segments(session.get()); ++i) {
                transcribe_segment row;
                transcribe_segment_init(&row);
                if (transcribe_get_segment(session.get(), i, &row) != TRANSCRIBE_OK || !row.text)
                    continue;
                if (const QString text = QString::fromUtf8(row.text).trimmed(); !text.isEmpty())
                    result.transcript.segments << Segment{offset + row.t0_ms, offset + row.t1_ms, text, 0, {}};
            }
            // What the first piece with speech was in holds for the rest, or a
            // foreign quote could flip the language halfway.
            if (hint.isEmpty() && !(result.transcript.segments.isEmpty() && words.isEmpty()))
                hint = transcribe_detected_language(session.get());
        }
        done += piece;
        progress(done);
    } while (!ahead.empty());
    if (!words.isEmpty())
        result.transcript.segments = sentences(words);
    result.transcript.language = QString::fromUtf8(hint);
    return result;
}

Transcriber::Voices EngineTranscriber::findSpeakers(const QString &modelPath, Sound &sound, const std::atomic<bool> &cancel,
                                                    const Progress &progress) {
    Voices result;
    const Model model = loadModel(modelPath, &result.error);
    if (!model)
        return result;
    transcribe_diarize_session *opened = nullptr;
    auto status = transcribe_diarize_session_init(model.get(), nullptr, &opened);
    const std::unique_ptr<transcribe_diarize_session, decltype(&transcribe_diarize_session_free)> session(
        opened, transcribe_diarize_session_free);
    if (status == TRANSCRIBE_OK) {
        transcribe_diarize_set_abort_callback(session.get(), wasCancelled, const_cast<std::atomic<bool> *>(&cancel));
        status = transcribe_diarize_stream_begin(session.get(), nullptr);
    }

    // As a stream it finds the same voices as in one go, and can say how far it is.
    std::vector<qint16> piece;
    std::vector<float> samples;
    qsizetype done = 0;
    while (status == TRANSCRIBE_OK && !cancel) {
        piece.clear();
        sound.read(&piece, 30 * kSampleRate);
        if (piece.empty() || !sound.error().isEmpty())
            break;
        copySamples(piece, qsizetype(piece.size()), &samples);
        status = transcribe_diarize_stream_feed(session.get(), samples.data(), int(samples.size()));
        done += qsizetype(piece.size());
        progress(done);
    }
    if (status == TRANSCRIBE_OK && !cancel)
        status = transcribe_diarize_stream_flush(session.get());
    if (cancel || status == TRANSCRIBE_ERR_ABORTED) {
        result.cancelled = true;
        return result;
    }
    if (status != TRANSCRIBE_OK) {
        result.error = describe(status);
        return result;
    }
    for (int i = 0; i < transcribe_diarize_n_segments(session.get()); ++i) {
        transcribe_speaker_segment row;
        transcribe_speaker_segment_init(&row);
        if (transcribe_diarize_get_segment(session.get(), i, &row) == TRANSCRIBE_OK && row.speaker_id > 0)
            result.turns << SpeakerTurn{row.t0_ms, row.t1_ms, row.speaker_id};
    }
    return result;
}
