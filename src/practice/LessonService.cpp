/** F78 lessons contain authored MIDI, not executable content. Validation precedes publication. */
#include "LessonService.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <engine/LoopContentDetector.h>
#include <common/AppPaths.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <stdexcept>
namespace MusiqueBox {
namespace {
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
juce::var object() { return juce::var(new juce::DynamicObject()); }
void set(juce::var& v, const char* key, const juce::var& value) { v.getDynamicObject()->setProperty(key, value); }
void set(juce::var& v, const char* key, const std::string& value) { set(v, key, juce::var(juce::String(value))); }
void set(juce::var& v, const char* key, const char* value) { set(v, key, juce::var(value)); }
juce::var failure(const std::string& reason) {
    auto out = object(); set(out, "status", "error"); set(out, "reason", reason); return out;
}
bool portable(const juce::String& id) {
    return id.isNotEmpty() && id.length() <= 64 && id.containsOnly("abcdefghijklmnopqrstuvwxyz0123456789-_");
}
double number(const juce::var& v, const char* key, double low, double high) {
    const auto n = v[key]; require(n.isInt() || n.isInt64() || n.isDouble(), "Lesson numeric field missing or invalid");
    double result = n; require(std::isfinite(result) && result >= low && result <= high, "Lesson numeric field outside bounds"); return result;
}
void validateHeader(const juce::var& v, const juce::String& id) {
    require(v.isObject() && (int)v["schema_version"] == 1, "Unsupported lesson schema");
    require(v["id"].toString() == id && portable(v["task_id"].toString()), "Lesson identity/task mismatch");
    require(v["schema_version"].isInt() && v["version"].isInt(), "Lesson versions must be integers");
    number(v, "version", 1, 100000); number(v, "tempo_bpm", 30, 240);
    require(v["order"].isInt(), "Lesson order must be an integer"); number(v, "order", 1, 128);
    require(v["instrument"] == juce::var("piano") || v["instrument"] == juce::var("guitar"), "Unsupported lesson instrument");
    for (auto key : {"title", "explanation", "practice_hint", "assessment_note", "license", "author"})
        require(v[key].isString() && v[key].toString().isNotEmpty() && v[key].toString().length() <= 16000, "Missing lesson text or rights");
    const auto mode = v["assessment"].toString();
    require(mode == "midi_notes" || mode == "monophonic_audio" || mode == "not_assessed", "Unsupported assessment mode");
    require(!v.hasProperty("media") || (v["media"].isArray() && v["media"].size() == 0), "External lesson media is not installed/supported");
}
void readNotes(Lesson& lesson) {
    const auto& v = lesson.data; const double start = number(v, "practice_start_beat", 0, 480);
    const double end = number(v, "practice_end_beat", .25, 480); require(end > start, "Empty practice range");
    require(TempoMap{}.beatsToSecondsSpan(start, end, (double)v["tempo_bpm"]) <= 120, "Lesson exceeds two minute practice limit");
    require(v["events"].isArray() && v["events"].size() > 0 && v["events"].size() <= 512, "Lesson event count outside bounds");
    for (const auto& e : *v["events"].getArray()) {
        MidiNote note; note.id = juce::Uuid().toString().toStdString();
        require(e["note"].isInt(), "Lesson pitch must be an integer MIDI note");
        note.pitch = (int)number(e, "note", 0, 127); note.startBeat = number(e, "beat", start, end);
        note.lengthBeats = number(e, "duration_beats", .01, 64); note.velocity = (float)number(e, "velocity", 0.01, 1);
        require(note.startBeat + note.lengthBeats <= end + .000001, "Lesson note exceeds practice range"); lesson.notes.push_back(note);
    }
}
/** Event-level explanation lets the musician locate a missed or mistimed note. */
juce::var feedbackDetails(const PracticeFeedback& feedback, const std::vector<PracticeEvent>& expected, const PracticeCapture& captured) {
    juce::Array<juce::var> rows;
    for (const auto& item : feedback.details) {
        auto row = object(); set(row, "kind", item.kind); set(row, "offset_seconds", item.offsetSeconds);
        if (item.expectedIndex >= 0) {
            const auto& event = expected[(size_t)item.expectedIndex];
            set(row, "expected_note", event.midiNote); set(row, "expected_seconds", event.onsetSeconds);
        }
        if (item.observedIndex >= 0) {
            const auto& event = captured.events[(size_t)item.observedIndex];
            if (event.midiNote >= 0) set(row, "played_note", event.midiNote);
            set(row, "played_seconds", event.onsetSeconds);
        }
        rows.add(row);
    }
    return rows;
}
}
juce::File lessonDirectory() { return LoopContentDetector::assetsDirectory().getChildFile("lessons"); }
bool loadLesson(const juce::String& id, Lesson& out, std::string& error, const juce::File& directory) {
    try {
        require(portable(id), "Invalid lesson ID"); const auto file = directory.getChildFile(id + ".json");
        require(file.existsAsFile() && file.getSize() <= 128 * 1024, "Lesson missing or incomplete installation");
        Lesson candidate; require(juce::JSON::parse(file.loadFileAsString(), candidate.data).wasOk(), "Malformed lesson JSON");
        validateHeader(candidate.data, id); readNotes(candidate); out = std::move(candidate); error.clear(); return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
juce::var lessonCatalogue(const juce::File& directory) {
    auto out = object(); juce::Array<juce::var> lessons, errors;
    try {
        const auto files = directory.findChildFiles(juce::File::findFiles, false, "*.json");
        require(files.size() <= 128, "Lesson catalogue exceeds 128 files");
        for (const auto& file : files) {
            Lesson lesson; std::string error;
            if (loadLesson(file.getFileNameWithoutExtension(), lesson, error, directory)) lessons.add(lesson.data);
            else errors.add(file.getFileName() + ": " + error);
        }
        std::sort(lessons.begin(), lessons.end(), [](const juce::var& a, const juce::var& b) {
            const auto first = a["instrument"].toString(), second = b["instrument"].toString();
            if (first != second) return first == "piano";
            if ((int)a["order"] != (int)b["order"]) return (int)a["order"] < (int)b["order"];
            return a["id"].toString() < b["id"].toString();
        });
        set(out, "status", lessons.isEmpty() ? "unavailable" : "ok"); set(out, "lessons", lessons); set(out, "errors", errors); return out;
    } catch (const std::exception& e) { return failure(e.what()); }
}
juce::var assessLesson(const Lesson& lesson, const PracticeCapture& capture, double bpm, const PracticeSettings& settings) {
    if (!std::isfinite(bpm) || bpm < 30 || bpm > 240) return failure("Practice tempo outside 30–240 BPM");
    std::vector<PracticeEvent> expected;
    for (const auto& note : lesson.notes) expected.push_back({note.pitch, TempoMap{}.beatsToSecondsSpan((double)lesson.data["practice_start_beat"], note.startBeat, bpm)});
    auto input = capture; if (lesson.data["assessment"].toString() == "not_assessed") input.polyphonic = true;
    const auto result = comparePractice(expected, input, settings); auto out = object();
    for (auto key : {"id", "version", "task_id", "assessment"}) set(out, key, lesson.data[key]);
    set(out, "status", result.status); set(out, "reason", result.reason); set(out, "tempo_bpm", bpm);
    set(out, "timing_tolerance_seconds", settings.timingToleranceSeconds); set(out, "input_compensation_seconds", settings.inputCompensationSeconds);
    set(out, "pitch_tolerance_cents", settings.pitchToleranceCents); set(out, "minimum_confidence", settings.minConfidence);
    set(out, "matched", result.matched); set(out, "early", result.early); set(out, "late", result.late);
    set(out, "missed", result.missed); set(out, "extra", result.extra); set(out, "uncertain", result.uncertain);
    set(out, "events", feedbackDetails(result, expected, input));
    return out;
}
juce::var lessonHistory() {
    try {
        auto file = toccoApplicationDataDirectory().getChildFile("practice-history.json");
        if (!file.existsAsFile()) return juce::Array<juce::var>();
        require(file.getSize() <= 1024 * 1024, "Practice history exceeds limit"); juce::var data;
        require(juce::JSON::parse(file.loadFileAsString(), data).wasOk() && data.isArray(), "Practice history is malformed; reset explicitly to remove it"); return data;
    } catch (const std::exception& e) { return failure(e.what()); }
}
juce::var assessLessonAudio(const Lesson& lesson, const juce::File& file, double bpm, const PracticeSettings& settings,
    bool monophonicConfirmed, const std::function<bool()>& cancelled) {
    if (!monophonicConfirmed) { PracticeCapture capture; capture.polyphonic = true; return assessLesson(lesson,capture,bpm,settings); }
    try {
        require(lesson.data["assessment"].toString() == "monophonic_audio", "This lesson does not assess guitar audio");
        require(file.existsAsFile() && file.getSize() <= 48 * 1024 * 1024, "Practice audio missing or exceeds 48 MiB");
        juce::AudioFormatManager formats; MusiqueBox::registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        require(reader != nullptr, "Unsupported practice audio");
        require(reader->numChannels == 1, "Use a mono recording of isolated guitar notes; stereo/polyphonic input not assessed");
        require(reader->sampleRate >= 8000 && reader->sampleRate <= 96000 && reader->lengthInSamples > 0
            && reader->lengthInSamples <= reader->sampleRate * 120, "Practice audio exceeds supported rate or two minute limit");
        juce::AudioBuffer<float> buffer(1, (int)reader->lengthInSamples);
        require(reader->read(&buffer, 0, buffer.getNumSamples(), 0, true, false), "Practice audio could not be decoded");
        return assessLesson(lesson, detectPracticeAudio(buffer.getReadPointer(0), buffer.getNumSamples(), reader->sampleRate,cancelled), bpm, settings);
    } catch (const std::exception& e) { return failure(e.what()); }
}
bool PracticeHistoryCommand::execute(ProjectState&) {
    result_ = changeLessonHistory(summary_, erase_);
    if (result_["status"].toString() == "error") { mErrorMsg = result_["reason"].toString().toStdString(); return false; }
    return true;
}
juce::var changeLessonHistory(const juce::var& summary, bool erase) {
    try {
        auto file = toccoApplicationDataDirectory().getChildFile("practice-history.json");
        if (erase) { require(!file.existsAsFile() || file.deleteFile(), "Could not delete practice history"); return object(); }
        require(summary.isObject() && portable(summary["id"].toString()) && summary.hasProperty("tempo_bpm"), "Invalid practice summary");
        auto data = lessonHistory(); require(data.isArray(), "Repair or reset malformed practice history before saving");
        auto entry = object();
        for (auto key : {"id", "version", "task_id", "assessment", "status", "reason", "tempo_bpm", "timing_tolerance_seconds",
                         "input_compensation_seconds", "pitch_tolerance_cents", "minimum_confidence", "matched", "early", "late", "missed", "extra", "uncertain"})
        {
            const auto value = summary[key];
            require(!value.isObject() && !value.isArray() && value.toString().length() <= 1024, "Practice summary must contain bounded scalar fields");
            set(entry, key, value);
        }
        set(entry, "saved_at", juce::Time::getCurrentTime().toISO8601(true));
        data.getArray()->add(entry); while (data.size() > 200) data.getArray()->remove(0);
        require(file.getParentDirectory().createDirectory().wasOk(), "Cannot create practice history folder");
        juce::TemporaryFile temporary(file); require(temporary.getFile().replaceWithText(juce::JSON::toString(data)), "Cannot stage practice history");
        require(temporary.overwriteTargetFileWithTemporary(), "Cannot publish practice history"); return data;
    } catch (const std::exception& e) { return failure(e.what()); }
}
bool OpenLessonCommand::execute(ProjectState& project) {
    if (lesson_.notes.empty()) { mErrorMsg = "Lesson has no validated musical material"; return false; }
    if (id_.empty()) {
        id_ = juce::Uuid().toString().toStdString();
        track_.id = id_; track_.name = "Lesson: " + lesson_.data["title"].toString().toStdString();
        Region region; region.id = juce::Uuid().toString().toStdString(); region.name = track_.name;
        region.lengthBeats = (double)lesson_.data["practice_end_beat"]; region.midiNotes = lesson_.notes;
        for (auto& note : region.midiNotes) note.id = juce::Uuid().toString().toStdString();
        track_.regions.push_back(region);
    }
    project.tracks.push_back(track_); return true;
}
bool OpenLessonCommand::undo(ProjectState& project) {
    auto it = std::find_if(project.tracks.begin(), project.tracks.end(), [this](const auto& track) { return track.id == id_; });
    if (it == project.tracks.end()) return false; project.tracks.erase(it); return true;
}
}
