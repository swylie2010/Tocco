/**
 * WordsReading.cpp -- the speech-model catalogue, its download, and the words job (Hearing H2).
 *
 * See WordsReading.h for why. Order of trust: a download is written to "<name>.part", checked for
 * size and SHA-256, and only then renamed into place, so a half or wrong file is never used. The
 * words job copies what it needs on the message thread, then runs ToccoWordsWorker as a separate
 * program and polls it, so Cancel always works and a crash there leaves the song untouched.
 */
#include <state/WordsReading.h>

#include <common/AppPaths.h>
#include <engine/JobQueue.h>
#include <state/PathUtils.h>
#include <state/StateModels.h>

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <regex>
#include <sstream>
#include <thread>

namespace MusiqueBox {
namespace {
constexpr double kDoubtful = 0.5;            // below this confidence a word is marked "(?)": Claude's choice
constexpr int kReadingDeadlineMinutes = 60;  // a 20-minute take on the largest model, on a slow computer

/** "1:07.4" for seconds, rounded to the tenth. */
std::string clockText(double sec) {
    const long tenths = std::lround(std::max(0.0, sec) * 10), whole = tenths / 10;
    std::ostringstream out;
    out << whole / 60 << ":" << (whole % 60 < 10 ? "0" : "") << whole % 60 << "." << tenths % 10;
    return out.str();
}

/** The audio file and id of the take to read, or false + `error`. */
bool wordsSource(const ProjectState& song, const std::string& regionId, const std::string& takeId,
                 juce::File& file, std::string& takeLabel, std::string& error) {
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions) {
            if (region.id != regionId) continue;
            if (region.type != RegionType::Audio) { error = "Region " + regionId + " is not recorded audio; it has no words to read."; return false; }
            const auto id = takeId.empty() ? region.activeTakeId : takeId;
            std::string ref = id.empty() ? region.fileReference : "";
            for (const auto& take : region.takes) if (take.takeId == id) ref = take.fileReference;
            if (ref.empty()) { error = "Take " + id + " is not in region " + regionId + "."; return false; }
            file = resolveAssetPath(ref, song);
            takeLabel = id.empty() ? region.id : id;
            if (!file.existsAsFile()) { error = "The audio file of take " + takeLabel + " is missing."; return false; }
            return true;
        }
    error = "There is no region " + regionId + ".";
    return false;
}

/** Copies `in` to `out` in pieces, reporting progress against `expected` bytes. False on cancel or a short read. */
bool copyWithProgress(juce::InputStream& in, juce::OutputStream& out, juce::int64 expected,
                      const std::function<bool()>& cancelled, const std::function<void(float)>& progress) {
    std::vector<char> piece(1 << 20);
    juce::int64 done = 0;
    while (!in.isExhausted()) {
        if (cancelled()) return false;
        const int got = in.read(piece.data(), static_cast<int>(piece.size()));
        if (got < 0) return false;
        if (got == 0) break;
        if (!out.write(piece.data(), static_cast<size_t>(got))) return false;
        done += got;
        progress(0.02f + 0.88f * static_cast<float>(std::min<double>(1.0, static_cast<double>(done) / expected)));
    }
    return true;
}

/** Runs the helper and waits for it, honouring Cancel and a deadline. "" when it finished. */
std::string runWorker(const juce::StringArray& args, const juce::File& progressFile,
                      const std::function<bool()>& cancelled, const std::function<void(float)>& progress) {
    juce::ChildProcess child;
    // No output pipe (flags 0): the answer comes back in a file. A pipe nobody reads fills up, and a helper that then
    // prints would freeze until the one-hour limit. Without one, anything it prints is simply dropped.
    if (!child.start(args, 0)) return "The words reader could not be started.";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(kReadingDeadlineMinutes);
    while (child.isRunning()) {
        if (cancelled()) { child.kill(); return "Cancelled."; }
        if (std::chrono::steady_clock::now() > deadline) { child.kill(); return "The words reader took over an hour and was stopped."; }
        const int percent = progressFile.loadFileAsString().getIntValue();
        progress(0.05f + 0.9f * static_cast<float>(juce::jlimit(0, 100, percent)) / 100.0f);
        child.waitForProcessToFinish(250);
    }
    return "";
}

/** Lines of words, one per voiced part, each with its start and end. */
void wordLines(const juce::var& words, const juce::var& voiced, std::ostringstream& out) {
    const auto* parts = voiced.getArray();
    const auto* list = words.getArray();
    if (!parts || !list) return;
    for (const auto& part : *parts) {
        const double from = part["start"], to = part["end"];
        std::string line;
        for (const auto& w : *list) {
            const double at = w["start"];
            if (at < from - 0.05 || at > to) continue;
            line += (line.empty() ? "" : " ") + w["text"].toString().toStdString() + (static_cast<double>(w["p"]) < kDoubtful ? " (?)" : "");
        }
        if (!line.empty()) out << clockText(from) << " to " << clockText(to) << ": " << line << "\n";
    }
}

/** Stretches of the take where no voice was detected, so nothing there was read. */
std::string notRead(const juce::var& voiced, double seconds) {
    std::ostringstream out;
    double at = 0;
    auto gap = [&](double from, double to) { if (to - from >= 1.0) out << (out.tellp() > 0 ? ", " : "") << clockText(from) << " to " << clockText(to); };
    if (const auto* parts = voiced.getArray())
        for (const auto& part : *parts) { gap(at, part["start"]); at = part["end"]; }
    gap(at, seconds);
    return out.str();
}
} // namespace

