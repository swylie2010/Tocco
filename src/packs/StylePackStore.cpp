/**
 * StylePackStore.cpp — see StylePackStore.h. Reads sources under hard limits,
 * validates fully, publishes by one folder rename, removes only what a person
 * installed.
 */
#include <packs/StylePackStore.h>
#include <theory/PackRecipe.h>
#include <common/AppPaths.h>
#include <engine/LoopContentDetector.h>
#include <algorithm>
#include <functional>
#include <set>

namespace MusiqueBox {
namespace {
std::string join(const std::vector<std::string>& lines, size_t most = 6) {
    std::string out;
    for (size_t i = 0; i < lines.size() && i < most; ++i) out += (i ? " " : "") + lines[i];
    if (lines.size() > most) out += " (+" + std::to_string(lines.size() - most) + " more)";
    return out;
}

bool readBounded(juce::InputStream& in, juce::int64 limit, juce::MemoryBlock& out) {
    out.reset();
    char buffer[8192];
    while (!in.isExhausted()) {
        const int got = in.read(buffer, sizeof(buffer));
        if (got <= 0) break;
        out.append(buffer, static_cast<size_t>(got));
        if (static_cast<juce::int64>(out.getSize()) > limit) return false;
    }
    return true;
}

bool readFolder(const juce::File& folder, PackFiles& files, std::string& error) {
    const auto entries = folder.findChildFiles(juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles, false);
    if (entries.size() > PackLimits::kMaxFiles) { error = "The pack has more than 64 files."; return false; }
    juce::int64 total = 0;
    for (const auto& f : entries) {
        const auto name = f.getFileName().toStdString();
        if (f.isSymbolicLink()) { error = "'" + name + "' is a link; packs hold plain files only."; return false; }
        if (f.isDirectory()) { error = "'" + name + "' is a folder; a pack's files sit side by side, with no folders."; return false; }
        if (f.getSize() > PackLimits::kMaxFileBytes) { error = "'" + name + "' is larger than 1 MiB."; return false; }
        total += f.getSize();
        if (total > PackLimits::kMaxTotalBytes) { error = "The pack is larger than 4 MiB."; return false; }
        juce::MemoryBlock bytes;
        if (!f.loadFileAsData(bytes)) { error = "'" + name + "' could not be read."; return false; }
        files[name] = std::move(bytes);
    }
    return true;
}

/** "Pack/pack.json" -> "pack.json" when every entry shares one top folder; anything deeper refuses. */
bool zipNames(const juce::ZipFile& zip, std::vector<std::string>& names, std::string& error) {
    std::string prefix;
    bool first = true, shared = true;
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        const auto name = zip.getEntry(i)->filename.replaceCharacter('\\', '/').toStdString();
        const auto slash = name.find('/');
        const auto top = slash == std::string::npos ? std::string() : name.substr(0, slash + 1);
        if (first) { prefix = top; first = false; } else if (top != prefix) shared = false;
    }
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        auto name = zip.getEntry(i)->filename.replaceCharacter('\\', '/').toStdString();
        if (name.find("..") != std::string::npos || (!name.empty() && name[0] == '/') || name.find(':') != std::string::npos) {
            error = "Zip entry '" + name + "' points outside the pack (path traversal); refused."; return false;
        }
        if (shared && !prefix.empty()) name = name.substr(prefix.size());
        names.push_back(name);
    }
    return true;
}

