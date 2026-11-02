/** Durable conversation metadata shares the project transaction. History has a
 * documented rolling retention window; candidate song copies and preview files
 * never enter it. Queries are pure and return at most 8 KiB per page. */
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationComparisons.h>
#include <agent/FocusedMusicalContext.h>
#include <shadow/ShadowState.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <set>

namespace MusiqueBox {
namespace {
juce::var obj() { return juce::var(new juce::DynamicObject()); }
std::string text(const juce::var& v, const char* k) { return v.getProperty(k, "").toString().toStdString(); }
void put(juce::var& v, const char* k, const juce::var& x) { v.getDynamicObject()->setProperty(k, x); }
std::string encode(const juce::var& v) { return juce::JSON::toString(v, true).toStdString(); }
juce::var copy(const juce::var& v) { return juce::JSON::parse(juce::String(encode(v))); }
std::string revision(const ProjectState& p) {
    const auto json = encode(collaborationHistory(p));
    return juce::SHA256(json.data(), json.size()).toHexString().toStdString();
}
juce::var summary(juce::var row) {
    row = copy(row);
    for (const auto* k : {"operations", "preview_evidence", "rendered_evidence", "protected_snapshot"}) row.getDynamicObject()->removeProperty(k);
    return row;
}
bool active(const juce::var& r) { return text(r, "status") == "prepared"; }
bool validIds(const juce::var& ids) {
    if (!ids.isArray() || ids.getArray()->size() > 32) return false;
    std::set<std::string> unique;
    for (const auto& id : *ids.getArray())
        if (!id.isString() || id.toString().isEmpty() || id.toString().getNumBytesAsUTF8() > 128
            || !unique.insert(id.toString().toStdString()).second) return false;
    return true;
}
bool validRow(const juce::var& row, bool intentionRow) {
    if (!row.getDynamicObject() || text(row, "id").empty() || text(row, "id").size() > 128
        || encode(row).size() > 160 * 1024) return false;
    const auto status = text(row, "status");
    if (intentionRow) {
        const double lo = row.getProperty("start_beat", -1.0), hi = row.getProperty("end_beat", -1.0);
        return (status == "active" || status == "archived" || status == "cleared")
            && std::isfinite(lo) && std::isfinite(hi) && lo >= 0 && hi > lo
            && text(row, "wording").size() <= 512 && text(row, "author").size() <= 128
            && validIds(row.getProperty("protected_ids", {})) && validIds(row.getProperty("affected_ids", {}));
    }
    return status == "prepared" || status == "rejected" || status == "deferred" || status == "accepted" || status == "undone";
}
juce::var* find(juce::var& root, const char* collection, const std::string& id) {
    auto* rows = root.getDynamicObject()->getProperty(collection).getArray();
    if (rows) for (auto& row : *rows) if (text(row, "id") == id) return &row;
    return nullptr;
}
std::string protectedState(const ProjectState& p, const juce::var& ids) {
    auto music = p; music.collaborationHistoryJson.clear(); music.collaborationDecisions.clear();
    auto serialized = juce::JSON::parse(juce::String(serializeProject(music, 0.0, false)));
    std::map<std::string, juce::Array<juce::var>> grouped;
    // Snapshot exact selected objects using the project's canonical serializer, including MIDI expression.
    std::function<void(const juce::var&)> walk = [&](const juce::var& v) {
        if (auto* a = v.getArray()) { for (const auto& x : *a) walk(x); return; }
        if (auto* o = v.getDynamicObject()) {
            const auto id = o->getProperty("id");
            // An active note also occurs in its saved take; protect both copies as one identity.
            if (!id.isVoid() && ids.getArray() && ids.getArray()->contains(id))
                grouped[id.toString().toStdString()].add(v);
            for (const auto& property : o->getProperties()) walk(property.value);
        }
    };
    walk(serialized);
    juce::Array<juce::var> matches;
    for (const auto& entry : grouped) { auto row = obj(); put(row, "id", juce::String(entry.first)); put(row, "copies", entry.second); matches.add(row); }
    return encode(matches);
}
/** Validate the person's text and explicit protection without interpreting their words. */
bool intentionInput(const ProjectState& p, juce::var& data, std::string& error) {
    const double lo = data.getProperty("start_beat", -1.0), hi = data.getProperty("end_beat", -1.0);
    if (text(data, "wording").empty() || text(data, "wording").size() > 512 || text(data, "author").empty()
        || text(data, "author").size() > 128 || !std::isfinite(lo) || !std::isfinite(hi) || lo < 0 || hi <= lo) {
        error = "Intention needs wording (1..512 bytes), author and a finite selected range."; return false;
    }
    const auto ids = data.getProperty("protected_ids", juce::Array<juce::var>{});
    if (!validIds(ids)) { error = "Protect at most 32 unique named objects."; return false; }
    if (juce::JSON::parse(juce::String(protectedState(p, ids))).getArray()->size() != ids.getArray()->size()) {
        error = "Protected object is missing or duplicated; use exact track, region or note IDs."; return false;
    }
    juce::Array<juce::var> affected;
    for (const auto& id : p.selection.selectedRegionIds) affected.add(juce::String(id));
    if (affected.isEmpty()) for (const auto& id : p.selection.selectedTrackIds) affected.add(juce::String(id));
    if (affected.size() > 32) { error = "An intention can affect at most 32 objects; select a smaller passage."; return false; }
    if (affected.isEmpty()) { error = "Select the tracks or regions this intention may change."; return false; }
    put(data, "affected_ids", affected); put(data, "protected_ids", ids); return true;
}
/** Archive preserves wording; clear removes wording and protection from this concern. */
bool retireIntention(juce::var& root, juce::var* existing, const std::string& action,
    const juce::var& data, const std::string& id, std::string& error) {
    if (!existing) { error = "Intention not found for this song."; return false; }
    put(*existing, "status", action == "clear" ? "cleared" : "archived");
    put(*existing, "generation", data.getProperty("generation", 0));
    put(*existing, "updated_at", juce::Time::getCurrentTime().toISO8601(true));
    if (action == "clear") { put(*existing, "wording", ""); put(*existing, "protected_ids", juce::Array<juce::var>{}); }
    if (text(root, "active_intention") == id) put(root, "active_intention", "");
    return true;
}
bool intention(juce::var& root, const ProjectState& p, const std::string& action,
               juce::var data, std::string& id, std::string& error) {
    id = text(data, "intention_id"); auto* existing = find(root, "intentions", id);
    if (action == "revise" && !existing) { error = "Intention not found for this song."; return false; }
    if (action == "archive" || action == "clear") return retireIntention(root, existing, action, data, id, error);
    if (!intentionInput(p, data, error)) return false;
    int activeCount = 0;
    for (const auto& row : *root.getProperty("intentions", {}).getArray()) if (text(row, "status") == "active") ++activeCount;
    if ((!existing || text(*existing, "status") != "active") && activeCount >= 16) {
        error = "Active intention limit is 16; archive a concern to free capacity."; return false;
    }
    if (!existing) id = "intention_" + juce::Uuid().toString().toStdString();
    put(data, "id", juce::String(id)); put(data, "status", "active");
    put(data, "created_at", existing ? existing->getProperty("created_at", "") : juce::var(juce::Time::getCurrentTime().toISO8601(true)));
    put(data, "updated_at", juce::Time::getCurrentTime().toISO8601(true));
    put(data, "source_revision", juce::String(focusedSongRevision(p)));
    if (existing) *existing = data; else root.getDynamicObject()->getProperty("intentions").getArray()->add(data);
    put(root, "active_intention", juce::String(id)); return true;
}

void retain(juce::var& root) {
    auto* intentions = root.getDynamicObject()->getProperty("intentions").getArray();
    while (intentions->size() > 64) {
        for (int i = 0; i < intentions->size(); ++i) if (text(intentions->getReference(i), "status") != "active") {
            intentions->remove(i);
            put(root, "expired_intentions", static_cast<int>(root.getProperty("expired_intentions", 0)) + 1); break;
        }
    }
    auto* rows = root.getDynamicObject()->getProperty("candidates").getArray();
    while (rows->size() > 256 || encode(root).size() > 4 * 1024 * 1024) {
        int index = -1;
        for (int i = 0; i < rows->size(); ++i) if (!active(rows->getReference(i))) { index = i; break; }
        if (index < 0) break;
        rows->remove(index); put(root, "expired_records", static_cast<int>(root.getProperty("expired_records", 0)) + 1);
    }
}
/** The default handoff points to full history instead of repeating operation payloads. */
juce::var handoffDecision(const juce::var& root, const juce::var& row) {
    auto out = obj();
    for (const auto* key : {"id", "status", "intention_id", "source_revision"}) put(out, key, row.getProperty(key, ""));
    for (const auto* key : {"concern", "decision_reason", "expected_effect"})
        put(out, key, row.getProperty(key, "").toString().substring(0, 160));
    put(out, "detail_tool", "read_musical_history"); put(out, "summary_may_be_shortened", true);
    // F75: an action is not an opinion. Point at the question the person was asked instead of guessing why.
    juce::Array<juce::var> asked;
    for (const auto& id : comparisonsMentioning(root, text(row, "id"))) asked.add(juce::String(id));
    if (!asked.isEmpty()) put(out, "comparison_ids", asked);
    return out;
}
/** Older songs retain attribution without inventing missing dates or comparison evidence. */
juce::Array<juce::var> legacyDecisions(const ProjectState& p) {
    juce::Array<juce::var> rows;
    for (const auto& d : p.collaborationDecisions) {
        auto row = obj(); put(row, "id", juce::String(d.proposalId)); put(row, "status", "accepted");
        put(row, "author", juce::String(d.author)); put(row, "service_id", juce::String(d.serviceId));
        put(row, "concern", juce::String(d.concern)); put(row, "explanation", juce::String(d.explanation));
        put(row, "expected_effect", juce::String(d.expectedEffect)); put(row, "source_revision", juce::String(d.sourceRevision));
        put(row, "range_start_beat", d.startBeat); put(row, "range_end_beat", d.endBeat);
        put(row, "generator", juce::JSON::parse(juce::String(d.generatorJson)));
        put(row, "checkpoint_version_id", juce::String(d.checkpointVersionId));
        put(row, "generation", 0); put(row, "migration", "legacy accepted attribution; timestamps and preview unavailable");
        rows.add(row);
    }
    return rows;
}
/** Explicit pruning never removes active work or musical decisions. */
void pruneConcerns(juce::var& root) {
    auto* rows = root.getDynamicObject()->getProperty("intentions").getArray();
    for (int i = rows->size(); --i >= 0;) {
        const auto status = text(rows->getReference(i), "status");
        if (status == "archived" || status == "cleared") rows->remove(i);
    }
}
/** Return one bounded delta/page; continuation indices refer to this exact history revision. */
juce::var historySlice(const juce::var& rows, const juce::var& args, int& next, std::string& error) {
    juce::Array<juce::var> page;
    while (next < rows.getArray()->size() && page.size() < 8) {
        auto row = summary(rows.getArray()->getReference(next));
        if (static_cast<juce::int64>(row.getProperty("generation", 0)) <= static_cast<juce::int64>(args.getProperty("since_generation", -1))) { ++next; continue; }
        auto trial = page; trial.add(row);
        if (encode(trial).size() > 7000) {
            if (page.isEmpty()) { error = "Record exceeds one page; request an explicit history export."; return {}; }
            break;
        }
        page.add(row); ++next;
    }
    return page;
}
/** Region content outside the explicit affected objects cannot change. */
juce::var unaffectedRegions(const ProjectState& project, const juce::var& allowed) {
    juce::Array<juce::var> outside;
    for (const auto& t : project.tracks) {
        if (allowed.getArray() && allowed.getArray()->contains(juce::String(t.id))) continue;
        for (const auto& r : t.regions)
            if (!allowed.getArray() || !allowed.getArray()->contains(juce::String(r.id))) outside.add(juce::String(r.id));
    }
    return outside;
}
} // namespace

juce::var collaborationHistory(const ProjectState& p) {
    if (!p.collaborationHistoryJson.empty()) return juce::JSON::parse(juce::String(p.collaborationHistoryJson));
    auto root = obj(); put(root, "schema_version", 1); put(root, "generation", 0);
    put(root, "intentions", juce::Array<juce::var>{}); put(root, "candidates", legacyDecisions(p));
    put(root, "active_intention", ""); put(root, "expired_records", 0); return root;
}

bool validateCollaborationHistory(const std::string& json, std::string& error) {
    if (json.empty()) return true;
    if (json.size() > 4 * 1024 * 1024) { error = "Collaboration history exceeds 4 MiB."; return false; }
    auto root = juce::JSON::parse(juce::String(json));
    const juce::var schema = root.getProperty("schema_version", {});
    if (!root.getDynamicObject() || !(schema.isInt() || schema.isInt64() || schema.isDouble())
        || static_cast<double>(schema) != 1.0) {
        error = "Unsupported collaboration history schema."; return false;
    }
    for (const auto* key : {"intentions", "candidates"}) {
        auto rows = root.getProperty(key, {}); std::set<std::string> ids;
        if (!rows.isArray() || rows.getArray()->size() > (std::string(key) == "intentions" ? 64 : 256)) {
            error = "Collaboration history collection exceeds its bound."; return false;
        }
        for (const auto& row : *rows.getArray()) {
            if (!validRow(row, std::string(key) == "intentions") || !ids.insert(text(row, "id")).second) {
                error = "Invalid or duplicate collaboration record."; return false;
            }
        }
    }
    return validateComparisons(root, error);
}

CollaborationHistoryCommand::CollaborationHistoryCommand(std::string action, juce::var data)
    : mAction(std::move(action)), mData(copy(data)) {}

bool CollaborationHistoryCommand::execute(ProjectState& p) {
    if (p.projectId.empty()) { mError = "Save this song before recording an intention."; return false; }
    if (!mData.getDynamicObject()) { mError = "Conversation request must be an object."; return false; }
    auto root = collaborationHistory(p);
    const auto generation = static_cast<juce::int64>(root.getProperty("generation", 0)) + 1;
    put(mData, "generation", generation);
    const bool comparison = mAction == "ask" || mAction == "respond" || mAction == "clarify";
    if (!comparison && mAction != "record" && mAction != "create" && mAction != "revise" && mAction != "archive" && mAction != "clear" && mAction != "prune") {
        mError = "Unknown intention action."; return false;
    }
    if (comparison) {
        if (!applyComparisonAction(root, p, mAction, mData, mId, mError)) return false;
    } else if (mAction == "record") {
        if (encode(mData).size() > 160 * 1024) {
            mError = "Candidate history record exceeds 160 KiB; request a smaller passage."; return false;
        }
        mId = text(mData, "id");
        if (auto* row = find(root, "candidates", mId)) *row = mData;
        else root.getDynamicObject()->getProperty("candidates").getArray()->add(mData);
    } else if (mAction == "prune") {
        pruneConcerns(root);
    } else if (!intention(root, p, mAction, mData, mId, mError)) return false;
    put(root, "generation", static_cast<juce::int64>(root.getProperty("generation", 0)) + 1);
    retain(root); retainComparisons(root); auto json = encode(root);
    if (!validateCollaborationHistory(json, mError)) return false;
    p.collaborationHistoryJson = std::move(json); return true;
}

juce::var collaborationHandoff(const ProjectState& p) {
    auto root = collaborationHistory(p), out = obj();
    put(out, "history_revision", juce::String(revision(p))); put(out, "generation", root.getProperty("generation", 0));
    if (auto* row = find(root, "intentions", text(root, "active_intention"))) put(out, "intention", summary(*row));
    juce::Array<juce::var> recent; auto candidates = root.getProperty("candidates", {});
    for (int i = candidates.getArray()->size(); --i >= 0 && recent.size() < 3;) {
        auto row = handoffDecision(root, candidates.getArray()->getReference(i));
        recent.add(row);
    }
    put(out, "recent_decisions", recent); put(out, "expired_records", root.getProperty("expired_records", 0));
    put(out, "recent_comparisons", comparisonHandoff(root, 2));
    put(out, "interpretation_rule", "Keep, Reject and Defer say only whether an option was applied. What the person "
        "was asked and answered is in recent_comparisons; read each answer only as an answer to its own question.");
    put(out, "expired_intentions", root.getProperty("expired_intentions", 0));
    put(out, "detail_tool", "read_musical_history"); put(out, "measurement_status", "not_measured_for_current_revision; invite render_musical_proposal");
    put(out, "native_operations", "list_musical_operations"); put(out, "style_packs", "list_style_packs");
    put(out, "provider", "Native operations available offline; external provider identity/cost is recorded per proposal, not inferred.");
    return out;
}

juce::var collaborationHistoryPage(const ProjectState& p, const juce::var& args, std::string& error) {
    const auto expected = text(args, "history_revision");
    if (text(args, "project_id").empty()) {   // say what is missing instead of calling it "stale"
        error = "read_musical_history needs project_id (from get_selected_musical_context)."; return {};
    }
    if (static_cast<int>(args.getProperty("offset", 0)) > 0 && expected.empty()) {
        error = "History continuation needs the previous page's history_revision."; return {};
    }
    if ((!expected.empty() && expected != revision(p)) || text(args, "project_id") != p.projectId) {
        error = "History reference is stale or belongs to another song."; return {};
    }
    auto root = collaborationHistory(p), out = obj();
    if (static_cast<bool>(args.getProperty("export", false))) { put(root, "project_id", juce::String(p.projectId)); return root; }
    const auto collection = text(args, "collection");
    auto rows = root.getProperty(collection == "intentions" || collection == "comparisons" ? collection.c_str() : "candidates", {});
    if (!rows.isArray()) rows = juce::Array<juce::var>{};
    const int offset = args.getProperty("offset", 0);
    if (offset < 0 || offset > rows.getArray()->size()) { error = "Invalid history offset."; return {}; }
    int next = offset; auto page = historySlice(rows, args, next, error);
    if (!error.empty()) return {};
    put(out, "project_id", juce::String(p.projectId)); put(out, "history_revision", juce::String(revision(p)));
    put(out, "records", page); put(out, "next_offset", next < rows.getArray()->size() ? next : -1);
    put(out, "history_gap_possible", static_cast<int>(root.getProperty("expired_records", 0)) > 0
        || static_cast<int>(root.getProperty("expired_intentions", 0)) > 0
        || static_cast<int>(root.getProperty("expired_comparisons", 0)) > 0);
    put(out, "source_revision", juce::String(focusedSongRevision(p)));
    put(out, "total", rows.getArray()->size()); put(out, "generation", root.getProperty("generation", 0)); return out;
}

bool validateIntentionScope(const ProjectState& before, const ProjectState& after,
    const std::string& id, double lo, double hi, bool expanded, std::string& error) {
    if (id.empty()) return true;
    auto root = collaborationHistory(before); auto* row = find(root, "intentions", id);
    if (!row || text(*row, "status") != "active") { error = "Intention is missing or archived."; return false; }
    if (expanded || lo < static_cast<double>(row->getProperty("start_beat", 0.0))
        || hi > static_cast<double>(row->getProperty("end_beat", 0.0))) {
        error = "Candidate exceeds the intention's declared scope."; return false;
    }
    const auto outside = unaffectedRegions(before, row->getProperty("affected_ids", {}));
    if (protectedState(before, outside) != protectedState(after, outside)) {
        error = "Candidate exceeds the intention's affected objects."; return false;
    }
    const auto ids = row->getProperty("protected_ids", {});
    if (protectedState(before, ids) != protectedState(after, ids)) {
        error = "Candidate changes a protected object; preserve the named melody/rhythm."; return false;
    }
    return true;
}

void preserveCollaborationHistory(const ProjectState& current, ProjectState& restored) {
    restored.collaborationHistoryJson = current.collaborationHistoryJson;
    auto root = collaborationHistory(current); auto* rows = root.getDynamicObject()->getProperty("candidates").getArray();
    for (auto& row : *rows) if (text(row, "status") == "accepted" || text(row, "status") == "undone") {
        const bool kept = std::any_of(restored.collaborationDecisions.begin(), restored.collaborationDecisions.end(),
            [&](const auto& d) { return d.proposalId == text(row, "id"); });
        const bool wasKept = std::any_of(current.collaborationDecisions.begin(), current.collaborationDecisions.end(),
            [&](const auto& d) { return d.proposalId == text(row, "id"); });
        if (kept || wasKept) {
            const auto status = kept ? "accepted" : "undone";
            if (text(row, "status") != status) {
                const auto next = static_cast<juce::int64>(root.getProperty("generation", 0)) + 1;
                put(root, "generation", next); put(row, "generation", next);
                put(row, "updated_at", juce::Time::getCurrentTime().toISO8601(true)); put(row, "status", status);
            }
        }
    }
    if (!current.collaborationHistoryJson.empty() || !current.collaborationDecisions.empty()) restored.collaborationHistoryJson = encode(root);
}
} // namespace MusiqueBox
