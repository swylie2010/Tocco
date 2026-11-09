/**
 * Finish.h — the single source of truth for the Metal UI color system.
 *
 * The 2026-07-16 design handoff (Design/design_handoff_musiquebox_metal_ui/)
 * defines every surface of MusiqueBox as brushed metal drawn from ONE palette
 * of seven colours (a "Finish"), with five finishes the user can swap live.
 * This header holds those palettes verbatim from the handoff README table,
 * plus the derivation formulas the README gives for button/chip/accent
 * variants. NO other file may hardcode a chrome colour — everything reads
 * from the active Finish (skin rule S2 in roadmap v9).
 *
 * Interactions: MetalLookAndFeel holds the active FinishId and paints all
 * widgets from it; LcdDisplay / MetalStatusBar query the active finish via
 * their LookAndFeel. MainComponent persists the chosen finish name to a
 * settings file and validates it back through finishIdFromName().
 */
#pragma once
#include <juce_graphics/juce_graphics.h>
#include <array>
#include <optional>

namespace MusiqueBox {

enum class FinishId { Steel = 0, BabyBlue, RoseGold, Emerald, Gunmetal };

/**
 * One complete metal palette (a row of the handoff README's finish table).
 * a→d are the four gradient stops of the metal formula (light → mid → dark
 * band → sheen); line is the 1px border, ink the text colour, glow the
 * LCD/accent colour. isDark flags the Gunmetal-style finishes whose top
 * highlight must be subtle instead of near-white.
 */
struct Finish {
    const char* name;
    juce::Colour a, b, c, d, line, ink, glow;
    bool isDark;

    /** Button gradient stop i (0..3): the README's "near-white → lighter-B
        → lighter-C → lighter-D" derivation, calibrated to reproduce the
        Steel example values it gives (#FDFDFE/#D8DCE0/#BCC2C9/#E0E4E8). */
    juce::Colour buttonStop(int i) const {
        // Why interpolation: the README specifies buttons as a FORMULA over
        // the finish, so all five finishes derive consistently from one rule.
        const juce::Colour base[4] = { a, b, c, d };
        const float towardWhite[4] = { 0.85f, 0.35f, 0.35f, 0.35f };
        int idx = juce::jlimit(0, 3, i);
        return base[idx].interpolatedWith(juce::Colours::white, towardWhite[idx]);
    }

    /** Button border: line colour nudged toward white (Steel: ~#868E97). */
    juce::Colour buttonBorder() const {
        return line.interpolatedWith(juce::Colours::white, 0.25f);
    }

    /** Toggled-on chip gradient stop i: button gradient tinted toward Glow
        (README example — Click active on Steel: #E5FAF4→#BFE8DC→#9ED4C5). */
    juce::Colour chipOnStop(int i) const {
        const float towardGlow[4] = { 0.15f, 0.30f, 0.40f, 0.30f };
        int idx = juce::jlimit(0, 3, i);
        return buttonStop(idx).interpolatedWith(glow, towardGlow[idx]);
    }

    /** Text on a toggled-on chip: a deep version of Glow (Steel: ~#0C6B5A). */
    juce::Colour chipOnInk() const {
        return glow.interpolatedWith(juce::Colours::black, 0.55f);
    }

    /** Border of a toggled-on chip (Steel example: ~#5F9A8C). */
    juce::Colour chipOnBorder() const {
        return glow.interpolatedWith(juce::Colours::black, 0.35f)
                   .interpolatedWith(line, 0.30f);
    }

    /** A copy of this finish with the four metal stops nudged toward a track
        hue (README 1c "anodized" headers) so the colour reads across the whole
        header, not just the thin edge strip. Track hues are the one place a
        non-finish colour may enter the metal (skin rule S2); line/ink/glow are
        kept unchanged so borders and text stay legible against the tint. */
    Finish tintedToward(juce::Colour hue, float amt) const {
        Finish t = *this;
        t.a = a.interpolatedWith(hue, amt);
        t.b = b.interpolatedWith(hue, amt);
        t.c = c.interpolatedWith(hue, amt);
        t.d = d.interpolatedWith(hue, amt);
        return t;
    }