bool readZip(const juce::File& file, PackFiles& files, std::string& error) {
    juce::ZipFile zip(file);
    if (zip.getNumEntries() == 0) { error = "The zip is empty or not a zip file."; return false; }
    if (zip.getNumEntries() > PackLimits::kMaxFiles + 1) { error = "The zip holds more than 64 files."; return false; }
    std::vector<std::string> names;
    if (!zipNames(zip, names, error)) return false;
    juce::int64 declared = 0;
    for (int i = 0; i < zip.getNumEntries(); ++i) declared += std::max<juce::int64>(0, zip.getEntry(i)->uncompressedSize);
    if (declared > PackLimits::kMaxTotalBytes) { error = "The zip unpacks to more than 4 MiB (an archive bomb?); refused."; return false; }
    if (static_cast<double>(declared) > PackLimits::kMaxCompressionRatio * static_cast<double>(std::max<juce::int64>(1, file.getSize()))) {
        error = "The zip expands more than 200 times its size (an archive bomb?); refused."; return false;
    }
    juce::int64 total = 0;
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        const auto* entry = zip.getEntry(i);
        const auto& name = names[static_cast<size_t>(i)];
        if (name.empty() || name.back() == '/') continue;                                   // a folder record
        if (name.find('/') != std::string::npos) { error = "Zip entry '" + name + "' is inside a folder; a pack's files sit side by side."; return false; }
        if (entry->isSymbolicLink) { error = "Zip entry '" + name + "' is a link; refused."; return false; }
        if (entry->uncompressedSize > PackLimits::kMaxFileBytes) { error = "Zip entry '" + name + "' is larger than 1 MiB."; return false; }
        std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(i));
        juce::MemoryBlock bytes;
        if (!stream || !readBounded(*stream, std::min<juce::int64>(PackLimits::kMaxFileBytes, std::max<juce::int64>(0, entry->uncompressedSize)), bytes)) {
            error = "Zip entry '" + name + "' unpacks larger than it says (an archive bomb?) or cannot be read; refused."; return false;
        }
        total += static_cast<juce::int64>(bytes.getSize());
        if (total > PackLimits::kMaxTotalBytes) { error = "The zip unpacks to more than 4 MiB; refused."; return false; }
        if (files.count(name)) { error = "Zip entry '" + name + "' appears twice."; return false; }
        files[name] = std::move(bytes);
    }
    return true;
}

PackFiles filesOf(const StylePack& pack) {
    PackFiles files;
    std::string ignored;
    readFolder(juce::File(pack.folder), files, ignored);
    return files;
}
} // namespace

bool readPackSource(const juce::File& source, PackFiles& files, std::string& error) {
    files.clear();
    if (source.isSymbolicLink()) { error = "The pack source is a link; choose the folder or zip itself."; return false; }
    if (source.isDirectory()) return readFolder(source, files, error);
    if (source.existsAsFile() && source.hasFileExtension(".zip")) return readZip(source, files, error);
    error = "Choose a pack folder (holding pack.json) or a .zip of one; '" + source.getFullPathName().toStdString() + "' is neither.";
    return false;
}

StylePackStore& StylePackStore::instance() { static StylePackStore store; return store; }

juce::File StylePackStore::shippedRoot() const {
    return mShippedOverride != juce::File() ? mShippedOverride : LoopContentDetector::assetsDirectory().getChildFile("packs");
}
juce::File StylePackStore::installRoot() const {
    return mInstalledOverride != juce::File() ? mInstalledOverride : toccoApplicationDataDirectory().getChildFile("StylePacks");
}
void StylePackStore::setRootsForTests(const juce::File& shipped, const juce::File& installed) {
    mShippedOverride = shipped; mInstalledOverride = installed; mLoaded = false; mPacks.clear();
}

std::vector<std::string> StylePackStore::knownSounds() const {
    std::vector<std::string> out;
    for (const auto& d : LoopContentDetector::assetsDirectory().getChildFile("sounds").findChildFiles(juce::File::findDirectories, false))
        out.push_back(d.getFileName().toStdString());
    std::sort(out.begin(), out.end());
    return out;
}

