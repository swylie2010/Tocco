/*
==============================================================================
    F55 stage 1: the versioned pack contract and its installer.
    Resource cost: in-memory pack files; a few tiny folders and zips in an owned
    temp folder (largest: one 1 MiB file of zeros, compressed). No GUI, no audio.

    Every negative fixture changes ONE thing in a pack that otherwise passes,
    and must be refused by name (the sentence names the field or file).
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <packs/StylePack.h>
#include <packs/StylePackStore.h>
#include <theory/PackRecipe.h>
#include "f55_fixtures.h"

using namespace MusiqueBox;
using namespace F55Fixtures;

namespace {
PackFiles electronic() { return readFolder(shippedPacks().getChildFile("straight-electronic-groove")); }

juce::var& alternativeSteps(juce::var& root, int alt) {
    static juce::var holder;
    holder = root.getProperty("alternatives", {})[alt].getProperty("steps", {});
    return holder;
}

std::vector<std::string> problemsAfter(const std::function<void(juce::var&, PackFiles&)>& change) {
    auto files = electronic();
    auto root = packJson(files);
    change(root, files);
    setPackJson(files, root);
    return parseStylePack(files).problems;
}

juce::File zipOf(const juce::File& folder, const PackFiles& files, const std::map<std::string, std::string>& renamed = {}) {
    const auto staging = folder.getChildFile("zipsrc"); staging.createDirectory();
    juce::ZipFile::Builder builder;
    for (const auto& [name, bytes] : files) {
        const auto f = staging.getChildFile(name); f.replaceWithData(bytes.getData(), bytes.getSize());
        const auto stored = renamed.count(name) ? renamed.at(name) : "MyPack/" + name;
        builder.addFile(f, 9, juce::String(stored));
    }
    const auto zip = folder.getChildFile("pack_" + juce::Uuid().toString() + ".zip");
    juce::FileOutputStream out(zip);
    REQUIRE(out.openedOk());
    REQUIRE(builder.writeToStream(out, nullptr));
    out.flush();
    return zip;
}
} // namespace

TEST_CASE("F55 s1: the shipped pack passes every check, including its own demonstration", "[f55]") {
    PackHome home;
    const auto files = electronic();
    const auto parsed = parseStylePack(files);
    INFO((parsed.problems.empty() ? std::string() : parsed.problems.front()));
    REQUIRE(parsed.ok());
    REQUIRE(parsed.pack.id == "tocco.straight-electronic-groove");
    REQUIRE(parsed.pack.alternatives.size() == 2);
    REQUIRE(parsed.pack.parameters.size() <= 6);
    REQUIRE(parsed.pack.contentSha256.size() == 64);
    const auto demo = runPackDemonstration(parsed.pack);
    INFO((demo.problems.empty() ? std::string() : demo.problems.front()));
    REQUIRE(demo.ok());
    for (const auto& alt : demo.alternatives) REQUIRE(alt.notes > 0);
    const auto checked = StylePackStore::instance().check(shippedPacks().getChildFile("straight-electronic-groove"));
    INFO(checked.error); REQUIRE(checked);
    REQUIRE(StylePackStore::instance().find("tocco.straight-electronic-groove") != nullptr);
}

TEST_CASE("F55 s1: each broken pack is refused by name before anything runs", "[f55]") {
    struct Case { const char* what; std::string expect; std::function<void(juce::var&, PackFiles&)> change; };
    const std::vector<Case> cases = {
        {"unsupported operator", "is not a Tocco pack operation", [](juce::var& r, PackFiles&) {
            alternativeSteps(r, 0)[0].getDynamicObject()->setProperty("op", "run_script"); }},
        {"a step feeding itself", "cycle", [](juce::var& r, PackFiles&) {
            auto steps = alternativeSteps(r, 0);
            steps[0].getDynamicObject()->setProperty("input", "felt"); }},
        {"fan-out over two", "feeds more than 2", [](juce::var& r, PackFiles&) {
            auto* steps = alternativeSteps(r, 0).getArray();
            for (const char* id : {"extra1", "extra2"}) {
                juce::DynamicObject::Ptr s = new juce::DynamicObject();
                s->setProperty("id", id); s->setProperty("op", "keep_voices"); s->setProperty("input", "voiced");
                juce::DynamicObject::Ptr a = new juce::DynamicObject(); a->setProperty("count", 3); s->setProperty("args", juce::var(a.get()));
                steps->add(juce::var(s.get()));
            } }},
        {"an argument that is not a number", "gate: must be a number", [](juce::var& r, PackFiles&) {
            alternativeSteps(r, 0)[1].getProperty("args", {}).getDynamicObject()->setProperty("gate", "loud"); }},
        {"NaN-like gate out of range", "must be a finite number from", [](juce::var& r, PackFiles&) {
            alternativeSteps(r, 0)[1].getProperty("args", {}).getDynamicObject()->setProperty("gate", 7.5); }},
        {"onsets that go backwards", "rise strictly", [](juce::var& r, PackFiles&) {
            juce::Array<juce::var> onsets{2.0, 1.0};
            for (const auto& step : *alternativeSteps(r, 1).getArray())   // B's strike_pattern step, wherever it sits
                if (step.getProperty("op", "").toString() == "strike_pattern")
                    step.getProperty("args", {}).getDynamicObject()->setProperty("onsets", onsets); }},
        {"a typo'd field", "is not a field of tocco.style-pack.1", [](juce::var& r, PackFiles&) {
            r.getDynamicObject()->setProperty("parmeters", juce::var()); }},
        {"seven parameters", "at most 6", [](juce::var& r, PackFiles&) {
            auto* params = r.getProperty("parameters", {}).getArray();
            params->add(params->getReference(0)); params->add(params->getReference(1)); }},
        {"a parameter nothing reads", "is not used by any step or check", [](juce::var& r, PackFiles&) {
            juce::DynamicObject::Ptr p = new juce::DynamicObject();
            p->setProperty("id", "unused"); p->setProperty("question", "Unused"); p->setProperty("measures", "onset_count");
            p->setProperty("default", "a");
            juce::Array<juce::var> choices;
            for (const char* id : {"a", "b"}) { juce::DynamicObject::Ptr c = new juce::DynamicObject(); c->setProperty("id", id); c->setProperty("label", id); c->setProperty("value", 1); choices.add(juce::var(c.get())); }
            p->setProperty("choices", choices);
            r.getProperty("parameters", {}).getArray()->add(juce::var(p.get())); }},
        {"a tuning this version cannot play", "plays only", [](juce::var& r, PackFiles&) {
            juce::DynamicObject::Ptr t = new juce::DynamicObject(); t->setProperty("system", "19-tet"); t->setProperty("period", "2:1");
            r.getDynamicObject()->setProperty("tuning", juce::var(t.get())); }},
        {"an incomplete reference corpus", "reference_corpus.sample_size", [](juce::var& r, PackFiles&) {
            juce::DynamicObject::Ptr c = new juce::DynamicObject();
            for (const char* k : {"name", "license", "version", "method", "missing_data"}) c->setProperty(k, "x");
            r.getDynamicObject()->setProperty("reference_corpus", juce::var(c.get())); }},
        {"depending on itself", "dependency cycle", [](juce::var& r, PackFiles&) {
            juce::DynamicObject::Ptr d = new juce::DynamicObject(); d->setProperty("id", "tocco.straight-electronic-groove"); d->setProperty("min_version", "1.0.0");
            r.getDynamicObject()->setProperty("depends_on", juce::Array<juce::var>{juce::var(d.get())}); }},
        {"a file swapped after signing", "SHA-256 does not match", [](juce::var&, PackFiles& f) {
            const std::string t = "# changed\n"; f["guidance.md"] = juce::MemoryBlock(t.data(), t.size()); }},
        {"a file nobody listed", "not listed in \"files\"", [](juce::var&, PackFiles& f) {
            const std::string t = "extra"; f["notes.txt"] = juce::MemoryBlock(t.data(), t.size()); }},
        {"a listed file that is missing", "listed but not in the pack", [](juce::var&, PackFiles& f) { f.erase("guidance.md"); }},
        {"a program hidden as text", "looks like a program", [](juce::var& r, PackFiles& f) {
            const std::string t = "MZ\x90\x00 this is not text"; f["notes.txt"] = juce::MemoryBlock(t.data(), t.size());
            r.getProperty("files", {}).getDynamicObject()->setProperty("notes.txt", juce::String(sha(f["notes.txt"]))); }},
        {"an executable file type", "plain names only", [](juce::var&, PackFiles& f) {
            const std::string t = "echo"; f["setup.bat"] = juce::MemoryBlock(t.data(), t.size()); }},
    };
    for (const auto& c : cases) {
        DYNAMIC_SECTION(c.what) {
            const auto problems = problemsAfter(c.change);
            INFO(c.what << " -> " << (problems.empty() ? std::string("(accepted!)") : problems.front()));
            REQUIRE(anyProblemContains(problems, c.expect));
        }
    }
}

TEST_CASE("F55 s1: every problem is reported at once, so an author fixes them in one pass", "[f55]") {
    const auto problems = problemsAfter([](juce::var& r, PackFiles& f) {
        r.getDynamicObject()->setProperty("version", "one");
        r.getDynamicObject()->setProperty("license", "");
        alternativeSteps(r, 0)[0].getDynamicObject()->setProperty("op", "shell");
        f.erase("guidance.md");
    });
    REQUIRE(anyProblemContains(problems, "version"));
    REQUIRE(anyProblemContains(problems, "license"));
    REQUIRE(anyProblemContains(problems, "'shell' is not a Tocco pack operation"));
    REQUIRE(anyProblemContains(problems, "guidance"));
}

TEST_CASE("F55 s1: a zip installs only after every check; traversal, bombs and folders are refused and leave nothing", "[f55]") {
    PackHome home;
    auto& store = StylePackStore::instance();
    auto files = electronic();
    auto root = packJson(files);
    root.getDynamicObject()->setProperty("id", "test.zip-pack");
    setPackJson(files, root);
    {
        const auto traversal = zipOf(home.root, files, {{"guidance.md", "../guidance.md"}});
        const auto r = store.install(traversal);
        INFO(r.error); REQUIRE_FALSE(r); REQUIRE(r.error.find("path traversal") != std::string::npos);
    }
    {
        const auto nested = zipOf(home.root, files, {{"guidance.md", "MyPack/docs/guidance.md"}});
        const auto r = store.install(nested);
        INFO(r.error); REQUIRE_FALSE(r); REQUIRE(r.error.find("inside a folder") != std::string::npos);
    }
    {
        auto bomb = files;
        juce::MemoryBlock zeros(1024 * 1024 - 16, true);
        bomb["padding.txt"] = zeros;
        const auto zip = zipOf(home.root, bomb);
        const auto r = store.install(zip);
        INFO(r.error); REQUIRE_FALSE(r); REQUIRE(r.error.find("archive bomb") != std::string::npos);
    }
    REQUIRE(home.installed.findChildFiles(juce::File::findDirectories, false).size() <= 1);   // at most an empty .staging
    REQUIRE(home.leftovers() == 0);
    REQUIRE(store.find("test.zip-pack") == nullptr);
    const auto good = zipOf(home.root, files);
    const auto r = store.install(good);
    INFO(r.error); REQUIRE(r);
    REQUIRE(store.find("test.zip-pack") != nullptr);
    // R38: the groove pack this copies is 1.0.1 now; the folder is named from the pack's own version.
    REQUIRE(home.installed.getChildFile("test.zip-pack@" + root["version"].toString()).getChildFile("pack.json").existsAsFile());
    REQUIRE(home.leftovers() == 0);
}

TEST_CASE("F55 s1: a refused install publishes nothing; a missing sound and a wrong API are refused by name", "[f55]") {
    PackHome home;
    auto& store = StylePackStore::instance();
    auto files = electronic();
    auto root = packJson(files);
    root.getDynamicObject()->setProperty("id", "test.no-such-sound");
    root.getDynamicObject()->setProperty("sounds_for", juce::Array<juce::var>{"theremin_of_dreams"});
    setPackJson(files, root);
    const auto folder = home.root.getChildFile("src1"); writeFolder(folder, files);
    auto r = store.install(folder);
    REQUIRE_FALSE(r); REQUIRE(r.error.find("no sound 'theremin_of_dreams'") != std::string::npos);
    root.getDynamicObject()->setProperty("id", "test.future-api");
    root.getDynamicObject()->setProperty("sounds_for", juce::Array<juce::var>{"synth_pad"});
    juce::DynamicObject::Ptr api = new juce::DynamicObject(); api->setProperty("min", 2); api->setProperty("below", 3);
    root.getDynamicObject()->setProperty("operation_api", juce::var(api.get()));
    setPackJson(files, root);
    const auto folder2 = home.root.getChildFile("src2"); writeFolder(folder2, files);
    r = store.install(folder2);
    REQUIRE_FALSE(r); REQUIRE(r.error.find("operation API 2") != std::string::npos);
    REQUIRE(home.leftovers() == 0);
    REQUIRE(store.find("test.no-such-sound") == nullptr);
    REQUIRE(store.find("test.future-api") == nullptr);
}

TEST_CASE("F55 s1: versions, dependencies, cycles and removal", "[f55]") {
    PackHome home;
    auto& store = StylePackStore::instance();
    auto make = [&](const std::string& id, const std::string& version, const std::string& dependsOn, const std::string& folderName) {
        auto files = electronic();
        auto root = packJson(files);
        root.getDynamicObject()->setProperty("id", juce::String(id));
        root.getDynamicObject()->setProperty("version", juce::String(version));
        if (!dependsOn.empty()) {
            juce::DynamicObject::Ptr d = new juce::DynamicObject(); d->setProperty("id", juce::String(dependsOn)); d->setProperty("min_version", "1.0.0");
            root.getDynamicObject()->setProperty("depends_on", juce::Array<juce::var>{juce::var(d.get())});
        }
        setPackJson(files, root);
        const auto folder = home.root.getChildFile(folderName); writeFolder(folder, files);
        return folder;
    };
    auto r = store.install(make("test.base", "1.0.0", "", "a"));
    INFO(r.error); REQUIRE(r);
    r = store.install(make("test.needs-missing", "1.0.0", "test.absent", "b"));
    REQUIRE_FALSE(r); REQUIRE(r.error.find("'test.absent' is not installed") != std::string::npos);
    r = store.install(make("test.child", "1.0.0", "test.base", "c"));
    INFO(r.error); REQUIRE(r);
    r = store.install(make("test.base", "1.1.0", "test.child", "d"));          // base -> child -> base
    REQUIRE_FALSE(r); REQUIRE(r.error.find("dependency cycle") != std::string::npos);
    REQUIRE(store.find("test.base")->version == "1.0.0");                     // the refused update changed nothing
    r = store.remove("test.base");
    REQUIRE_FALSE(r); REQUIRE(r.error.find("depends on this pack") != std::string::npos);
    // Same version, different contents: refused. A new version replaces the old folder.
    auto files = readFolder(make("test.child", "1.0.0", "test.base", "e"));
    auto root = packJson(files); root.getDynamicObject()->setProperty("description", "Changed words, same version number.");
    setPackJson(files, root); writeFolder(home.root.getChildFile("e"), files);
    r = store.install(home.root.getChildFile("e"));
    REQUIRE_FALSE(r); REQUIRE(r.error.find("new version number") != std::string::npos);
    r = store.install(make("test.child", "2.0.0", "test.base", "f"));
    INFO(r.error); REQUIRE(r);
    REQUIRE_FALSE(home.installed.getChildFile("test.child@1.0.0").exists());
    REQUIRE(home.installed.getChildFile("test.child@2.0.0").isDirectory());
    r = store.remove("tocco.straight-electronic-groove");
    REQUIRE_FALSE(r); REQUIRE(r.error.find("ships with Tocco") != std::string::npos);
    r = store.remove("test.child");
    INFO(r.error); REQUIRE(r);
    const auto words = r.data.getProperty("explanation", "").toString();
    REQUIRE(words.contains("Notes you kept from it stay in your songs"));
    REQUIRE(words.contains("SHA-256"));
    REQUIRE(store.find("test.child") == nullptr);
    REQUIRE(home.leftovers() == 0);
}

TEST_CASE("F55 s1: the published contract names the closed vocabulary and says packs are data", "[f55]") {
    const auto schema = stylePackSchemaSummary();
    REQUIRE(schema.getProperty("schema", "").toString() == kStylePackSchema);
    REQUIRE(schema.getProperty("data_only", "").toString().contains("No code"));
    REQUIRE(schema.getProperty("operations", {}).getArray()->size() == static_cast<int>(packOperationNames().size()));
    REQUIRE(juce::JSON::toString(schema).getNumBytesAsUTF8() < 8192);
}

TEST_CASE("F55 pack report: what each shipped pack's demonstration makes (for authors filling demo_expected.json)", "[.f55-pack-report]") {
    for (const auto& folder : shippedPacks().findChildFiles(juce::File::findDirectories, false)) {
        const auto parsed = parseStylePack(readFolder(folder));
        for (const auto& p : parsed.problems) WARN(folder.getFileName() << ": " << p);
        const auto demo = runPackDemonstration(parsed.pack);
        for (const auto& a : demo.alternatives)
            WARN(folder.getFileName() << " " << a.alternativeId << " notes=" << a.notes << " sha256=" << a.notesSha256 << " " << a.error);
    }
}