const std::vector<SpeechModel>& speechModels() {
    static const std::vector<SpeechModel> models{
        {"tiny.en", "78 MB", 77704715, "921e4cf8686fdd993dcd081a5da5b6c365bfde1162e72b08d75ac75289920b1f",
         "fastest; often mishears sung words"},
        {"base.en", "148 MB", 147964211, "a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002",
         "fast; fine for clear speech"},
        {"small.en", "488 MB", 487614201, "c6138d6d58ecc8322097e0f987c32f1be8bb0a18532a3f88f734d1bbf9c41e5d",
         "a few minutes for a song; a fair choice for singing"},
        {"medium.en", "1.5 GB", 1533774781, "cc37e93478338ec7700281a7ac30a10128929eb8f427dda2e865faa8f6da4356",
         "slowest; hears singing best (the size that read Sowily's song in N37)"},
    };
    return models;
}

juce::File speechModelDirectory() { return toccoApplicationDataDirectory().getChildFile("speech-models"); }

juce::File speechModelFile(const SpeechModel& model) {
    return speechModelDirectory().getChildFile("ggml-" + juce::String(model.name) + ".bin");
}

const SpeechModel* installedSpeechModel() {
    const auto& models = speechModels();
    for (auto it = models.rbegin(); it != models.rend(); ++it)
        if (speechModelFile(*it).getSize() == it->bytes) return &*it;   // size only: the hash was checked at install
    return nullptr;
}

std::string speechModelProblem(const juce::File& file, const SpeechModel& model) {
    if (!file.existsAsFile()) return "The file is missing.";
    if (file.getSize() != model.bytes)
        return "The file is " + std::to_string(file.getSize()) + " bytes; " + model.name + " is " + std::to_string(model.bytes) + ".";
    if (juce::SHA256(file).toHexString().toStdString() != model.sha256)
        return "The file's SHA-256 does not match " + model.name + "'s; it is not the expected model.";
    return "";
}

juce::File wordsWorkerFile() {
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ToccoWordsWorker.exe");
}

juce::File voiceDetectorFile() {
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ggml-silero-v6.2.0.bin");
}

std::string wordsText(const std::string& answerJson, const std::string& takeLabel, const std::string& modelName) {
    const auto answer = juce::JSON::parse(juce::String(answerJson));
    if (!static_cast<bool>(answer["success"]))
        return "The words of take " + takeLabel + " could not be read: " + answer["error"].toString().toStdString();
    std::ostringstream out;
    out << "Words of take " << takeLabel << ", read by the speech reader (" << modelName << "), not by a person. It can "
        << "mishear, and it can invent a word that was never sung. Words marked (?) are ones it was unsure of: confirm "
        << "them with the person before using them. Nothing here changes the song; once the person agrees on the "
        << "words, set_recording_words puts them in (undoable).\n";
    const auto gaps = notRead(answer["voiced"], answer["seconds"]);
    if (!gaps.empty()) out << "Not read (no voice detected there): " << gaps << ".\n";
    std::ostringstream lines;
    wordLines(answer["words"], answer["voiced"], lines);
    out << (lines.str().empty() ? "No words were heard.\n" : "\n" + lines.str());
    return out.str();
}

