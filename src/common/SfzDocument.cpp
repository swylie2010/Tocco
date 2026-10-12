/*
==============================================================================
    SfzDocument.cpp -- see SfzDocument.h for how this fits.

    The reader walks the text one word at a time. A word like "<group>" opens
    a new scope; a word like "lokey=36" is a setting in the current scope.
    When a region ends (another header, or the end of the file), its scope
    and every scope above it are merged into one SfzRegionSpec.
==============================================================================
*/
#include "common/SfzDocument.h"

#include <cctype>
#include <sstream>

namespace MusiqueBox {
namespace {

using Opcodes = std::map<std::string, std::string>;

/** Which header a setting belongs to. Order matters: a header clears every
 *  scope BELOW it (a new <group> forgets the last group's settings, never
 *  the <global> ones). */
enum class Scope { Control, Global, Master, Group, Region, Ignored };

/** Removes // line comments and block comments, keeping newlines so the
 *  line numbers in warnings still point at the right line of the file. */
std::string stripComments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 2, "//") == 0) {
            while (i < text.size() && text[i] != '\n') ++i;
            if (i < text.size()) out += '\n';
        } else if (text.compare(i, 2, "/*") == 0) {
            const size_t end = text.find("*/", i + 2);
            const size_t stop = end == std::string::npos ? text.size() : end + 2;
            for (size_t k = i; k < stop; ++k) if (text[k] == '\n') out += '\n';
            i = stop - 1;
        } else {
            out += text[i];
        }
    }
    return out;
}

/** A setting name is letters, digits and underscores, then '='. */
bool isOpcodeWord(const std::string& word, size_t& eq) {
    eq = word.find('=');
    if (eq == std::string::npos || eq == 0) return false;
    for (size_t i = 0; i < eq; ++i) {
        const auto c = static_cast<unsigned char>(word[i]);
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

/** Only these values may contain spaces; for any other setting a loose
 *  word is a typo, and the author is told rather than guessed at. */
bool valueMayContainSpaces(const std::string& name) {
    return name == "sample" || name == "default_path";
}

Scope scopeForHeader(const std::string& header) {
    if (header == "<control>") return Scope::Control;
    if (header == "<global>") return Scope::Global;
    if (header == "<master>") return Scope::Master;
    if (header == "<group>") return Scope::Group;
    if (header == "<region>") return Scope::Region;
    return Scope::Ignored;   // <curve>, <effect>, <midi>: not about samples
}

class Reader {
public:
    SfzDocument doc;

    void header(const std::string& word, int line) {
        finishRegion();
        current = scopeForHeader(word);
        if (current == Scope::Ignored)
            warn(line, "the section " + word + " is not used by Tocco's player");
        clearBelow(current);
        if (current == Scope::Region) regionLine = line;
        lastName.clear();
    }

    void word(const std::string& w, int line) {
        size_t eq = 0;
        if (isOpcodeWord(w, eq)) {
            lastName = w.substr(0, eq);
            scopeMap()[lastName] = w.substr(eq + 1);
        } else if (!lastName.empty() && valueMayContainSpaces(lastName)) {
            scopeMap()[lastName] += " " + w;    // "Button Accordion B3.flac"
        } else if (current != Scope::Ignored) {
            warn(line, "the text '" + w + "' is not a setting and was skipped");
        }
    }

    void finishRegion() {
        if (current != Scope::Region) return;
        SfzRegionSpec spec;
        spec.lineNumber = regionLine;
        for (const Opcodes* level : {&global, &master, &group, &region})
            for (const auto& [k, v] : *level) spec.opcodes[k] = v;
        doc.regions.push_back(std::move(spec));
        region.clear();
        current = Scope::Ignored;
    }

    void finishControl() {
        const auto it = control.find("default_path");
        if (it == control.end()) return;
        std::string path = it->second;
        for (auto& c : path) if (c == '\\') c = '/';
        doc.defaultPath = path;
    }

    void warn(int line, const std::string& what) {
        doc.warnings.push_back("line " + std::to_string(line) + ": " + what);
    }

private:
    Opcodes control, global, master, group, region, ignored;
    Scope current{Scope::Ignored};
    std::string lastName;
    int regionLine{0};

    Opcodes& scopeMap() {
        switch (current) {
            case Scope::Control: return control;
            case Scope::Global: return global;
            case Scope::Master: return master;
            case Scope::Group: return group;
            case Scope::Region: return region;
            default: return ignored;
        }
    }

    /** A new header starts its own scope fresh and forgets every scope under it. */
    void clearBelow(Scope s) {
        if (s == Scope::Ignored) { ignored.clear(); return; }
        if (s <= Scope::Global) { global.clear(); }
        if (s <= Scope::Master) { master.clear(); }
        if (s <= Scope::Group) { group.clear(); }
        region.clear();
        if (s == Scope::Control) control.clear();
    }
};

/** Splits "<region>sample=a.wav" into the header and the setting glued to it. */
void readWord(Reader& reader, const std::string& w, int line) {
    if (!w.empty() && w[0] == '<') {
        const size_t close = w.find('>');
        if (close != std::string::npos) {
            reader.header(w.substr(0, close + 1), line);
            if (close + 1 < w.size()) reader.word(w.substr(close + 1), line);
            return;
        }
    }
    reader.word(w, line);
}

} // namespace

SfzDocument parseSfzText(const std::string& text) {
    Reader reader;
    std::istringstream lines(stripComments(text));
    std::string lineText;
    int line = 0;
    while (std::getline(lines, lineText)) {
        ++line;
        if (!lineText.empty() && lineText[0] == '#') {
            reader.warn(line, "the instruction '" + lineText.substr(0, lineText.find(' ')) + "' is not supported");
            continue;
        }
        std::istringstream words(lineText);
        std::string w;
        while (words >> w) readWord(reader, w, line);
    }
    reader.finishRegion();
    reader.finishControl();
    return std::move(reader.doc);
}

} // namespace MusiqueBox