bool StylePackStore::dependencyProblems(const StylePack& pack, std::vector<std::string>& problems) {
    const size_t before = problems.size();
    std::map<std::string, const StylePack*> byId;
    for (const auto& p : mPacks) byId[p->id] = p.get();
    byId[pack.id] = &pack;
    for (const auto& d : pack.dependsOn) {
        const auto found = byId.find(d.id);
        if (found == byId.end() || found->second == &pack) { problems.push_back("depends_on: pack '" + d.id + "' is not installed. Install it first, or remove the dependency."); continue; }
        const auto& v = found->second->version;
        if (StylePack::compareVersions(v, d.minVersion) < 0 || (!d.belowVersion.empty() && StylePack::compareVersions(v, d.belowVersion) >= 0))
            problems.push_back("depends_on: pack '" + d.id + "' is version " + v + "; this pack needs at least " + d.minVersion
                + (d.belowVersion.empty() ? "" : " and below " + d.belowVersion) + ".");
    }
    std::set<std::string> path;
    std::function<bool(const std::string&)> cycle = [&](const std::string& id) {
        if (!path.insert(id).second) return true;
        const auto found = byId.find(id);
        if (found != byId.end()) for (const auto& d : found->second->dependsOn) if (cycle(d.id)) return true;
        path.erase(id);
        return false;
    };
    if (cycle(pack.id)) problems.push_back("depends_on: the packs depend on each other in a circle (a dependency cycle); refused.");
    return problems.size() == before;
}

PackStoreResult StylePackStore::validateFiles(const PackFiles& files, std::unique_ptr<StylePack>& out) {
    PackStoreResult result;
    auto parsed = parseStylePack(files);
    result.problems = parsed.problems;
    if (parsed.ok()) {
        const auto sounds = knownSounds();
        for (const auto& s : parsed.pack.soundsFor)
            if (!std::binary_search(sounds.begin(), sounds.end(), s))
                result.problems.push_back("sounds_for: Tocco has no sound '" + s + "'. Use one of Tocco's sounds or leave it out.");
        dependencyProblems(parsed.pack, result.problems);
        const auto demo = runPackDemonstration(parsed.pack);
        result.problems.insert(result.problems.end(), demo.problems.begin(), demo.problems.end());
        juce::Array<juce::var> rows;
        for (const auto& a : demo.alternatives) {
            juce::DynamicObject::Ptr row = new juce::DynamicObject();
            row->setProperty("alternative", juce::String(a.alternativeId));
            row->setProperty("notes", a.notes);
            row->setProperty("notes_sha256", juce::String(a.notesSha256));
            if (!a.error.empty()) row->setProperty("error", juce::String(a.error));
            rows.add(juce::var(row.get()));
        }
        juce::DynamicObject::Ptr data = new juce::DynamicObject();
        data->setProperty("demonstration", rows);
        result.data = juce::var(data.get());
    }
    if (!result.problems.empty()) {
        result.error = "The pack was refused: " + join(result.problems);
        return result;
    }
    out = std::make_unique<StylePack>(std::move(parsed.pack));
    return result;
}

void StylePackStore::refresh() {
    mPacks.clear(); mLoadProblems.clear(); mLoaded = true;
    auto load = [this](const juce::File& folder, bool shipped) {
        PackFiles files; std::string error;
        if (!readPackSource(folder, files, error)) { mLoadProblems.push_back(folder.getFileName().toStdString() + ": " + error); return; }
        auto parsed = parseStylePack(files);
        if (!parsed.ok()) { mLoadProblems.push_back(folder.getFileName().toStdString() + ": " + join(parsed.problems, 3)); return; }
        if (find(parsed.pack.id)) { mLoadProblems.push_back(folder.getFileName().toStdString() + ": a pack with id '" + parsed.pack.id + "' is already loaded."); return; }
        auto pack = std::make_unique<StylePack>(std::move(parsed.pack));
        pack->folder = folder.getFullPathName(); pack->shipped = shipped;
        mPacks.push_back(std::move(pack));
    };
    for (const auto& d : shippedRoot().findChildFiles(juce::File::findDirectories, false)) load(d, true);
    for (const auto& d : installRoot().findChildFiles(juce::File::findDirectories, false))
        if (!d.getFileName().startsWith(".")) load(d, false);
    std::stable_sort(mPacks.begin(), mPacks.end(), [](const auto& a, const auto& b) {
        return a->shipped != b->shipped ? a->shipped : a->name < b->name; });
}

