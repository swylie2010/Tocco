/**
 * JobReply.h -- how much of a finished job's answer goes into a get_job or list_jobs reply.
 *
 * WHY (R38, Claude2's 0.1.6 test, N38/N39): reading one 4:39 vocal cost about 630,000 tokens,
 * because get_job pasted the whole pitch track (24,002 frames, 2.5 MB) into its reply, and
 * list_jobs pasted it again for every finished job. Sowily made token cost "a big focus": Tocco
 * should do the measuring and hand the AI a short answer, "deterministically", so even a weak
 * home model can take part. So the size of a job reply is now decided here, by rule, not by luck.
 *
 * The rules:
 *  - list_jobs says what each job is and how it ended. A result longer than a short line is NOT
 *    pasted; the row says how long it is and that get_job reads it.
 *  - get_job gives a result up to kInlineMax characters as before (result_ref, unchanged, so every
 *    caller that parses it keeps working). A longer one is never pasted whole: a pitch reading
 *    gives its summary (key, note count, range), any other JSON gives its field list, and text
 *    gives its first page. Each says how to read on.
 *  - include=notes / include=frames page through a pitch reading as one-line rows;
 *    include=full pages through the raw answer exactly as stored.
 * Nothing here changes a job; the stored answer stays whole for the window and the other tools.
 */
#pragma once

#include <engine/JobQueue.h>
#include <juce_core/juce_core.h>

#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>

