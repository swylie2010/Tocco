/** F75: comparison questions, exact answers and linked clarifications. See the header
 * for how this sits beside concerns and candidate decisions. The rows are plain JSON
 * inside the existing schema-1 conversation history: older songs simply have none,
 * and an older Tocco keeps the unknown collection untouched when it rewrites history
 * (it re-encodes the whole root), so no schema bump or migration is needed. */
#include <agent/CollaborationComparisons.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/CollaborationHistory.h>
#include <algorithm>
#include <cmath>
#include <set>

namespace MusiqueBox {
namespace {
juce::var obj() { return juce::var(new juce::DynamicObject()); }
std::string text(const juce::var& v, const char* k) { return v.getProperty(k, "").toString().toStdString(); }
void put(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }
juce::String now() { return juce::Time::getCurrentTime().toISO8601(true); }
juce::String clip(const juce::var& v, int bytes) { return v.toString().substring(0, bytes); }

// The only answers a person can give. "not_now" is a real answer that carries no preference,
// so a declined or postponed listen is recorded without labelling anything.
const std::set<std::string>& choices() {
    static const std::set<std::string> c{"original", "option", "neither", "no_preference", "not_now"};
    return c;
}
// Observation kinds are kept apart because each one means something different: a defect
// is about sound, suitability about this use, taste about liking, usefulness about the workflow.
const char* const kObservationKinds[] = {"suitability", "defects", "taste", "usefulness"};

juce::Array<juce::var>* rowsOf(juce::var& root) {
    if (!root.getProperty("comparisons", {}).isArray()) put(root, "comparisons", juce::Array<juce::var>{});
    return root.getDynamicObject()->getProperty("comparisons").getArray();
}
juce::var* findComparison(juce::var& root, const std::string& id) {
    for (auto& row : *rowsOf(root)) if (text(row, "id") == id) return &row;
    return nullptr;
}
const juce::var* findIntention(const juce::var& root, const std::string& id) {
    if (auto* rows = root.getProperty("intentions", {}).getArray())
        for (const auto& row : *rows) if (text(row, "id") == id) return &row;
    return nullptr;
}
bool boundedText(const juce::var& data, const char* key, size_t maxBytes, bool required) {
    const auto value = text(data, key);
    return value.size() <= maxBytes && (!required || !value.empty());
}
} // namespace

namespace {
/** Copy the concern's range and named objects so the record stays readable after edits. */
bool attachScope(const juce::var& root, const ProjectState& p, juce::var& row, std::string& error) {
    const auto intentionId = text(row, "intention_id");
    if (!intentionId.empty()) {
        const auto* intention = findIntention(root, intentionId);
        if (!intention) { error = "That concern is not in this song's history."; return false; }
        for (const auto* key : {"start_beat", "end_beat", "affected_ids", "protected_ids"})
            put(row, key, intention->getProperty(key, {}));
        return true;
    }
    juce::Array<juce::var> affected;
    for (const auto& id : p.selection.selectedRegionIds) affected.add(juce::String(id));
    put(row, "affected_ids", affected); put(row, "protected_ids", juce::Array<juce::var>{});
    return true;
}
/** A new, unanswered comparison. Its artifacts were resolved by prepareComparisonAsk. */
bool ask(juce::var& root, const ProjectState& p, const juce::var& data, std::string& id, std::string& error) {
    if (!boundedText(data, "question", 512, true) || !boundedText(data, "use_case", 256, false)
        || !boundedText(data, "asked_by", 128, true)) {
        error = "A comparison needs the exact question (1..512 bytes) and who asked it; use case at most 256 bytes.";
        return false;
    }
    const auto offered = data.getProperty("offered", {});
    if (!offered.isArray() || offered.getArray()->isEmpty() || offered.getArray()->size() > kMaxOfferedOptions) {
        error = "A comparison offers 1..8 options alongside the original."; return false;
    }
    auto row = obj(); id = "comparison_" + juce::Uuid().toString().toStdString();
    put(row, "id", juce::String(id)); put(row, "status", "asked");
    for (const auto* key : {"question", "use_case", "asked_by", "intention_id"}) put(row, key, data.getProperty(key, ""));
    put(row, "start_beat", data.getProperty("start_beat", 0.0)); put(row, "end_beat", data.getProperty("end_beat", 0.0));
    put(row, "original_playback_started", data.getProperty("original_playback_started", false));
    put(row, "question_source", text(data, "question_source") == "reconstructed" ? "reconstructed" : "asked");
    put(row, "offered", offered); put(row, "source_revision", juce::String(focusedSongRevision(p)));
    put(row, "asked_at", now()); put(row, "generation", data.getProperty("generation", 0));
    put(row, "responses", juce::Array<juce::var>{}); put(row, "clarifications", juce::Array<juce::var>{});
    if (!attachScope(root, p, row, error)) return false;
    rowsOf(root)->add(row); return true;
}
} // namespace

namespace {
/** Keep only the observation kinds the person actually stated, verbatim. */
bool statedObservations(const juce::var& data, juce::var& out, std::string& error) {
    out = obj();
    const auto given = data.getProperty("observations", {});
    if (given.isVoid()) return true;
    if (!given.getDynamicObject()) { error = "Observations must be an object of the person's own words."; return false; }
    for (const auto& property : given.getDynamicObject()->getProperties()) {
        const auto kind = property.name.toString().toStdString();
        const bool known = std::any_of(std::begin(kObservationKinds), std::end(kObservationKinds),
            [&](const char* k) { return kind == k; });
        if (!known) { error = "Observation '" + kind + "' is not suitability, defects, taste or usefulness."; return false; }
        if (!property.value.isString() || property.value.toString().getNumBytesAsUTF8() > 512) {
            error = "Each observation is the person's own words, at most 512 bytes."; return false;
        }
        if (property.value.toString().isNotEmpty()) put(out, kind.c_str(), property.value);
    }
    return true;
}
bool offeredContains(const juce::var& row, const std::string& proposalId) {
    if (auto* offered = row.getProperty("offered", {}).getArray())
        for (const auto& option : *offered) if (text(option, "proposal_id") == proposalId) return true;
    return false;
}
/** Validate the chosen answer against what was actually offered. */
bool validChoice(const juce::var& row, const juce::var& data, std::string& error) {
    const auto choice = text(data, "choice");
    if (!choices().count(choice)) {
        error = "No response supplies no label. Answer original, option, neither, no_preference or not_now, or record nothing.";
        return false;
    }
    if (choice == "option" && !offeredContains(row, text(data, "proposal_id"))) {
        error = "Choose one of the options this question offered."; return false;
    }
    if (choice != "option" && !text(data, "proposal_id").empty()) {
        error = "Only an 'option' answer names a proposal."; return false;
    }
    return true;
}
} // namespace

namespace {
/** Append an answer. A later answer is a change of mind: the earlier one stays. */
bool respond(juce::var& row, const juce::var& data, std::string& error) {
    if (!validChoice(row, data, error)) return false;
    if (!boundedText(data, "words", 1024, false) || !boundedText(data, "responder", 128, true)) {
        error = "A response needs who answered; their own words are optional, at most 1024 bytes."; return false;
    }
    auto* responses = row.getProperty("responses", {}).getArray();
    if (!responses || responses->size() >= kMaxComparisonEntries) {
        error = "This comparison already holds 16 answers; ask the question again as a new comparison."; return false;
    }
    juce::var observations;
    if (!statedObservations(data, observations, error)) return false;
    auto answer = obj();
    for (const auto* key : {"choice", "proposal_id", "words", "responder"}) put(answer, key, data.getProperty(key, ""));
    put(answer, "observations", observations); put(answer, "at", now());
    put(answer, "generation", data.getProperty("generation", 0));
    responses->add(answer); put(row, "status", "answered");
    put(row, "generation", data.getProperty("generation", 0)); return true;
}
/** Append a clarification or correction linked to the question or an answer; never overwrite. */
bool clarify(juce::var& row, const juce::var& data, std::string& error) {
    const auto kind = text(data, "kind").empty() ? std::string("clarification") : text(data, "kind");
    const auto refersTo = text(data, "refers_to").empty() ? std::string("response") : text(data, "refers_to");
    if (!boundedText(data, "words", 1024, true) || !boundedText(data, "author", 128, true)
        || (kind != "clarification" && kind != "correction") || (refersTo != "question" && refersTo != "response")) {
        error = "A clarification needs words (1..1024 bytes), an author, kind clarification|correction and refers_to question|response.";
        return false;
    }
    auto* notes = row.getProperty("clarifications", {}).getArray();
    if (!notes || notes->size() >= kMaxComparisonEntries) { error = "This comparison already holds 16 clarifications."; return false; }
    auto note = obj();
    for (const auto* key : {"words", "author", "source"}) put(note, key, data.getProperty(key, ""));
    put(note, "kind", juce::String(kind)); put(note, "refers_to", juce::String(refersTo));
    put(note, "at", now()); put(note, "generation", data.getProperty("generation", 0));
    notes->add(note); put(row, "generation", data.getProperty("generation", 0)); return true;
}
} // namespace

bool applyComparisonAction(juce::var& root, const ProjectState& project, const std::string& action,
    const juce::var& data, std::string& id, std::string& error) {
    if (action == "ask") return ask(root, project, data, id, error);
    id = text(data, "comparison_id");
    auto* row = findComparison(root, id);
    if (!row) { error = "Comparison '" + id + "' is not in this song's history."; return false; }
    if (action == "respond") return respond(*row, data, error);
    if (action == "clarify") return clarify(*row, data, error);
    error = "Unknown comparison action."; return false;
}

namespace {
bool validEntries(const juce::var& rows, bool answers) {
    if (!rows.isArray() || rows.getArray()->size() > kMaxComparisonEntries) return false;
    for (const auto& entry : *rows.getArray()) {
        if (!entry.getDynamicObject()) return false;
        if (answers && !choices().count(text(entry, "choice"))) return false;
        if (!answers && text(entry, "words").empty()) return false;
    }
    return true;
}
bool validComparison(const juce::var& row) {
    const auto status = text(row, "status");
    return row.getDynamicObject() && !text(row, "id").empty() && text(row, "id").size() <= 128
        && (status == "asked" || status == "answered") && !text(row, "question").empty()
        && text(row, "question").size() <= 512 && row.getProperty("offered", {}).isArray()
        && validEntries(row.getProperty("responses", {}), true)
        && validEntries(row.getProperty("clarifications", {}), false)
        && (status == "asked") == row.getProperty("responses", {}).getArray()->isEmpty();
}
} // namespace

bool validateComparisons(const juce::var& root, std::string& error) {
    const auto rows = root.getProperty("comparisons", {});
    if (rows.isVoid()) return true;
    if (!rows.isArray() || rows.getArray()->size() > kMaxComparisons) {
        error = "Comparison history exceeds its bound of 64."; return false;
    }
    std::set<std::string> ids;
    for (const auto& row : *rows.getArray())
        if (!validComparison(row) || !ids.insert(text(row, "id")).second) {
            error = "Invalid or duplicate comparison record."; return false;
        }
    return true;
}

void retainComparisons(juce::var& root) {
    // Songs that never asked a question keep their history exactly as before.
    if (!root.getProperty("comparisons", {}).isArray()) return;
    auto* rows = rowsOf(root);
    while (rows->size() > kMaxComparisons) {
        int index = -1;
        for (int i = 0; i < rows->size() && index < 0; ++i) if (text(rows->getReference(i), "status") == "answered") index = i;
        if (index < 0) index = 0;   // all unanswered: the oldest question goes, and the counter says so
        rows->remove(index);
        put(root, "expired_comparisons", static_cast<int>(root.getProperty("expired_comparisons", 0)) + 1);
    }
}

namespace {
/** The exact rendered files for one option, from the job Tocco itself ran. */
juce::var renderedEvidence(const CollaborationProposal& p, const JobQueue& queue) {
    if (!p.previewEvidenceJson.empty()) return juce::JSON::parse(juce::String(p.previewEvidenceJson));
    Job job;
    if (!p.previewJobId.empty() && queue.getJob(p.previewJobId, job) && job.status == JobStatus::Done)
        return juce::JSON::parse(juce::String(job.resultRef));
    return {};
}
juce::var offeredOption(const CollaborationProposal& p, const JobQueue& queue, const juce::var& started) {
    auto option = obj(); const auto evidence = renderedEvidence(p, queue);
    put(option, "proposal_id", juce::String(p.id)); put(option, "author", juce::String(p.author));
    put(option, "expected_effect", clip(juce::String(p.expectedEffect), 160));
    const bool rendered = static_cast<bool>(evidence.getProperty("ok", false));
    put(option, "artifact_status", rendered ? "rendered" : "not_rendered");
    put(option, "original_sha256", evidence.getProperty("original_file", {}).getProperty("sha256", ""));
    put(option, "candidate_sha256", evidence.getProperty("candidate_file", {}).getProperty("sha256", ""));
    // "Started" means playback was requested, not that anyone listened to the whole passage (R30 s2).
    const auto ids = started.getProperty("candidates", {});
    put(option, "playback_started", ids.isArray() && ids.getArray()->contains(juce::String(p.id)));
    put(option, "expanded_scope", p.expandedScope);
    return option;
}
/** An option saved in an earlier session: its record still holds the rendered file identities. */
juce::var offeredFromHistory(const ProjectState& project, const std::string& id, double& lo, double& hi,
    std::string& intention) {
    const auto root = collaborationHistory(project);
    if (auto* rows = root.getProperty("candidates", {}).getArray())
        for (const auto& row : *rows) if (text(row, "id") == id) {
            auto option = obj(); const auto evidence = row.getProperty("preview_evidence", {});
            put(option, "proposal_id", juce::String(id)); put(option, "author", row.getProperty("author", ""));
            put(option, "expected_effect", clip(row.getProperty("expected_effect", ""), 160));
            put(option, "artifact_status", evidence.getProperty("candidate_file", {}).isObject() ? "rendered" : "not_rendered");
            put(option, "original_sha256", evidence.getProperty("original_file", {}).getProperty("sha256", ""));
            put(option, "candidate_sha256", evidence.getProperty("candidate_file", {}).getProperty("sha256", ""));
            put(option, "playback_started", false); put(option, "from_saved_history", true);
            put(option, "expanded_scope", text(row, "expanded_scope") == "selected_tracks_whole_song");
            lo = row.getProperty("range_start_beat", 0.0); hi = row.getProperty("range_end_beat", 0.0);
            intention = text(row, "intention_id"); return option;
        }
    return {};
}
/** Live options first (exact preview job); otherwise the saved record from an earlier session. */
juce::var offeredById(const ProjectState& project, const JobQueue& queue, const std::string& id,
    const juce::var& started, double& lo, double& hi, std::string& intention) {
    const auto* p = CollaborationWorkspace::instance().find(id);
    if (p && p->projectId == project.projectId) {
        lo = p->startBeat; hi = p->endBeat; intention = p->intentionId; return offeredOption(*p, queue, started);
    }
    return offeredFromHistory(project, id, lo, hi, intention);
}
/** The concern a question is about. An agent may leave it out, but the options already answer one:
 * use it, so the agent route records the same protection the window does (Rule 21). A question
 * cannot quietly re-scope options to a different concern, and options of two concerns are two questions. */
bool resolveIntention(const std::string& named, const std::set<std::string>& answered, std::string& out, std::string& error) {
    if (answered.size() > 1) { error = "These options answer different concerns; ask about one concern at a time."; return false; }
    if (!named.empty() && !answered.empty() && *answered.begin() != named) {
        error = "Those options answer a different concern than the one named; leave intention_id out or name theirs."; return false;
    }
    out = named.empty() && !answered.empty() ? *answered.begin() : named; return true;
}
} // namespace

juce::var prepareComparisonAsk(const ProjectState& project, const JobQueue& queue,
    const juce::var& args, std::string& error) {
    const auto ids = args.getProperty("proposal_ids", {});
    if (!ids.isArray() || ids.getArray()->isEmpty() || ids.getArray()->size() > kMaxOfferedOptions) {
        error = "Name the 1..8 options this question is about."; return {};
    }
    juce::Array<juce::var> offered; std::set<std::string> seen, answered;
    double lo = 0.0, hi = 0.0;
    for (const auto& id : *ids.getArray()) {
        std::string intention;
        auto option = offeredById(project, queue, id.toString().toStdString(), args.getProperty("playback_started", {}), lo, hi, intention);
        if (!intention.empty()) answered.insert(intention);
        if (!option.isObject() || !seen.insert(id.toString().toStdString()).second) {
            error = "Option '" + id.toString().toStdString() + "' is not a distinct option of this song."; return {};
        }
        offered.add(option);
    }
    auto data = obj();
    // Without a linked concern, the last named option's own range is the passage being compared.
    put(data, "start_beat", lo); put(data, "end_beat", hi);
    for (const auto* key : {"question", "use_case", "asked_by", "question_source"})
        put(data, key, args.getProperty(key, ""));
    std::string intention;
    if (!resolveIntention(text(args, "intention_id"), answered, intention, error)) return {};
    put(data, "intention_id", juce::String(intention));
    put(data, "original_playback_started", args.getProperty("playback_started", {}).getProperty("original", false));
    put(data, "offered", offered); return data;
}

namespace {
std::string nameOf(const ProjectState& p, const std::string& id) {
    for (const auto& t : p.tracks) {
        if (t.id == id) return "track \"" + (t.name.empty() ? t.id : t.name) + "\"";
        for (const auto& r : t.regions) {
            if (r.id == id) return "region \"" + (r.name.empty() ? r.id : r.name) + "\" on \"" + (t.name.empty() ? t.id : t.name) + "\"";
            for (const auto& n : r.midiNotes) if (n.id == id) return "a note in \"" + (r.name.empty() ? r.id : r.name) + "\"";
        }
    }
    return "\"" + id + "\" (no longer in the song)";
}
/** Names of ids, leaving out any in `except` (a protected region is never also listed as changeable). */
std::string listNames(const ProjectState& p, const juce::var& ids, const juce::var& except = {}) {
    std::string out;
    if (auto* a = ids.getArray()) for (const auto& id : *a) {
        if (except.getArray() && except.getArray()->contains(id)) continue;
        out += (out.empty() ? "" : ", ") + nameOf(p, id.toString().toStdString());
    }
    return out;
}
/** "Option A "Wide voicing"": the letter follows this question's order, so the option's own name rides with it. */
std::string optionLabel(char letter, const juce::var& option) {
    const auto name = option.getProperty("expected_effect", "").toString().substring(0, 40).toStdString();
    return std::string("Option ") + letter + (name.empty() ? "" : " \"" + name + "\"");
}
std::string beatsText(const juce::var& row) {
    const double lo = row.getProperty("start_beat", 0.0), hi = row.getProperty("end_beat", 0.0);
    // People count beats from 1: a passage from 0.0 up to 8.0 is "beats 1 to 8" (the end is where beat 8 finishes).
    return "beats " + juce::String(lo + 1.0, 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString()
        + " to " + juce::String(hi, 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString();
}
std::string shortHash(const juce::var& hash) {
    const auto h = hash.toString().toStdString();
    return h.empty() ? "not rendered" : "file #" + h.substr(0, 8);
}
} // namespace

std::vector<std::string> describeComparisonScope(const ProjectState& project, const juce::var& comparison) {
    std::vector<std::string> lines;
    const auto affected = listNames(project, comparison.getProperty("affected_ids", {}), comparison.getProperty("protected_ids", {}));
    const auto protectedNames = listNames(project, comparison.getProperty("protected_ids", {}));
    lines.push_back("May change: " + (affected.empty() ? std::string("nothing named") : affected) + ", " + beatsText(comparison) + ".");
    lines.push_back("Stays exactly as it was: " + (protectedNames.empty() ? std::string("nothing named") : protectedNames) + ".");
    if (auto* offered = comparison.getProperty("offered", {}).getArray()) {
        std::string heard = "Heard files: Original " + shortHash(offered->isEmpty() ? juce::var() : offered->getReference(0).getProperty("original_sha256", ""));
        char letter = 'A';
        for (const auto& option : *offered) heard += ", " + optionLabel(letter++, option) + " " + shortHash(option.getProperty("candidate_sha256", ""));
        lines.push_back(heard + ".");
    }
    if (auto* offered = comparison.getProperty("offered", {}).getArray()) {
        char letter = 'A';
        // Broader scope is said out loud, never left for the person to discover after Keep.
        for (const auto& option : *offered) {
            if (static_cast<bool>(option.getProperty("expanded_scope", false)))
                lines.push_back(std::string("Option ") + letter + " also changes the selected tracks outside these beats.");
            ++letter;
        }
    }
    if (text(comparison, "use_case").size()) lines.push_back("Asked for: " + text(comparison, "use_case") + ".");
    return lines;
}

std::vector<std::string> describeOptionScope(const ProjectState& project, const JobQueue& queue, const std::string& proposalId) {
    const auto* p = CollaborationWorkspace::instance().find(proposalId);
    if (!p || p->projectId != project.projectId) return {};
    auto args = obj(); std::string error;
    put(args, "proposal_ids", juce::Array<juce::var>{juce::String(proposalId)});
    auto row = prepareComparisonAsk(project, queue, args, error);
    if (!row.isObject()) return {};
    put(row, "intention_id", juce::String(p->intentionId));
    const auto root = collaborationHistory(project);
    if (!attachScope(root, project, row, error)) return {error};
    return describeComparisonScope(project, row);
}

std::string comparisonMeaning(const juce::var& c) {
    return "This answers only \"" + text(c, "question") + "\""
        + (text(c, "use_case").empty() ? std::string() : " (for " + text(c, "use_case") + ")")
        + ". It is not an overall quality verdict on any option, not a judgement of the collaboration and not a "
          "lasting taste rule. Keep/Reject/Defer actions are recorded separately on each option.";
}

namespace {
juce::var latest(const juce::var& rows) {
    auto* a = rows.getArray();
    return a && !a->isEmpty() ? a->getLast() : juce::var();
}
/** One bounded handoff entry: the question, the current answer and the latest clarification. */
juce::var comparisonSummary(const juce::var& c) {
    auto out = obj();
    for (const auto* key : {"id", "status", "question_source", "intention_id"}) put(out, key, c.getProperty(key, ""));
    put(out, "question", clip(c.getProperty("question", ""), 240)); put(out, "use_case", clip(c.getProperty("use_case", ""), 120));
    const auto answer = latest(c.getProperty("responses", {}));
    if (answer.isObject()) {
        auto current = obj();
        for (const auto* key : {"choice", "proposal_id", "responder"}) put(current, key, answer.getProperty(key, ""));
        put(current, "words", clip(answer.getProperty("words", ""), 200));
        put(current, "observations_stated", answer.getProperty("observations", {}));
        put(out, "current_response", current);
    } else put(out, "current_response", "none yet: nothing is labelled");
    put(out, "response_count", c.getProperty("responses", {}).getArray() ? c.getProperty("responses", {}).getArray()->size() : 0);
    const auto note = latest(c.getProperty("clarifications", {}));
    if (note.isObject()) put(out, "latest_clarification", clip(note.getProperty("words", ""), 280));
    put(out, "clarification_count", c.getProperty("clarifications", {}).getArray() ? c.getProperty("clarifications", {}).getArray()->size() : 0);
    put(out, "meaning", juce::String(comparisonMeaning(c)));
    return out;
}
} // namespace

juce::Array<juce::var> comparisonHandoff(const juce::var& root, int count) {
    juce::Array<juce::var> out;
    if (auto* rows = root.getProperty("comparisons", {}).getArray())
        for (int i = rows->size(); --i >= 0 && out.size() < count;) out.add(comparisonSummary(rows->getReference(i)));
    return out;
}

std::vector<std::string> comparisonsMentioning(const juce::var& root, const std::string& proposalId) {
    std::vector<std::string> ids;
    if (auto* rows = root.getProperty("comparisons", {}).getArray())
        for (const auto& row : *rows) if (offeredContains(row, proposalId)) ids.push_back(text(row, "id"));
    return ids;
}

namespace {
/** Only these request fields reach the stored answer or note; everything else is ignored. */
juce::var answerFields(const juce::var& args) {
    auto data = obj();
    for (const auto* key : {"comparison_id", "choice", "proposal_id", "words", "responder", "observations",
                            "author", "kind", "refers_to", "source"})
        if (args.hasProperty(key)) put(data, key, args.getProperty(key, {}));
    return data;
}
/** Build the request for one action, or explain why it cannot be recorded. */
juce::var comparisonRequest(const ProjectState& live, const JobQueue& queue, const juce::var& args,
    const std::string& action, std::string& error) {
    if (text(args, "project_id") != live.projectId) { error = "Comparison request belongs to another song."; return {}; }
    if (action == "respond" || action == "clarify") return answerFields(args);
    if (action != "ask") { error = "Comparison action must be ask, respond or clarify."; return {}; }
    // Asking pins the heard files, so the question must be about the music as it is now.
    if (text(args, "source_revision") != focusedSongRevision(live)) {
        error = "The song changed since these options were made; ask about fresh options."; return {};
    }
    return prepareComparisonAsk(live, queue, args, error);
}
juce::var storedComparison(const ProjectState& live, const std::string& id) {
    auto root = collaborationHistory(live);
    if (auto* row = findComparison(root, id)) return *row;
    return {};
}
} // namespace

ProposalResult recordComparison(ProjectState& live, UndoStack& history, const JobQueue& queue, const juce::var& args) {
    if (!args.getDynamicObject()) return {{}, "Comparison request must be an object."};
    const auto action = text(args, "action");
    std::string error;
    auto data = comparisonRequest(live, queue, args, action, error);
    if (!error.empty()) return {{}, error};
    std::string id;   // read back through executeDirect: the command object is not ours after the call
    if (!history.executeDirect(std::make_unique<CollaborationHistoryCommand>(action, data), live, &id))
        return {{}, history.getLastErrorMsg()};
    const auto row = storedComparison(live, id);
    auto out = obj(); juce::Array<juce::var> scope;
    for (const auto& line : describeComparisonScope(live, row)) scope.add(juce::String(line));
    put(out, "comparison_id", juce::String(id)); put(out, "status", row.getProperty("status", ""));
    put(out, "scope", scope); put(out, "meaning", juce::String(comparisonMeaning(row)));
    put(out, "save_needed", "Save the song to keep this answer.");
    return {out, {}};
}

} // namespace MusiqueBox
