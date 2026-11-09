/**
 * SpeechReaderInstall.cpp -- see SpeechReaderInstall.h.
 */
#include <ui/SpeechReaderInstall.h>

#include <agent/DialogControl.h>
#include <engine/JobQueue.h>
#include <state/WordsReading.h>

#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {
namespace {
/** What the question says: what this is, every size, the honest limits, and who asked. */
juce::String questionText(const std::string& askedBy) {
    juce::String text = "Tocco can read the words of a recorded vocal with a free speech reader (whisper.cpp) that runs "
                        "on this computer; nothing you record is sent anywhere. It needs a speech model, downloaded once "
                        "from Hugging Face and checked before it is used. Nothing is downloaded until you choose a size.\n\n";
    for (const auto& m : speechModels())
        text << m.name << ", " << m.sizeText << ": " << m.goodFor << "\n";
    text << "\nIt can mishear, and over music it can write words nobody sang. Tocco marks the words it is unsure of, "
            "and never puts words into the song by itself.";
    if (const auto* now = installedSpeechModel()) text << "\n\nInstalled now: " << now->name << ".";
    if (!askedBy.empty()) text << "\n\n" << askedBy << " asked for this. Only you can choose.";
    return text;
}

/** Starts the chosen install, or says why it could not start. */
void install(const std::string& name) {
    std::string error;
    if (enqueueSpeechModelInstall(name, nullptr, error).empty())
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Install Speech Reader", error);
}
} // namespace

std::string showSpeechReaderInstall(const std::string& askedBy) {
    if (juce::TopLevelWindow::getNumTopLevelWindows() == 0)
        return "Tocco's window is not open, so there is no one to ask. Ask the person to open Tocco.";
    auto* question = new juce::AlertWindow("Install Speech Reader", questionText(askedBy), juce::MessageBoxIconType::QuestionIcon);
    const auto& models = speechModels();
    for (size_t i = 0; i < models.size(); ++i)
        question->addButton(juce::String(models[i].name) + " (" + models[i].sizeText + ")", static_cast<int>(i) + 1);
    question->addButton("Not now", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    markPersonOnlyDialog(*question);   // answer_dialog may close it, never install
    question->enterModalState(true, juce::ModalCallbackFunction::create([](int chosen) {
        if (chosen >= 1 && chosen <= static_cast<int>(speechModels().size()))
            install(speechModels()[static_cast<size_t>(chosen) - 1].name);
    }), true);
    return "";
}

} // namespace MusiqueBox