    /** Filled accent gradient stop i (0..2) for active panel toggles
        (README example on Steel: #35C9C0 → #159A94 → #0D7D78). */
    juce::Colour accentStop(int i) const {
        const float towardBlack[3] = { 0.16f, 0.42f, 0.55f };
        int idx = juce::jlimit(0, 2, i);
        return glow.interpolatedWith(juce::Colours::black, towardBlack[idx]);
    }
};

/** The five finishes, colour values copied verbatim from the handoff README
    table. Order must match FinishId. */
inline const std::array<Finish, 5>& allFinishes() {
    static const std::array<Finish, 5> finishes = { {
        { "Steel",     juce::Colour(0xffF2F4F7), juce::Colour(0xffC6CCD3), juce::Colour(0xff8F98A2), juce::Colour(0xffCED4DB), juce::Colour(0xff6D757E), juce::Colour(0xff292F36), juce::Colour(0xff4FE3C1), false }, // ink was 2E353D: 4.24:1 on stop c (F51 s1, 2026-09-17)
        { "Baby Blue", juce::Colour(0xffEEF7FE), juce::Colour(0xffC5DDF1), juce::Colour(0xff8DB3D6), juce::Colour(0xffCFE4F4), juce::Colour(0xff5F8BB0), juce::Colour(0xff1F3F58), juce::Colour(0xff6FC6FF), false },
        { "Rose Gold", juce::Colour(0xffFDF1EC), juce::Colour(0xffECCABD), juce::Colour(0xffCF9A88), juce::Colour(0xffF0D5CA), juce::Colour(0xffA86F5C), juce::Colour(0xff57301F), juce::Colour(0xffFFAB8A), false },
        { "Emerald",   juce::Colour(0xffEAFCF2), juce::Colour(0xffB9E7CD), juce::Colour(0xff7BC59A), juce::Colour(0xffC5EDD7), juce::Colour(0xff4F8F6C), juce::Colour(0xff173F2B), juce::Colour(0xff34E39A), false },
        { "Gunmetal",  juce::Colour(0xff565D66), juce::Colour(0xff3D434B), juce::Colour(0xff2C3138), juce::Colour(0xff3F454D), juce::Colour(0xff14171A), juce::Colour(0xffDFE3E8), juce::Colour(0xffFFB650), true  },
    } };
    return finishes;
}

/** Look up a finish palette by id. */
inline const Finish& finishFor(FinishId id) {
    return allFinishes()[static_cast<size_t>(juce::jlimit(0, 4, static_cast<int>(id)))];
}

/**
 * Parse a finish name back to its id. Input is UNTRUSTED (it comes from a
 * settings file on disk), so an unrecognised name returns nullopt and the
 * caller falls back to Steel — never a crash, never a garbage palette.
 */
inline std::optional<FinishId> finishIdFromName(const juce::String& name) {
    const auto& finishes = allFinishes();
    for (size_t i = 0; i < finishes.size(); ++i) {
        if (name.trim().equalsIgnoreCase(finishes[i].name)) {
            return static_cast<FinishId>(i);
        }
    }
    return std::nullopt;
}

// --- Fixed (finish-independent) tokens from the handoff README ---
// The LCD well and arrange area are deliberately the same in every finish;
// record-red is "always #C22A31/#CF2F36" per the icon state rules.
inline const juce::Colour kLcdWellTop{ 0xff0A1411 };
inline const juce::Colour kLcdWellBottom{ 0xff0E1D18 };
inline const juce::Colour kArrangeBg{ 0xff17191C };
inline const juce::Colour kRecordRed{ 0xffCF2F36 };
inline const juce::Colour kPlayGreen{ 0xff0D9E6F };
inline const juce::Colour kStatusOk{ 0xff10B981 };
inline const juce::Colour kStatusWarn{ 0xffF59E0B };
inline const juce::Colour kStatusError{ 0xffEF4444 };

/**
 * The surface reading text sits on (N30/R35, first in ConnectAiWindow; shared since Hearing H2).
 * Not the brushed metal: its bands shift under wrapped lines of reading text. The light end of a
 * light Finish, the dark band of a dark one: the most contrast each Finish's ink can have, in all five.
 */
inline juce::Colour readingSurface(const Finish& finish) {
    return finish.isDark ? finish.c : finish.a;
}

} // namespace MusiqueBox
