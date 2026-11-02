/** InstrumentAudition's worker and bounded catalog. See the header for ownership.
 * Reference: -20 dBFS phrase RMS, at least 6 dB sample-peak headroom, gain limited
 * to +6 dB boost; attenuation may go further to protect headroom. Bypass removes
 * correction while retaining the -9 dB audition fader. This keeps relative
 * note/velocity dynamics and leaves source samples and insertion gain untouched.
 */
#include <engine/InstrumentAudition.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <common/SfzDependencies.h>
#include <juce_cryptography/juce_cryptography.h>
#include <engine/PreviewSources.h>
#include <state/UserPatches.h>
#include <set>
#include <cmath>

namespace MusiqueBox {
namespace {
/** Installed assets first, working-directory assets for development builds. */
juce::File assetRoot() {
    auto root = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    if (root.getChildFile("assets/presets").isDirectory()) return root;
    return juce::File::getCurrentWorkingDirectory();
}

/** Populate availability and monitor policy without decoding sample data. */
void decoratePreset(juce::DynamicObject& object, const juce::String& type) {
    auto* data = &object;
    bool available = true;
    std::string reason;
    if (type == "sfz" || type == "sampler") {
        const auto path = data->getProperty("sfz_path").toString();
        std::vector<SfzSampleDependency> deps;
        available = collectSfzSampleDependencies(assetRoot().getChildFile(path), deps, reason);
    }
    data->setProperty("available", available);
    data->setProperty("unavailable_reason", juce::String(reason));
    data->setProperty("audition_reference", "Fixed -9 dB audition fader; three registers/velocities; correction targets -20 dBFS RMS / -6 dBFS peak; at most +6 dB boost");
    // F64: the patch's own measured trim, applied on Use on track (0 when it has none).
    data->setProperty("insertion_trim_db", double(data->getProperty("insertion_trim_db")));
    data->setProperty("preview_ready", available && type != "vst");
    if (type == "vst") {
        data->setProperty("available", juce::var());
        data->setProperty("unavailable_reason", "External plugin checked on selection: " + data->getProperty("plugin_name").toString());
    }
    if (data->getProperty("category").toString().isEmpty())
        data->setProperty("category", type == "synth" ? "Synthesizers" : "Sampled instruments");
}

/** A query does not load every sample. The render supplies definitive readiness. */
juce::var catalogRow(const juce::File& file) {
    auto parsed = juce::JSON::parse(file);
    auto* data = parsed.getDynamicObject();
    if (!data) return {};
    const auto type = data->getProperty("type").toString();
    if (type != "sfz" && type != "sampler" && type != "synth" && type != "vst") return {};
    data->setProperty("asset_id", "preset:" + file.getFileNameWithoutExtension());
    data->setProperty("preset", file.getFileNameWithoutExtension());
    decoratePreset(*data, type);
    return parsed;
}

/** One SFZ's declared title/category and current sample availability. */
juce::var soundBankRow(const juce::File& file, const juce::String& relative) {
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    auto name = file.getFileNameWithoutExtension(), category = file.getParentDirectory().getFileName();
    juce::StringArray lines; file.readLines(lines);
    for (const auto& line : lines) {
        if (line.startsWith("//+ Name:")) name = line.substring(9).trim();
        if (line.startsWith("//+ Category:")) category = line.substring(13).trim();
    }
    row->setProperty("asset_id", "sfz:" + relative); row->setProperty("preset", relative);
    row->setProperty("name", name); row->setProperty("category", category);
    row->setProperty("type", "sfz"); row->setProperty("sfz_path", relative);
    std::vector<SfzSampleDependency> dependencies; std::string reason;
    const bool available = collectSfzSampleDependencies(file, dependencies, reason);
    row->setProperty("available", available); row->setProperty("preview_ready", available);
    row->setProperty("unavailable_reason", juce::String(reason)); return juce::var(row.get());
}

/** Include sound banks with no JSON alias, as the existing picker always did. */
void appendSoundBanks(juce::Array<juce::var>& rows) {
    juce::Array<juce::File> files;
    assetRoot().getChildFile("assets/sounds").findChildFiles(files, juce::File::findFiles, true, "*.sfz");
    files.sort();
    for (const auto& file : files) {
        const auto relative = file.getRelativePathFrom(assetRoot()).replaceCharacter('\\', '/');
        bool present = false;
        for (const auto& row : rows) if (row["sfz_path"].toString() == relative) present = true;
        if (present) continue;
        rows.add(soundBankRow(file, relative));
    }
}

/** F64: the musician's saved patches, keyed "user:<stem>" so they can never be
 *  mistaken for (or shadow) a shipped preset file of the same stem. */
void appendUserPatches(juce::Array<juce::var>& rows) {
    for (const auto& file : userPatchFiles()) {
        auto row = catalogRow(file);
        auto* data = row.getDynamicObject();
        if (data == nullptr) continue;
        const auto key = juce::String(kUserPatchPrefix) + file.getFileNameWithoutExtension();
        data->setProperty("preset", key); data->setProperty("asset_id", key);
        data->setProperty("category", "My Patches");
        rows.add(row);
    }
}

/** Find actual supported notes, including sparse drum maps. No C4 assumption. */
std::vector<int> referenceNotes(const Track& track, const ProjectState& project, std::string& error) {
    if (track.sfzPath.empty()) return {48, 60, 72};
    auto engine = std::make_unique<AudioEngine>();
    std::vector<SampledInstrumentSound> sounds;
    const auto file = resolveAssetPath(track.sfzPath, project);
    std::vector<SfzSampleDependency> deps;
    if (!collectSfzSampleDependencies(file, deps, error)
        || !engine->validateAndParseSFZ(file.getFullPathName().toStdString(), sounds, error)) return {};
    std::set<int> mapped;
    for (const auto& sound : sounds)
        for (int note = std::max(0, sound.loNote); note <= std::min(127, sound.hiNote); ++note)
            mapped.insert(note);
    if (mapped.empty()) { error = "The patch has no mapped notes."; return {}; }
    std::vector<int> notes(mapped.begin(), mapped.end());
    return {notes.front(), notes[notes.size() / 2], notes.back()};
}

/** Fixed seconds make these measurements independent of the open song's tempo. */
void addReferencePhrase(Track& track, const std::vector<int>& notes) {
    Region region;
    region.id = "audition-reference"; region.type = RegionType::Midi; region.lengthBeats = 30.0;
    const float velocities[] = {0.25f, 0.55f, 0.90f};
    int index = 0;
    for (int note : notes) for (float velocity : velocities) {
        region.midiNotes.push_back({"reference-" + std::to_string(index), note,
                                   index * 3.0, 0.75, velocity});
        ++index;
    }
    track.regions.push_back(region);
}

/** Measures actual rendered samples, not preset labels. No automatic quality verdict. */
std::pair<double, double> levels(const juce::AudioBuffer<float>& audio, int start, int count) {
    double energy = 0.0, peak = 0.0;
    count = std::max(0, std::min(count, audio.getNumSamples() - start));
    for (int c = 0; c < audio.getNumChannels(); ++c) for (int n = start; n < start + count; ++n) {
        const double value = audio.getSample(c, n);
        if (!std::isfinite(value)) throw std::runtime_error("Non-finite instrument audio.");
        energy += value * value; peak = std::max(peak, std::abs(value));
    }
    const auto samples = std::max(1, count * audio.getNumChannels());
    return {std::sqrt(energy / samples), peak};
}

/** Nine attack/release windows plus the full phrase, in actual output samples. */
juce::var measureReference(const juce::AudioBuffer<float>& audio, int rate, const std::vector<int>& notes) {
    juce::DynamicObject::Ptr data = new juce::DynamicObject();
    juce::Array<juce::var> rows;
    for (int i = 0; i < 9; ++i) {
        const auto attack = levels(audio, i * rate * 3 / 2, rate * 3 / 8);
        const auto release = levels(audio, i * rate * 3 / 2 + rate, rate / 2);
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("note", notes[i / 3]); row->setProperty("velocity", (i % 3 == 0 ? .25 : i % 3 == 1 ? .55 : .90));
        row->setProperty("rms", attack.first); row->setProperty("peak", attack.second);
        row->setProperty("release_rms", release.first); rows.add(juce::var(row.get()));
    }
    const auto all = levels(audio, 0, audio.getNumSamples());
    data->setProperty("reference_notes", rows); data->setProperty("rms", all.first);
    data->setProperty("peak", all.second); data->setProperty("sample_rate", rate);
    data->setProperty("frames", audio.getNumSamples()); data->setProperty("seconds", double(audio.getNumSamples()) / rate);
    return juce::var(data.get());
}

/** One conservative gain across the complete phrase, never per-note normalizing. */
void applyTrim(InstrumentAuditionResult& result, bool bypass) {
    auto* data = result.metadata.getDynamicObject();
    const auto rms = static_cast<double>(data->getProperty("rms"));
    const auto peak = static_cast<double>(data->getProperty("peak"));
    if (rms < 1.0e-8) throw std::runtime_error("The patch reference sequence is silent.");
    const double levelDb = juce::jlimit(-6.0, 6.0, -20.0 - 20.0 * std::log10(rms));
    const double trimDb = std::min(levelDb, -6.0 - 20.0 * std::log10(std::max(peak, 1.0e-8)));
    const double applied = bypass ? 0.0 : trimDb;
    data->setProperty("audition_trim_db", trimDb); data->setProperty("applied_trim_db", applied);
    data->setProperty("bypassed", bypass); data->setProperty("insertion_trim_db", 0.0);
    data->setProperty("reference_fader_db", -9.0);
    data->setProperty("source_to_preview_db", -9.0 + applied);
    data->setProperty("reference", "Fixed -9 dB audition fader; correction targets -20 dBFS full-phrase RMS / -6 dBFS peak; at most +6 dB boost. Bypass disables correction. Use on track plays at the patch's own measured trim (insertion_trim_db), not this preview correction.");
    data->setProperty("listening_verdict", "pending");
    result.audio->applyGain(float(std::pow(10.0, applied / 20.0)));
}
/** Even console fixtures deliver preview claims on the message thread. */
auto auditionCompletion(AuditionInstrumentCommand::Delivery delivery,
    std::shared_ptr<InstrumentAuditionResult> result, PreviewOwner::PreparedDelivery play) {
    auto finish = [delivery, result, play](const Job& job) {
        // Job history retains its closures. Transfer PCM to the consumer so the
        // finished job cannot keep it after Stop, cancellation or failed delivery.
        auto delivered = std::make_shared<InstrumentAuditionResult>(std::move(*result));
        if (job.status == JobStatus::Done && delivered->ok && play) {
            std::string why;
            if (!play(std::make_shared<SharedBufferSource>(delivered->audio), why)) {
                delivered->ok = false; delivered->error = why;
            }
        }
        if (delivery) delivery(job, delivered);
    };
    return [finish](const Job& job) {
        if (auto* manager = juce::MessageManager::getInstanceWithoutCreating(); manager && !manager->isThisTheMessageThread())
            juce::MessageManager::callAsync([finish, job] { finish(job); });
        else finish(job);
    };
}
}

/** Shipped readings are labelled as reference evidence; each audition remeasures. */
static void appendMeasuredLevels(juce::Array<juce::var>& rows) {
    const auto evidence = juce::JSON::parse(assetRoot().getChildFile("assets/instrument-auditions.json"));
    const auto* patches = evidence["patches"].getArray();
    if (!patches) return;
    for (auto& row : rows) for (const auto& patch : *patches) {
        if (row["preset"].toString() != patch["preset"].toString()) continue;
        auto* data = row.getDynamicObject();
        data->setProperty("audition_trim_db", patch["audition_trim_db"]);
        data->setProperty("reference_fader_db", patch["reference_fader_db"]);
        data->setProperty("reference_rms", patch["rms"]); data->setProperty("reference_peak", patch["peak"]);
        data->setProperty("measurement", "Shipped 44.1 kHz phrase; audition measures the current patch again.");
    }
}

const juce::StringArray& shelfFamilies() {
    static const juce::StringArray families{"piano", "electric_piano", "organ", "plucked_strings",
        "electric_guitar", "bass", "bowed_strings", "brass", "winds", "tuned_percussion",
        "synth_lead", "synth_pad"};
    return families;
}

juce::String familyLabel(const juce::String& family) {
    if (family.isEmpty() || family == "other") return "Other sounds";
    const auto words = family.replaceCharacter('_', ' ');
    return words.substring(0, 1).toUpperCase() + words.substring(1);
}

/** Everything a search may match in one row, lower case, words separated by spaces. */
static juce::String searchableText(const juce::var& row) {
    juce::StringArray parts{row["name"].toString(), row["category"].toString(), familyLabel(row["family"].toString())};
    if (const auto* tags = row["tags"].getArray()) for (const auto& tag : *tags) parts.add(tag.toString());
    return parts.joinIntoString(" ").toLowerCase();
}

juce::Array<juce::var> searchInstrumentRows(const juce::Array<juce::var>& rows, const juce::String& query,
                                            const juce::String& family) {
    juce::StringArray words;
    words.addTokens(query.toLowerCase().trim(), " \t,", "\"");
    words.removeEmptyStrings();
    juce::Array<juce::var> out;
    for (const auto& row : rows) {
        const auto rowFamily = row["family"].toString();
        if (family.isNotEmpty() && (family == "other" ? rowFamily.isNotEmpty() : rowFamily != family)) continue;
        const auto text = searchableText(row);
        bool all = true;
        for (const auto& w : words) all = all && text.contains(w);
        if (all) out.add(row);
    }
    return out;
}

juce::var instrumentAuditionCatalog(int offset, int limit, const juce::String& query, const juce::String& family) {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    juce::Array<juce::var> rows;
    try {
        juce::Array<juce::File> files;
        assetRoot().getChildFile("assets/presets").findChildFiles(files, juce::File::findFiles, false, "*.json");
        files.sort();
        for (const auto& file : files) {
            if (file.getFileName().startsWithIgnoreCase("mock_")) continue;
            auto row = catalogRow(file); if (!row.isVoid()) rows.add(row);
        }
        appendUserPatches(rows);
        appendSoundBanks(rows);
        if (query.isNotEmpty() || family.isNotEmpty()) rows = searchInstrumentRows(rows, query, family);
        appendMeasuredLevels(rows);
        juce::Array<juce::var> page;
        for (int i = std::max(0, offset); i < std::min(rows.size(), offset + juce::jlimit(1, 100, limit)); ++i) page.add(rows[i]);
        result->setProperty("total", rows.size()); result->setProperty("items", page);
        // A search that matches nothing is an answer, not a failure.
        if (rows.isEmpty() && query.isEmpty() && family.isEmpty())
            result->setProperty("error", "No installed instrument presets are available.");
        else if (rows.isEmpty())
            result->setProperty("message", "No instrument matches. Try fewer words, or no family.");
    } catch (const std::exception& e) { result->setProperty("error", juce::String(e.what())); }
    return juce::var(result.get());
}

bool patchEffectsMatch(const std::string& presetName, bool presetBringsEffects, const Track& track) {
    std::string onTrack;   // whose effects are on the track; "" when no patch brought any
    for (const auto& fx : track.inserts)
        if (!fx.ownerPatch.empty()) { onTrack = fx.ownerPatch; break; }
    return onTrack.empty() ? !presetBringsEffects : onTrack == presetName;
}

std::string auditionRefusal(const Track& track) {
    // Only an external plugin needs its own interface to play. Tocco's built-in
    // effects -- which a patch such as Bright Grand brings (F64) -- render offline
    // like any song, so the preview plays the patch as it will sound on the track.
    for (const auto& fx : track.inserts)
        if (fx.type == EffectType::VstPlugin) return "External plugin previews require their own instrument interface.";
    return {};
}

juce::Array<juce::var> collectAllCatalogRows(const std::function<juce::var(int, int)>& pager) {
    juce::Array<juce::var> rows;
    // Page until the catalogue's own total is reached. An empty page also stops the
    // loop, so a catalogue that shrinks between pages cannot spin forever.
    for (int total = 1; rows.size() < total;) {
        const auto page = pager(rows.size(), 100);
        const auto* items = page["items"].getArray();
        if (items == nullptr || items->isEmpty()) break;
        rows.addArray(*items);
        total = static_cast<int>(page["total"]);
    }
    return rows;
}

/** The fixed -9 dB monitor fader avoids the master protection's knee. */
static ProjectState referenceSong(const std::string& preset, std::vector<int>& notes, std::string& error) {
    ProjectState song; song.bpm = 120.0;
    song.projectFilePath = assetRoot().getChildFile("audition-unsaved.tocco").getFullPathName().toStdString();
    Track track; track.id = "audition"; track.type = TrackType::Midi;
    // Fixed audition fader keeps the engine's output protection out of the
    // measurement. Bypass disables correction, not this monitor level.
    track.volumeDb = -9.0f; song.tracks.push_back(track);
    SetTrackInstrumentCommand select(nullptr, track.id, preset);
    if (!select.execute(song)) throw std::runtime_error(select.getErrorMessage());
    if (const auto why = auditionRefusal(song.tracks[0]); !why.empty()) throw std::runtime_error(why);
    notes = referenceNotes(song.tracks[0], song, error);
    if (notes.empty()) throw std::runtime_error(error);
    addReferencePhrase(song.tracks[0], notes);
    return song;
}

InstrumentAuditionResult renderInstrumentAudition(const std::string& preset, int rate, bool bypass,
                                                 const std::function<bool()>& cancelled) {
    InstrumentAuditionResult result; result.name = preset; result.sampleRate = rate;
    try {
        const std::vector<int> supported{22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
        if (std::find(supported.begin(), supported.end(), rate) == supported.end())
            throw std::runtime_error("Instrument preview does not support this output sample rate.");
        std::vector<int> notes; auto song = referenceSong(preset, notes, result.error);
        OfflineRenderParams params; params.endBeat = 30.0; params.sampleRate = rate; params.isCancelled = cancelled;
        auto rendered = OfflineRenderService::renderToBuffer(song, params);
        if (!rendered.success) throw std::runtime_error(rendered.errorMessage);
        // F64: files can all be present and the player still refuse the instrument (the
        // 600 MB budget, 2026-10-12). The track is then silent; a preview of silence
        // under the patch's name would be a failed preview passed off as a quiet one.
        if (!rendered.instrumentWarnings.empty()) throw std::runtime_error(rendered.instrumentWarnings.front());
        result.audio = std::make_shared<juce::AudioBuffer<float>>(std::move(rendered.buffer));
        result.metadata = measureReference(*result.audio, rate, notes);
        result.metadata.getDynamicObject()->setProperty("preset", juce::String(preset));
        applyTrim(result, bypass);
        result.metadata.getDynamicObject()->setProperty("insertion_trim_db", song.tracks[0].patchTrimDb);   // F64
        result.ok = true;
    } catch (const std::exception& e) { result.error = e.what(); }
    return result;
}

bool AuditionInstrumentCommand::execute(ProjectState&) {
    if (mPreset.empty() || mPreset.size() > 256 || mRate < 8000 || mRate > 192000) {
        mErrorMsg = "A preset and an output rate from 8000 to 192000 Hz are required."; return false;
    }
    if (mPreview && mPreview->outputRate() <= 0) { mErrorMsg = "No audio output is open for instrument preview."; return false; }
    auto play = mPreview ? mPreview->prepareDelivery(PreviewKind::Instrument, mPreset)
                         : PreviewOwner::PreparedDelivery{};
    auto result = std::make_shared<InstrumentAuditionResult>();
    mJob = JobQueue::getSharedJobQueue().enqueue("audition_instrument", "Preview " + mPreset, 5,
        [result, preset = mPreset, rate = mRate, bypass = mBypass]
        (std::function<bool()> cancelled, std::function<void(float)>, std::string& error, std::string& ref) {
            *result = renderInstrumentAudition(preset, rate, bypass, cancelled);
            if (!result->ok) { error = result->error; return false; }
            ref = juce::JSON::toString(result->metadata, true).toStdString(); return true;
        }, auditionCompletion(mDelivery, result, play));
    if (mJob.empty()) { mErrorMsg = "The instrument preview could not be queued."; return false; }
    return true;
}
}
