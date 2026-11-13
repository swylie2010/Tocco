/**
 * WordsWorkerMain.cpp -- ToccoWordsWorker, the helper program that reads sung or spoken words.
 *
 * WHY (Hearing H2): an AI cannot hear the words of a vocal. whisper.cpp (MIT, offline) can read
 * them, but it needs a model of up to 1.5 GB and minutes of full CPU. Running it here, in its own
 * program, keeps that out of the song window: if this crashes or is stopped, the song is untouched.
 *
 * Whisper's known fault is inventing words over silence, music or held notes (Sowily's research,
 * plan section 6a). So this program: (1) reads only where voice detection hears a voice, (2) turns
 * off the non-speech tokens and the "carry on from the last sentence" context that feed repeats,
 * and (3) reports each word's confidence, so the caller can mark doubtful words for the person.
 *
 * How the parts fit: Tocco runs
 *     ToccoWordsWorker <audio file> <speech model> <voice model> <answer.json>
 * This reads the audio with JUCE, mixes it to mono at 16 kHz (what Whisper expects), runs Whisper,
 * and writes words with start/end seconds and confidence to <answer.json>. It writes its progress
 * (0-100) to <answer.json>.progress so Tocco can show it is working. Exit 0 = answer written.
 * Nothing here touches a song; it reads one audio file and writes one answer file.
 */
#include <common/ToccoAudioFormats.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <whisper.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr int kWhisperRate = WHISPER_SAMPLE_RATE;   // 16 kHz: the only rate Whisper reads

/** Writes {"success": false, "error": ...} so Tocco can say what went wrong. Returns `code`. */
int fail(const juce::File& answer, const juce::String& why, int code) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("success", false);
    o->setProperty("error", why);
    answer.replaceWithText(juce::JSON::toString(juce::var(o.get()), true));
    return code;
}

/** Input: an audio file. Output: its sound as mono 16 kHz samples, or empty + `error`. */
std::vector<float> readMono16k(const juce::File& file, juce::String& error) {
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader || reader->sampleRate <= 0 || reader->lengthInSamples <= 0) { error = "The audio file cannot be read."; return {}; }
    const auto length = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, static_cast<juce::int64>(reader->sampleRate * 20 * 60)));
    juce::AudioBuffer<float> source(static_cast<int>(reader->numChannels), length);
    if (!reader->read(&source, 0, length, 0, true, true)) { error = "The audio file stopped part way through."; return {}; }
    // Mono: the average of the channels, so a voice panned to one side is not halved away.
    std::vector<float> mono(static_cast<size_t>(length), 0.0f);
    for (int c = 0; c < source.getNumChannels(); ++c)
        for (int i = 0; i < length; ++i) mono[static_cast<size_t>(i)] += source.getSample(c, i) / source.getNumChannels();
    const double ratio = reader->sampleRate / kWhisperRate;
    // Whole output samples only: the last one would need input past the end of the file.
    std::vector<float> out(static_cast<size_t>(std::floor((length - 1) / ratio)));
    juce::LagrangeInterpolator resampler;
    // R38 N46: process() returns how many INPUT samples it used, not how many it made. Resizing the
    // output to that number padded a 48 kHz take with silence to three times its length ("Not read:
    // 4:35.3 to 13:55.6" for a 4:39 take), and Whisper read the silence too. The output is exactly
    // the size asked for, so it is kept as it is.
    resampler.process(ratio, mono.data(), out.data(), static_cast<int>(out.size()), length, 0);
    return out;
}

/** The settings that matter for honesty: read only voiced parts, and give no extra context. */
whisper_full_params readingParams(const char* voiceModel) {
    auto p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    p.language = "en";
    p.translate = false;
    p.token_timestamps = true;      // a time for each word, so each can be tied to a moment
    p.suppress_nst = true;          // no "[Music]"-style tokens, a common invented line
    p.no_context = true;            // no carrying the last sentence forward, which feeds repeats
    p.print_progress = false; p.print_realtime = false; p.print_timestamps = false; p.print_special = false;
    p.n_threads = std::max(1, static_cast<int>(std::thread::hardware_concurrency()) / 2);   // leave room for the song window
    p.vad = true;                   // read only where a voice is detected: no silence to invent over
    p.vad_model_path = voiceModel;
    p.vad_params = whisper_vad_default_params();
    // Progress goes to "<answer>.progress" (a number 0-100), so Tocco can show it is working
    // without ever waiting on this program's output.
    p.progress_callback = [](whisper_context*, whisper_state*, int percent, void* file) {
        static_cast<const juce::File*>(file)->replaceWithText(juce::String(percent));
    };
    return p;
}

/** One word: its text, start and end in seconds, and its lowest token confidence. */
juce::var word(const juce::String& text, double start, double end, double p) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("text", text.trim()); o->setProperty("start", start); o->setProperty("end", end); o->setProperty("p", p);
    return juce::var(o.get());
}