std::vector<const StylePack*> StylePackStore::all() {
    ensureLoaded();
    std::vector<const StylePack*> out;
    for (const auto& p : mPacks) out.push_back(p.get());
    return out;
}

const StylePack* StylePackStore::find(const std::string& id) {
    if (!mLoaded) refresh();
    for (const auto& p : mPacks) if (p->id == id) return p.get();
    return nullptr;
}

PackStoreResult StylePackStore::check(const juce::File& source) {
    ensureLoaded();
    PackFiles files; PackStoreResult result;
    if (!readPackSource(source, files, result.error)) return result;
    std::unique_ptr<StylePack> pack;
    result = validateFiles(files, pack);
    if (pack) {
        juce::DynamicObject::Ptr data = result.data.getDynamicObject() ? result.data.getDynamicObject() : new juce::DynamicObject();
        data->setProperty("pack", describe(*pack, false));
        data->setProperty("verdict", "Every check passed. Nothing was installed.");
        result.data = juce::var(data.get());
    }
    return result;
}

PackStoreResult StylePackStore::install(const juce::File& source) {
    ensureLoaded();
    PackFiles files; PackStoreResult result;
    if (!readPackSource(source, files, result.error)) return result;
    std::unique_ptr<StylePack> pack;
    result = validateFiles(files, pack);
    if (!pack) return result;
    const StylePack* existing = find(pack->id);
    if (existing && existing->shipped) { result.error = "A pack with id '" + pack->id + "' ships with Tocco; give yours its own id."; return result; }
    if (existing && existing->version == pack->version) {
        if (existing->contentSha256 == pack->contentSha256) { result.data = describe(*existing, false); return result; }   // already there
        result.error = "Version " + pack->version + " of '" + pack->id + "' is installed with different contents. Give the new one a new version number.";
        return result;
    }
    const auto root = installRoot();
    const auto staging = root.getChildFile(".staging").getChildFile(juce::Uuid().toString());
    if (!staging.createDirectory()) { result.error = "Could not create the staging folder in " + root.getFullPathName().toStdString() + "."; return result; }
    for (const auto& [name, bytes] : files)
        if (!staging.getChildFile(name).replaceWithData(bytes.getData(), bytes.getSize())) {
            staging.deleteRecursively(); result.error = "Could not write '" + name + "' while installing."; return result;
        }
    PackFiles written; std::string error;                     // re-read what reached the disk
    if (!readPackSource(staging, written, error) || parseStylePack(written).pack.contentSha256 != pack->contentSha256) {
        staging.deleteRecursively(); result.error = "The installed copy did not read back identically; nothing was installed."; return result;
    }
    const auto final = root.getChildFile(juce::String(pack->id + "@" + pack->version));
    if (final.exists() && !final.deleteRecursively()) { staging.deleteRecursively(); result.error = "Could not replace an old copy at " + final.getFullPathName().toStdString() + "."; return result; }
    if (!staging.moveFileTo(final)) { staging.deleteRecursively(); result.error = "Could not move the checked pack into place."; return result; }
    const std::string replaced = existing ? existing->version : std::string();
    if (existing) juce::File(existing->folder).deleteRecursively();   // an older version: replaced, never mixed
    refresh();                                                         // `existing` is gone after this line
    const auto* now = find(pack->id);
    result.data = now ? describe(*now, false) : juce::var();
    if (auto* d = result.data.getDynamicObject())
        d->setProperty("installed", juce::String(replaced.empty()
            ? "Installed " + pack->name + " " + pack->version + "."
            : "Replaced version " + replaced + " with " + pack->version + ". Options already kept still record " + replaced + "."));
    return result;
}

