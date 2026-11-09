/**
 * MusicalIdeasStarter.cpp -- the 30 built-in entries of the musical ideas catalogue (Hearing H5a).
 *
 * WHY: a catalogue has to start somewhere. These were drafted by Claude from memory on 2026-11-08 to show the format
 * and the range, from 1600s laments to pop production moves. Every one is "unchecked": the examples may be wrong, and
 * the person's word (checked or wrong) is final. Songs appear by name and year only; no protected melody or lyric is
 * stored. Only Rosand's essay is a named scholarly source; the rest await checking.
 *
 * How the parts fit: MusicalIdeas.cpp starts every catalogue from `starterMusicalIdeas()`, then lets the entries in
 * the data folder's file replace or add to them.
 */
#include <state/MusicalIdeas.h>

namespace MusiqueBox {
namespace {

MusicalIdea idea(const char* id, const char* name, const char* what, const char* notes, const char* meant,
                 const char* setAgainst, const char* examples, const char* source = "") {
    return {id, name, what, notes, meant, setAgainst, examples, source, "Claude (starter)", "unchecked"};
}

} // namespace

const std::vector<MusicalIdea>& starterMusicalIdeas() {
    static const std::vector<MusicalIdea> ideas{
        idea("sigh", "The sigh (pianto)", "A short falling step that sounds like a sigh.",
             "A falling half or whole step, slurred, landing on a weak beat.", "Grief, longing, tenderness.",
             "A rising, accented line of hope or resolve.", "Baroque laments; Purcell, \"Dido's Lament\" (1689)."),
        idea("lament_bass", "The lament bass (descending tetrachord)", "A bass line that walks slowly down four notes.",
             "The bass steps down from the home note to the fifth below, often by half steps, usually repeated.",
             "Mourning, fate, something that cannot be stopped.", "A bass that climbs, or holds still.",
             "Purcell, \"Dido's Lament\" (1689); \"Hit the Road Jack\" (1961); the intro of \"Stairway to Heaven\" (1971).",
             "Ellen Rosand, \"The Descending Tetrachord: An Emblem of Lament\" (1979)."),
        idea("pastoral", "The pastoral", "A gentle, rocking sound of fields and shepherds.",
             "A held drone of the home note and its fifth, a lilting 6/8, a simple stepwise tune.",
             "Rest, nature, innocence, home.", "City bustle, march rhythms, sharp accents.",
             "Handel, Messiah, \"Pifa\" (1741); Beethoven, Symphony No. 6 (1808)."),
        idea("fanfare", "The fanfare", "A bright call that announces something.",
             "The notes of a major chord climbing, dotted rhythms, loud and high, often brass.",
             "Arrival, announcement, triumph, ceremony.", "A hushed or intimate moment.", "Brass calls; film openings."),
        idea("hymn", "The hymn (chorale)", "Everyone moving together, chord by chord.",
             "Block chords in even, steady notes; the voices move together.", "Solemnity, togetherness, faith, a shared vow.",
             "A single voice alone, or busy syncopation.", "Bach chorales; the \"everyone sings\" anthem bridge in pop."),
        idea("ombra", "The shadow (ombra)", "The sound of dread and the supernatural.",
             "Minor key, quiet trembling strings, sudden low accents, slow and heavy.", "Dread, the uncanny, a reckoning.",
             "Brightness and light, major-key dance.", "Mozart, Don Giovanni, the Commendatore scenes (1787)."),
        idea("four_chord_loop", "The four-chord loop", "The four chords under a great many pop songs.",
             "I, V, vi, IV, repeated (C, G, Am, F in C).", "Warm, familiar, open-hearted; can feel generic.",
             "An unexpected borrowed chord, or a minor loop.",
             "\"Let It Be\" (1970); the verse of \"Don't Stop Believin'\" (1981); the \"4 Chords\" medley (2009)."),
        idea("flat_seven_lift", "The flat-seven lift (Mixolydian)", "A rock move that opens the sound up instead of resolving.",
             "I, bVII, IV, I (C, Bb, F, C).", "Swagger, the open road, defiant joy, a crowd singing along.",
             "A neat V to I resolution.", "The coda of \"Hey Jude\" (1968)."),
        idea("borrowed_minor_four", "The borrowed minor four", "A happy chord that suddenly turns bittersweet.",
             "IV turns into iv before going home (F, then Fm, then C in C).", "Nostalgia, a wistful ache, a memory.",
             "A plain IV to I.", "\"Creep\" (1992)."),
        idea("key_change_up", "The key change up", "The last chorus jumps up to a higher key.",
             "The whole song moves up a half or whole step, usually for the last chorus.",
             "A final push of feeling; can feel cheap when it is not earned.", "A last chorus that strips down instead.",
             "\"Livin' on a Prayer\" (1986); \"Love on Top\" (2011)."),
        idea("pre_chorus_build", "The pre-chorus build", "The rise that makes the chorus feel like arriving.",
             "A rising line, chords changing faster, drums thinning, then a fill into the chorus.",
             "Anticipation, a breath before release.", "A chorus that arrives without warning.",
             "Countless pop songs since the 1990s."),
        idea("stop_before_hook", "The stop before the hook", "Everything goes silent just before the big line.",
             "All instruments drop out for a beat or a bar, then the hook lands.", "Emphasis, surprise, a held breath.",
             "A continuous groove.", "Pop and funk breaks."),
        idea("half_time", "Half-time", "The drums slow their pattern while the song keeps its speed.",
             "The backbeat moves from beats 2 and 4 to beat 3; the tempo stays.", "Weight, space, heaviness, a big open feel.",
             "Double-time.", "Rock and hip-hop bridges; trap."),
        idea("double_time", "Double-time", "The drums suddenly play twice as fast.",
             "The drum pattern doubles its rate while the chords keep their pace.", "Urgency, a rush, excitement.",
             "Half-time.", "Punk; the last chorus of many rock songs."),
        idea("picardy_third", "The Picardy third", "A sad, minor piece that ends on a happy chord.",
             "The final chord of a minor piece is made major.", "Hope after grief, grace, consolation.",
             "An ending that stays dark.", "Bach chorales."),
        idea("suspension", "The suspension", "A note held a moment too long, then easing into place.",
             "A note is held over a chord change, clashing, then steps down to fit (a 4-3 or 9-8).",
             "Yearning, tension that resolves, tenderness.", "Plain chords with no tension.",
             "From Palestrina to soul ballads."),
        idea("deceptive_cadence", "The deceptive cadence", "The music heads home, then turns aside.",
             "V goes to vi instead of I (G to Am in C).", "Expectation denied, bittersweet, \"not yet\".",
             "A full stop on the home chord.", "Classical and pop alike."),
        idea("amen", "The amen (plagal cadence)", "The soft \"amen\" ending.", "IV to I (F to C in C).",
             "Rest, blessing, home, peace.", "A strong V to I.", "Hymn endings; gospel."),
        idea("pedal_point", "The pedal point", "One low note held while the chords change above it.",
             "A bass note held or repeated while the harmony moves.", "Rising tension, or stillness and certainty.",
             "A bass that moves with every chord.", "Organ music; synth pads in pop."),
        idea("call_and_response", "Call and response", "One voice calls, another answers.",
             "A phrase, then an answering phrase from another voice or instrument.", "Dialogue, community, testimony.",
             "A single voice alone.", "Gospel; blues; work songs."),
        idea("blue_note", "The blue note", "A note that bends toward minor inside a major sound.",
             "A minor third or flat seventh sung or played over a major chord.", "Ache with defiance; grit.",
             "Clean, \"in tune\" major.", "Blues; rock; soul."),
        idea("leap_on_key_word", "The leap on the key word", "The melody jumps up on the word that matters.",
             "A wide upward leap (often an octave) on the most important word.", "Aspiration, reaching, wonder.",
             "Stepwise, speech-like melody.", "\"Over the Rainbow\", on \"Some-where\" (1939)."),
        idea("word_painting_down", "Word painting down", "The melody falls when the words fall.",
             "A falling line on words about falling, sinking or ending.", "The meaning made audible.",
             "A line that rises against the words, for irony.", "Madrigals; countless songs."),
        idea("the_push", "The push (anticipation)", "Hits that land a little early, leaning forward.",
             "Chords or accents land an eighth note before the beat.", "Energy, eagerness, a forward lean.",
             "Laid-back playing behind the beat.", "Pop and rock choruses."),
        idea("four_on_the_floor", "Four on the floor", "A kick drum on every beat.", "A bass drum on all four beats of the bar.",
             "Drive, dance, communal joy.", "A sparse, broken beat.", "Disco (1970s); house; dance-pop."),
        idea("quiet_verse_full_chorus", "Quiet verse, full chorus", "Small and close, then big and wide.",
             "Few instruments, low and close in the verse; many, high and wide in the chorus.", "Arrival, release, catharsis.",
             "A song that stays at one level.", "Rock and pop since the 1990s."),
        idea("the_riff", "The riff (ostinato)", "A short figure repeated under everything.",
             "A one- or two-bar figure repeated through a section.", "Obsession, momentum, identity.",
             "Through-composed lines that never repeat.", "\"Seven Nation Army\" (2003)."),
        idea("chromatic_mediant", "The chromatic shift", "A sudden move to a far, glowing chord.",
             "A major chord moves to another major chord a third away (C to E, or C to Ab).", "Wonder, awe, the cinematic.",
             "Chords that stay inside the key.", "Film scores, e.g. John Williams."),
        idea("lydian_brightness", "Lydian brightness", "A major sound with a dreamy raised note.",
             "A major scale with a raised fourth (F# in C).", "Dreamy, floating, flight, innocence.",
             "Plain major, or the darker Mixolydian.", "\"The Simpsons\" theme (1989); flying scenes in film."),
        idea("dorian_cool", "Dorian cool", "A minor groove that sounds cool rather than sad.",
             "A minor scale with a raised sixth; often a i to IV vamp (Am7 to D in A Dorian).",
             "Soulful, cool, minor without sadness.", "Aeolian, the plainly sad minor.", "\"Oye Como Va\" (1970)."),
    };
    return ideas;
}

} // namespace MusiqueBox