/** Where voice detection heard a voice, in seconds: the parts that were read at all. */
std::vector<std::pair<double, double>> voicedSpans(whisper_context* ctx) {
    std::vector<std::pair<double, double>> spans;
    for (int i = 0; i < whisper_full_n_vad_segments(ctx); ++i)
        spans.push_back({whisper_full_get_vad_segment_t0(ctx, i) / 100.0, whisper_full_get_vad_segment_t1(ctx, i) / 100.0});
    return spans;
}

/** A word cannot last past the voiced part it started in. whisper.cpp snaps a word that touches a
 *  skipped gap to the gap's far edge (seen 2026-11-07: "dog" read as 2.5-11.6 s across 9 s of
 *  silence), which would tie the word to a moment where nothing was sung. */
double clampedEnd(double start, double end, const std::vector<std::pair<double, double>>& voiced) {
    for (const auto& [from, to] : voiced)
        if (start >= from - 0.05 && start <= to) return std::max(start, std::min(end, to));
    return end;
}

/** Joins Whisper's tokens into words. A token starting with a space starts a new word. */
juce::Array<juce::var> collectWords(whisper_context* ctx) {
    juce::Array<juce::var> words;
    const auto voiced = voicedSpans(ctx);
    juce::String text; double start = 0, end = 0, p = 1;
    auto flush = [&] {
        if (text.trim().isNotEmpty()) words.add(word(text, start, clampedEnd(start, end, voiced), p));
        text.clear(); p = 1;
    };
    for (int s = 0; s < whisper_full_n_segments(ctx); ++s)
        for (int t = 0; t < whisper_full_n_tokens(ctx, s); ++t) {
            if (whisper_full_get_token_id(ctx, s, t) >= whisper_token_eot(ctx)) continue;   // timestamps and markers, not words
            const juce::String piece = juce::String::fromUTF8(whisper_full_get_token_text(ctx, s, t));
            const bool letters = piece.containsAnyOf("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'");
            if (piece.startsWithChar(' ') && letters) flush();
            if (text.isEmpty()) start = whisper_full_get_token_t0(ctx, s, t) / 100.0;   // centiseconds -> seconds
            text += piece;
            end = whisper_full_get_token_t1(ctx, s, t) / 100.0;
            if (letters) p = std::min(p, static_cast<double>(whisper_full_get_token_p(ctx, s, t)));
        }
    flush();
    return words;
}

/** The voiced parts as JSON, so the reading can say which stretches were never read. */
juce::Array<juce::var> voicedParts(whisper_context* ctx) {
    juce::Array<juce::var> parts;
    for (const auto& [from, to] : voicedSpans(ctx)) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("start", from); o->setProperty("end", to);
        parts.add(juce::var(o.get()));
    }
    return parts;
}

/** Runs the reading and writes the answer. Returns the exit code. */
int run(const juce::File& audio, const juce::File& model, const juce::File& voice, const juce::File& answer) {
    juce::String error;
    const auto samples = readMono16k(audio, error);
    if (samples.empty()) return fail(answer, error.isEmpty() ? "The audio file is empty." : error, 3);
    auto cparams = whisper_context_default_params();
    cparams.use_gpu = false;
    std::unique_ptr<whisper_context, decltype(&whisper_free)> ctx(
        whisper_init_from_file_with_params(model.getFullPathName().toRawUTF8(), cparams), &whisper_free);
    if (!ctx) return fail(answer, "The speech model could not be loaded; reinstall it.", 4);
    const auto voicePath = voice.getFullPathName().toStdString();
    const juce::File progress = answer.getFullPathName() + ".progress";
    auto params = readingParams(voicePath.c_str());
    params.progress_callback_user_data = const_cast<juce::File*>(&progress);
    if (whisper_full(ctx.get(), params, samples.data(), static_cast<int>(samples.size())) != 0)
        return fail(answer, "The speech reader failed on this audio.", 5);
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("success", true);
    o->setProperty("seconds", static_cast<double>(samples.size()) / kWhisperRate);
    o->setProperty("words", collectWords(ctx.get()));
    o->setProperty("voiced", voicedParts(ctx.get()));
    return answer.replaceWithText(juce::JSON::toString(juce::var(o.get()), true)) ? 0 : 6;
}
} // namespace

int main(int argc, char** argv) {
    whisper_log_set([](ggml_log_level, const char*, void*) {}, nullptr);   // Whisper's own log is noise to Tocco
    if (argc != 5) { std::fprintf(stderr, "usage: ToccoWordsWorker <audio> <speech model> <voice model> <answer.json>\n"); return 2; }
    const juce::File audio(juce::String::fromUTF8(argv[1])), model(juce::String::fromUTF8(argv[2]));
    const juce::File voice(juce::String::fromUTF8(argv[3])), answer(juce::String::fromUTF8(argv[4]));
    if (!audio.existsAsFile()) return fail(answer, "The audio file is missing.", 3);
    if (!model.existsAsFile()) return fail(answer, "The speech model is not installed.", 4);
    if (!voice.existsAsFile()) return fail(answer, "The voice detector file is missing; reinstall Tocco.", 4);
    try { return run(audio, model, voice, answer); }
    catch (const std::exception& e) { return fail(answer, juce::String("The speech reader stopped: ") + e.what(), 7); }
}
