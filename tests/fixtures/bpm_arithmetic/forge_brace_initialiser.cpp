/* FIXTURE, not compiled. A conversion inside a brace initialiser. The first
   version of the check treated an opening brace as a statement boundary, so the
   subject -- the word `tempos` -- was cut off from its own initialiser list and
   the one site of this shape in the tree was invisible to it. */

namespace MusiqueBox {

void collectTempos(const juce::MidiMessage& message, std::vector<TempoEntry>& tempos) {
    double secondsPerQuarter = message.getTempoSecondsPerQuarterNote();
    tempos.push_back({ message.getTimeStamp(), 60.0 / secondsPerQuarter });
}

} // namespace MusiqueBox
