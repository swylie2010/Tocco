/**
 * WordsReading.h -- Hearing H2: the words of a recorded vocal, read by an offline speech reader.
 *
 * WHY: an AI cannot hear a vocal's words, and the second go at Sowily's song showed the words matter.
 * whisper.cpp can read them, but (Sowily's research, plan section 6a) it can also INVENT words. So:
 *   - the speech model is downloaded only when the person chooses a size (binding rule 4), and each
 *     download is checked against a SHA-256 pinned here before it is used;
 *   - the reading is read-only and says, in its first lines, that it was read by a machine, that a
 *     doubtful word may be invented, and which stretches were never read (no voice detected);
 *   - doubtful words are marked "(?)" so the AI confirms them with the person instead of using them.
 *
 * How the parts fit: `speechModels()` is the catalogue. `installedSpeechModel()` finds the largest
 * model already on disk. `enqueueSpeechModelInstall` downloads one (a job). `enqueueWordsReading`
 * runs ToccoWordsWorker on a take (a job) and turns its answer into text with `wordsText`.
 */
#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {
struct ProjectState; struct Job;

/** One speech model a person can choose to install. */
struct SpeechModel {
    std::string name;      // "small.en"
    std::string sizeText;  // "488 MB", said to the person before they choose
    juce::int64 bytes = 0;
    std::string sha256;    // the download is refused unless it matches
    std::string goodFor;   // one plain line about speed and accuracy
};

/** The four English models, smallest first. Sizes and SHA-256 from Hugging Face ggerganov/whisper.cpp. */
const std::vector<SpeechModel>& speechModels();

/** Where downloaded models are kept: <Tocco data>/speech-models. Not created here. */
juce::File speechModelDirectory();

/** The file a model is kept in. */
juce::File speechModelFile(const SpeechModel& model);

/** The largest installed model whose size matches the catalogue, or nullptr when none is. */
const SpeechModel* installedSpeechModel();

/** "" when `file` is exactly `model` (size and SHA-256); otherwise the reason, in words. Reads the whole file. */
std::string speechModelProblem(const juce::File& file, const SpeechModel& model);

/** The helper program and the voice detector that ship beside Tocco. */
juce::File wordsWorkerFile();
juce::File voiceDetectorFile();

/** Input: the helper's answer (JSON text), the take's name and the model used. Output: plain text
 *  an AI can quote, each line tied to a time. Side effects: none. */
std::string wordsText(const std::string& answerJson, const std::string& takeLabel, const std::string& modelName);

/** Downloads `modelName` by the person's choice. Refuses an unknown name. Job kind "speech_model_install". */
std::string enqueueSpeechModelInstall(const std::string& modelName, std::function<void(const Job&)> completion,
                                      std::string& error);

/** Reads the words of one take, read-only. Refuses, naming what to do, when no model is installed.
 *  Job kind "words_read". */
std::string enqueueWordsReading(const ProjectState& project, const std::string& regionId, const std::string& takeId,
                                std::function<void(const Job&)> completion, std::string& error);

/** Who put a recording's words into the song (H2 part 2). Each door names itself; the caller never writes the line. */
enum class WordsDoor { PersonInWindow, PersonFromSpeechReader, AiFromThePerson, AiFromSpeechReader };

/** The source line stored with a recording's words: who, how, and the date. For a speech-reader source it names the
 *  reader installed now and the take. Output example: "Typed or corrected by the person in Tocco's Words window, 2026-11-08." */
std::string recordingWordsSource(WordsDoor door, const std::string& takeId);

/** Just the words of a finished reading (the text `wordsText` writes), one line per voiced stretch, with the (?)
 *  marks kept so the person sees what to correct. "" when the reading heard no words. */
std::string wordsOfReading(const std::string& readingText);

} // namespace MusiqueBox