namespace MusiqueBox {
namespace jobreply {

constexpr size_t kInlineMax = 12000;   // a get_job result longer than this is summarised, not pasted
constexpr size_t kListMax = 240;       // list_jobs shows a result only up to this (a path, an id)
constexpr size_t kPageChars = 12000;   // one page of include=full
constexpr size_t kMaxPageChars = 60000;
constexpr int kNotesPage = 200, kFramesPage = 400, kMaxRows = 2000;
constexpr double kShortNoteSec = 0.05; // notes shorter than this are left out of the summary count

/** What the caller asked for. `error` is set (and the rest ignored) when the arguments are wrong. */
struct Request {
    std::string include; // "", "summary", "notes", "frames" or "full"
    int offset = 0;
    int limit = 0;       // rows (notes/frames) or characters (full); 0 = the default page
    std::string error;
};

/** Input: get_job's arguments. Output: the request, or one with `error` naming what is wrong. */
inline Request readRequest(const juce::var& args) {
    Request r;
    r.include = args.getProperty("include", "").toString().trim().toLowerCase().toStdString();
    if (!(r.include.empty() || r.include == "summary" || r.include == "notes" || r.include == "frames" || r.include == "full")) {
        r.error = "include must be one of summary, notes, frames, full (got \"" + r.include + "\").";
        return r;
    }
    r.offset = static_cast<int>(args.getProperty("offset", 0));
    r.limit = static_cast<int>(args.getProperty("limit", 0));
    // Refused, never clamped (R33 #8): a wrong page number silently changed would hide the mistake.
    if (r.offset < 0) r.error = "offset must be 0 or more (got " + std::to_string(r.offset) + ").";
    else if (r.offset > 1000000000) r.error = "offset is past the end of any answer (got " + std::to_string(r.offset) + ").";
    else if (r.limit < 0) r.error = "limit must be 0 or more (got " + std::to_string(r.limit) + ").";
    else if (r.include == "full" && r.limit > static_cast<int>(kMaxPageChars))
        r.error = "limit for include=full is at most " + std::to_string(kMaxPageChars) + " characters a page.";
    else if ((r.include == "notes" || r.include == "frames") && r.limit > kMaxRows)
        r.error = "limit for include=" + r.include + " is at most " + std::to_string(kMaxRows) + " rows a page.";
    return r;
}

/** Sets a text field from a std::string (juce::var takes juce::String, not std::string). */
inline void setText(juce::DynamicObject& o, const char* key, const std::string& text) {
    o.setProperty(key, juce::String(text));
}

/** A number written with `places` decimals, for one-line rows (the stored answer keeps every digit). */
inline std::string fixed(double v, int places) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(places) << v;
    return out.str();
}

/** True when this stored answer is a pitch reading (a pitch track with notes and frames). */
inline bool isPitchReading(const juce::var& v) {
    return v.getDynamicObject() != nullptr && v["noteEvents"].isArray() && v["frames"].isArray();
}

/** The short answer for a pitch reading: what an AI needs first, about 1 KB. */
inline juce::var pitchSummary(const juce::var& v) {
    juce::DynamicObject::Ptr s = new juce::DynamicObject();
    for (const char* key : {"regionId", "takeId", "source_sha256", "key_reading"})
        if (v.getDynamicObject()->hasProperty(key)) s->setProperty(key, v[key]);
    const auto& notes = *v["noteEvents"].getArray();
    int shortNotes = 0, low = 128, high = -1;
    double sung = 0;
    for (const auto& n : notes) {
        const double d = static_cast<double>(n["durationSec"]);
        if (d < kShortNoteSec) { ++shortNotes; continue; }
        const int p = static_cast<int>(n["targetPitch"]);
        low = std::min(low, p); high = std::max(high, p); sung += d;
    }
    s->setProperty("note_count", notes.size());
    s->setProperty("notes_under_50_ms", shortNotes);
    if (high >= 0) { s->setProperty("lowest_midi", low); s->setProperty("highest_midi", high); }
    s->setProperty("seconds_sung", std::round(sung * 10) / 10);
    s->setProperty("frame_count", v["frames"].getArray()->size());
    return juce::var(s.get());
}

/** One page of the pitch reading's notes as text rows: "start_s length_s midi cents". */
inline std::string notesPage(const juce::var& v, int offset, int limit, int& total) {
    const auto& notes = *v["noteEvents"].getArray();
    total = notes.size();
    std::string out = "start_s length_s midi cents\n";
    for (int i = offset; i < total && i < offset + limit; ++i) {
        const auto& n = notes.getReference(i);
        out += fixed(n["startSec"], 2) + " " + fixed(n["durationSec"], 2) + " "
             + std::to_string(static_cast<int>(n["targetPitch"])) + " " + fixed(n["offsetCents"], 0) + "\n";
    }
    return out;
}

/** One page of the pitch reading's frames as text rows: "time_s f0_hz confidence" (f0 0 = no pitch). */
inline std::string framesPage(const juce::var& v, int offset, int limit, int& total) {
    const auto& frames = *v["frames"].getArray();
    total = frames.size();
    std::string out = "time_s f0_hz confidence\n";
    for (int i = offset; i < total && i < offset + limit; ++i) {
        const auto& f = frames.getReference(i);
        out += fixed(f["timeSec"], 3) + " " + fixed(f["f0Hz"], 1) + " " + fixed(f["confidence"], 2) + "\n";
    }
    return out;
}

/** The field list of a JSON object answer: each field and how big it is, so the AI can choose. */
inline juce::var fieldList(const juce::var& v) {
    juce::DynamicObject::Ptr fields = new juce::DynamicObject();
    for (const auto& p : v.getDynamicObject()->getProperties()) {
        const auto& value = p.value;
        if (value.isArray()) fields->setProperty(p.name, juce::String(value.getArray()->size()) + " item(s)");
        else if (value.isObject()) fields->setProperty(p.name, "an object");
        else {
            const auto text = value.toString();
            fields->setProperty(p.name, text.length() <= 80 ? value : juce::var(text.substring(0, 80) + "..."));
        }
    }
    return juce::var(fields.get());
}

/** Rows of notes or frames into the reply, with where the next page starts. */
inline void addRows(juce::DynamicObject& job, const juce::var& parsed, const Request& q, const std::string& jobId) {
    const bool notes = q.include == "notes";
    const int limit = std::min(kMaxRows, q.limit > 0 ? q.limit : (notes ? kNotesPage : kFramesPage));
    int total = 0;
    const auto rows = notes ? notesPage(parsed, q.offset, limit, total) : framesPage(parsed, q.offset, limit, total);
    const int shown = std::max(0, std::min(total, q.offset + limit) - q.offset);
    job.setProperty(notes ? "notes" : "frames", juce::String(rows));
    job.setProperty("total", total);
    job.setProperty("shown", juce::String(shown) + " of " + juce::String(total) + " from " + juce::String(q.offset));
    if (q.offset + limit < total) {
        job.setProperty("next_offset", q.offset + limit);
        setText(job, "more", "get_job job_id=" + jobId + " include=" + q.include + " offset=" + std::to_string(q.offset + limit));
    }
}

/** One page of the answer exactly as stored (include=full); join the pages to get it whole. */
inline void addFullPage(juce::DynamicObject& job, const Job& j, const Request& q) {
    const size_t size = j.resultRef.size();
    const size_t limit = std::min(kMaxPageChars, q.limit > 0 ? static_cast<size_t>(q.limit) : kPageChars);
    const size_t from = std::min(size, static_cast<size_t>(q.offset));
    const size_t end = std::min(size, from + limit);
    // A page edge must not cut a UTF-8 letter in half, or the page is not valid text.
    size_t cut = end;
    while (cut > from && cut < size && (static_cast<unsigned char>(j.resultRef[cut]) & 0xC0) == 0x80) --cut;
    // A page smaller than one letter would come back empty with the same next_offset, and a client would loop
    // (review, 2026-11-11): take the whole letter instead.
    if (cut == from && from < size) {
        cut = from + 1;
        while (cut < size && (static_cast<unsigned char>(j.resultRef[cut]) & 0xC0) == 0x80) ++cut;
    }
    job.setProperty("result_ref", juce::String::fromUTF8(j.resultRef.data() + from, static_cast<int>(cut - from)));
    job.setProperty("result_chars", static_cast<juce::int64>(size));
    if (cut < size) {
        job.setProperty("next_offset", static_cast<juce::int64>(cut));
        setText(job, "more", "get_job job_id=" + j.jobId + " include=full offset=" + std::to_string(cut));
    }
}

/** The default answer for a result too long to paste: a summary, a field list, or a first page. */
inline void addSummary(juce::DynamicObject& job, const Job& j, const juce::var& parsed) {
    job.setProperty("result_chars", static_cast<juce::int64>(j.resultRef.size()));
    const std::string id = j.jobId;
    if (isPitchReading(parsed)) {
        job.setProperty("result", pitchSummary(parsed));
        setText(job, "more", "Notes: get_job job_id=" + id + " include=notes (200 a page). Pitch track: include=frames. "
                                "Everything as stored: include=full (pages).");
    } else if (parsed.getDynamicObject() != nullptr) {
        job.setProperty("result_fields", fieldList(parsed));
        setText(job, "more", "The answer is " + std::to_string(j.resultRef.size()) + " characters, too long to paste. "
                                "Read it in pages: get_job job_id=" + id + " include=full offset=0.");
    } else {
        addFullPage(job, j, Request{});
        job.setProperty("result_cut", true);
    }
}

/**
 * Input: the reply object being built, the job, the request. Side effects: adds the result fields.
 * Pitch rows need a pitch reading; asking for them on another job is a named refusal in `error`.
 */
inline void addResult(juce::DynamicObject& job, const Job& j, const Request& q, std::string& error) {
    if (j.resultRef.empty()) return;
    if (q.include == "full") { addFullPage(job, j, q); return; }
    const bool fits = j.resultRef.size() <= kInlineMax;   // ("small" is a Windows macro)
    if (fits && (q.include.empty() || q.include == "summary")) { job.setProperty("result_ref", juce::String(j.resultRef)); return; }
    const auto parsed = juce::JSON::parse(juce::String(j.resultRef));
    if (q.include == "notes" || q.include == "frames") {
        if (!isPitchReading(parsed)) { error = "include=" + q.include + " is only for a pitch reading (analyze_pitch); job "
                                               + j.jobId + " is " + j.kind + ". Use include=full."; return; }
        addRows(job, parsed, q, j.jobId);
        return;
    }
    if (fits) { job.setProperty("result_ref", juce::String(j.resultRef)); return; }
    addSummary(job, j, parsed);
}

/** list_jobs: a short result (a path, an id) is shown; a long one is only measured. */
inline void addListResult(juce::DynamicObject& job, const Job& j) {
    if (j.resultRef.empty()) return;
    if (j.resultRef.size() <= kListMax) { job.setProperty("result_ref", juce::String(j.resultRef)); return; }
    job.setProperty("result_chars", static_cast<juce::int64>(j.resultRef.size()));
    setText(job, "result", "read it with get_job job_id=" + j.jobId);
}

} // namespace jobreply
} // namespace MusiqueBox