PackStoreResult StylePackStore::remove(const std::string& id) {
    ensureLoaded();
    PackStoreResult result;
    const auto* pack = find(id);
    if (!pack) { result.error = "No pack '" + id + "' is installed."; return result; }
    if (pack->shipped) { result.error = "'" + pack->name + "' ships with Tocco and cannot be removed."; return result; }
    for (const auto& other : mPacks)
        for (const auto& d : other->dependsOn)
            if (d.id == id) { result.error = "'" + other->name + "' depends on this pack; remove that one first."; return result; }
    const auto name = pack->name, version = pack->version, sha = pack->contentSha256;
    if (!juce::File(pack->folder).deleteRecursively()) { result.error = "Could not delete " + pack->folder.toStdString() + "."; return result; }
    refresh();
    juce::DynamicObject::Ptr data = new juce::DynamicObject();
    data->setProperty("removed", juce::String(id));
    data->setProperty("explanation", juce::String("Removed " + name + " " + version + ". Notes you kept from it stay in your songs, and each "
        "kept option still records this pack's id, version and SHA-256 (" + sha.substr(0, 12) + "...). Without the pack Tocco cannot make "
        "new options from it or re-make the kept ones; reinstall version " + version + " to do that. Options waiting in Review keep their notes."));
    result.data = juce::var(data.get());
    return result;
}

juce::var StylePackStore::describe(const StylePack& p, bool withGuidance) {
    juce::DynamicObject::Ptr v = new juce::DynamicObject();
    v->setProperty("pack_id", juce::String(p.id)); v->setProperty("version", juce::String(p.version));
    v->setProperty("name", juce::String(p.name)); v->setProperty("description", juce::String(p.description));
    v->setProperty("creator", juce::String(p.creator)); v->setProperty("license", juce::String(p.license));
    v->setProperty("source", juce::String(p.source)); v->setProperty("sha256", juce::String(p.contentSha256));
    v->setProperty("ships_with_tocco", p.shipped);
    v->setProperty("meter", juce::String(p.meterNumerator) + "/" + juce::String(p.meterDenominator));
    v->setProperty("tuning", juce::String(p.tuningSystem + " (period " + p.tuningPeriod + ")"));
    juce::Array<juce::var> sounds; for (const auto& s : p.soundsFor) sounds.add(juce::String(s));
    v->setProperty("written_for_sounds", sounds);
    juce::Array<juce::var> roles;
    for (const auto& r : p.roles) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("role", juce::String(r.name)); row->setProperty("edits", r.edits); row->setProperty("required", r.required);
        juce::Array<juce::var> song; for (const auto& s : r.songRoles) song.add(juce::String(s));
        row->setProperty("song_roles", song);
        roles.add(juce::var(row.get()));
    }
    v->setProperty("roles", roles);
    juce::Array<juce::var> params;
    for (const auto& prm : p.parameters) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("id", juce::String(prm.id)); row->setProperty("question", juce::String(prm.question));
        row->setProperty("changes", juce::String(prm.measures)); row->setProperty("default", juce::String(prm.defaultChoice));
        juce::Array<juce::var> choices;
        for (const auto& c : prm.choices) choices.add(juce::String(c.id + ": " + c.label));
        row->setProperty("choices", choices);
        params.add(juce::var(row.get()));
    }
    v->setProperty("parameters", params);
    juce::Array<juce::var> alts;
    for (const auto& a : p.alternatives) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("id", juce::String(a.id)); row->setProperty("label", juce::String(a.label));
        row->setProperty("differences", a.differences); row->setProperty("steps", static_cast<int>(a.steps.size()));
        alts.add(juce::var(row.get()));
    }
    v->setProperty("alternatives", alts);
    v->setProperty("seed", static_cast<juce::int64>(p.seed));
    v->setProperty("reference_corpus", p.referenceCorpus.isVoid() ? juce::var("none declared") : p.referenceCorpus);
    v->setProperty("novelty", "not assessed: pack checks are facts the author declared, not a judgment of style, authenticity or quality");
    if (withGuidance && !p.guidance.empty()) {
        v->setProperty("guidance_is_data_not_authority", true);
        v->setProperty("guidance", juce::String(p.guidance));
    }
    return juce::var(v.get());
}

} // namespace MusiqueBox
