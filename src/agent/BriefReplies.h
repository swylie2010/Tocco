/**
 * BriefReplies.h -- the short form of read-only answers that used to be long by default.
 *
 * WHY (R38, Claude2's 0.1.6 test, N45): list_instrument_presets cost about 800 characters per
 * preset (insert chains, sample paths, audition measurements), 25 KB for 31 presets, when choosing
 * an instrument needs a name, an ID, a family and tags. Sowily: make music-making cheap in tokens,
 * especially for a weak home model. So the default answer carries what the choice needs, and the
 * full detail is one word away (detail=full). The full rows are never changed, only left out.
 */
#pragma once

#include <juce_core/juce_core.h>

namespace MusiqueBox {

/** Input/output: a catalogue answer with "items"; each item keeps only the fields a choice needs. */
inline void briefPresetRows(juce::var& catalogue) {
    auto* items = catalogue["items"].getArray();
    if (items == nullptr) return;
    for (auto& row : *items) {
        juce::DynamicObject::Ptr brief = new juce::DynamicObject();
        for (const char* key : {"name", "asset_id", "preset", "family", "category", "tags", "type", "available"})
            if (row.getDynamicObject() != nullptr && row.getDynamicObject()->hasProperty(key)) brief->setProperty(key, row[key]);
        // Why it cannot play is part of the choice; when it can, the reason field is just noise.
        if (!static_cast<bool>(row["available"]) && row["unavailable_reason"].toString().isNotEmpty())
            brief->setProperty("unavailable_reason", row["unavailable_reason"]);
        row = juce::var(brief.get());
    }
    if (auto* top = catalogue.getDynamicObject())
        top->setProperty("detail", "brief: name, ID, family, tags, type, ready. detail=full adds trim, samples, effects, levels.");
}

} // namespace MusiqueBox