std::string enqueueSpeechModelInstall(const std::string& modelName, std::function<void(const Job&)> completion,
                                      std::string& error) {
    const auto& models = speechModels();
    const auto found = std::find_if(models.begin(), models.end(), [&](const SpeechModel& m) { return m.name == modelName; });
    if (found == models.end()) { error = "There is no speech model called " + modelName + "."; return {}; }
    const SpeechModel model = *found;
    return JobQueue::getSharedJobQueue().enqueue("speech_model_install", "Install speech reader (" + model.name + ", " + model.sizeText + ")", 2,
        [model](auto cancelled, auto progress, std::string& failure, std::string& output) {
            const auto final = speechModelFile(model), part = final.getSiblingFile(final.getFileName() + ".part");
            if (!final.getParentDirectory().createDirectory()) { failure = "Cannot create the speech-model folder."; return false; }
            const juce::URL url("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-" + juce::String(model.name) + ".bin");
            auto in = url.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                                                .withConnectionTimeoutMs(20000).withNumRedirectsToFollow(5));
            if (!in) { failure = "Could not reach Hugging Face to download the speech reader. Check the internet connection."; return false; }
            part.deleteFile();
            bool copied = false;
            { juce::FileOutputStream out(part); copied = out.openedOk() && copyWithProgress(*in, out, model.bytes, cancelled, progress) && (out.flush(), out.getStatus().wasOk()); }
            if (!copied) { part.deleteFile(); failure = cancelled() ? "Cancelled; nothing was installed." : "The download stopped part way; nothing was installed."; return false; }
            progress(0.92f);
            const auto problem = speechModelProblem(part, model);
            if (!problem.empty()) { part.deleteFile(); failure = "The download was refused: " + problem + " Nothing was installed."; return false; }
            if (!part.moveFileTo(final)) { part.deleteFile(); failure = "The checked download could not be put in place."; return false; }
            output = "Installed the speech reader " + model.name + " (" + model.sizeText + "), checked by SHA-256.";
            progress(1); return true;
        }, std::move(completion));
}

std::string enqueueWordsReading(const ProjectState& project, const std::string& regionId, const std::string& takeId,
                                std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    juce::File audio; std::string label;
    if (!wordsSource(project, regionId, takeId, audio, label, error)) return {};
    const auto* model = installedSpeechModel();
    if (!model) {
        error = "No speech reader is installed, so Tocco cannot read words yet. The person can install one from Help > "
                "Install Speech Reader (78 MB to 1.5 GB, their choice), or an AI can ask with ask_to_install_speech_reader.";
        return {};
    }
    const auto worker = wordsWorkerFile(), voice = voiceDetectorFile();
    if (!worker.existsAsFile() || !voice.existsAsFile()) { error = "The words reader is missing from this installation; reinstall Tocco."; return {}; }
    const juce::StringArray args{worker.getFullPathName(), audio.getFullPathName(), speechModelFile(*model).getFullPathName(), voice.getFullPathName()};
    const std::string modelName = model->name;
    return JobQueue::getSharedJobQueue().enqueue("words_read", "Read words: " + label, 2,
        [args, audio, label, modelName](auto cancelled, auto progress, std::string& failure, std::string& output) {
            const auto answer = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_words", ".json");
            const juce::File progressFile = answer.getFullPathName() + ".progress";
            auto run = args; run.add(answer.getFullPathName());
            failure = runWorker(run, progressFile, cancelled, progress);
            const auto json = answer.loadFileAsString().toStdString();
            answer.deleteFile(); progressFile.deleteFile();
            if (!failure.empty()) return false;
            if (json.empty()) { failure = "The words reader stopped without an answer."; return false; }
            output = wordsText(json, label, modelName) + "\nSource: take " + label + ", sha256 " + juce::SHA256(audio).toHexString().toStdString() + ".\n";
            progress(1); return true;
        }, std::move(completion));
}

std::string recordingWordsSource(WordsDoor door, const std::string& takeId) {
    const auto today = juce::Time::getCurrentTime().formatted("%Y-%m-%d").toStdString();
    const std::string take = takeId.empty() ? "the recording" : "take " + takeId;
    switch (door) {
        case WordsDoor::PersonInWindow:
            return "Typed or corrected by the person in Tocco's Words window, " + today + ".";
        case WordsDoor::PersonFromSpeechReader: {
            const auto* model = installedSpeechModel();
            return "Read from " + take + " by the speech reader (" + (model ? model->name : std::string("none installed now"))
                   + "), then corrected by the person in Tocco's Words window, " + today + ".";
        }
        case WordsDoor::AiFromThePerson:
            return "Given by the person to an AI, which put them in over MCP, " + today + ".";
        case WordsDoor::AiFromSpeechReader: {
            const auto* model = installedSpeechModel();
            // Says "checked with the person" because the tool requires it; Tocco cannot see that check happen.
            return "Read from " + take + " by the speech reader (" + (model ? model->name : std::string("none installed now"))
                   + "), then checked with the person by an AI, which put them in over MCP, " + today + ".";
        }
    }
    return "Source unknown, " + today + ".";
}

std::string wordsOfReading(const std::string& readingText) {
    // A words line is "m:ss.t to m:ss.t: words" (wordLines above). Every other line is a note about the reading.
    static const std::regex line(R"(^\d+:\d\d\.\d to \d+:\d\d\.\d: (.+)$)");
    std::istringstream in(readingText);
    std::string out;
    for (std::string row; std::getline(in, row);) {
        std::smatch m;
        if (std::regex_match(row, m, line)) out += (out.empty() ? "" : "\n") + m[1].str();
    }
    return out;
}

} // namespace MusiqueBox
