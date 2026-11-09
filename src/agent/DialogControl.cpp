/*
 * DialogControl.cpp -- see DialogControl.h. Finds pop-ups through JUCE's own lists (modal
 * components, top-level windows) so nothing has to register itself to be answerable.
 */
#include "DialogControl.h"

#include <algorithm>
#include <functional>
#include <vector>

namespace MusiqueBox {
namespace {

/** A dialog's id: stable while it stays open, and never reused by the window behind it. */
juce::String idOf(const juce::Component* c) {
    return "dlg_" + juce::String::toHexString(static_cast<juce::int64>(reinterpret_cast<juce::pointer_sized_int>(c)));
}

/** The buttons a person could press on this dialog, in on-screen order. */
std::vector<juce::Button*> buttonsOf(juce::Component& dialog) {
    std::vector<juce::Button*> found;
    if (auto* alert = dynamic_cast<juce::AlertWindow*>(&dialog)) {
        for (int i = 0; i < alert->getNumButtons(); ++i) if (auto* b = alert->getButton(i)) found.push_back(b);
        return found;
    }
    std::function<void(juce::Component&)> walk = [&](juce::Component& c) {
        for (auto* child : c.getChildren()) {
            if (auto* b = dynamic_cast<juce::Button*>(child); b && b->isShowing() && b->getButtonText().isNotEmpty())
                found.push_back(b);
            walk(*child);
        }
    };
    walk(dialog);
    return found;
}

/** Every dialog in view: modal ones first (they block the window), then extra windows. */
std::vector<juce::Component*> openDialogs() {
    std::vector<juce::Component*> out;
    auto& modal = *juce::ModalComponentManager::getInstance();
    for (int i = 0; i < modal.getNumModalComponents(); ++i)
        if (auto* c = modal.getModalComponent(i)) out.push_back(c);
    // Extra top-level windows (not the main one, which is window 0's owner of everything).
    for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i) {
        auto* w = juce::TopLevelWindow::getTopLevelWindow(i);
        if (w == nullptr || !w->isShowing() || dynamic_cast<juce::DialogWindow*>(w) == nullptr) continue;
        if (std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
    }
    return out;
}

juce::Component* findDialog(const std::string& id) {
    for (auto* c : openDialogs()) if (idOf(c).toStdString() == id) return c;
    return nullptr;
}

/** Close without choosing: Escape for a question, the X for a window. */
bool closeDialog(juce::Component& dialog, std::string& message) {
    if (auto* alert = dynamic_cast<juce::AlertWindow*>(&dialog)) {
        // An AlertWindow maps Escape to its cancel-like button; with none, it cannot be dismissed.
        // Escape on an AlertWindow presses the button bound to Escape; find that button.
        for (int i = 0; i < alert->getNumButtons(); ++i)
            if (auto* b = alert->getButton(i); b != nullptr && b->isRegisteredForShortcut(juce::KeyPress(juce::KeyPress::escapeKey))) {
                b->triggerClick();
                message = "Closed it, as Escape would (pressed \"" + b->getButtonText().toStdString() + "\").";
                return true;
            }
        message = "This question has no Escape choice; press one of its buttons.";
        return false;
    }
    if (auto* window = dynamic_cast<juce::DocumentWindow*>(&dialog)) {
        window->closeButtonPressed();
        message = "Closed the window, as its X would.";
        return true;
    }
    dialog.exitModalState(0);
    message = "Closed it.";
    return true;
}

} // namespace

void markPersonOnlyDialog(juce::Component& dialog) { dialog.getProperties().set(kPersonOnlyDialog, true); }

bool isPersonOnlyDialog(const juce::Component& dialog) {
    return static_cast<bool>(dialog.getProperties().getWithDefault(kPersonOnlyDialog, false));
}

juce::var listOpenDialogs() {
    juce::Array<juce::var> list;
    auto& modal = *juce::ModalComponentManager::getInstance();
    for (auto* c : openDialogs()) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("dialog_id", idOf(c));
        row->setProperty("title", c->getName());
        row->setProperty("kind", dynamic_cast<juce::AlertWindow*>(c) ? "question" : "window");
        row->setProperty("blocks_the_window", modal.isModal(c));
        juce::Array<juce::var> buttons;
        for (auto* b : buttonsOf(*c)) buttons.add(b->getButtonText());
        row->setProperty("buttons", buttons);
        if (isPersonOnlyDialog(*c))
            row->setProperty("person_only", "Only the person can choose here (it spends their disk or money). "
                                            "You may close it; you cannot press its other buttons.");
        list.add(juce::var(row.get()));
    }
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("dialogs", list);
    result->setProperty("count", list.size());
    result->setProperty("how_to_answer", "answer_dialog with dialog_id and choice = one of its buttons, or \"close\".");
    return juce::var(result.get());
}

std::string blockingDialogNote() {
    auto& modal = *juce::ModalComponentManager::getInstance();
    juce::StringArray titles;
    for (auto* c : openDialogs())
        if (modal.isModal(c)) titles.add("\"" + c->getName() + "\"");
    if (titles.isEmpty()) return {};
    return "A pop-up is waiting in Tocco (" + titles.joinIntoString(", ").toStdString()
         + "), so the song may not be loaded yet and this answer may not show it. "
           "See it with list_dialogs and answer it with answer_dialog, or ask the person.";
}

bool answerOpenDialog(const std::string& dialogId, const std::string& choice, std::string& message) {
    juce::Component* dialog = findDialog(dialogId);
    if (dialog == nullptr) { message = "No open dialog has id " + dialogId + "; list_dialogs shows the open ones."; return false; }
    const juce::String wanted = juce::String(choice).trim();
    if (wanted.equalsIgnoreCase("close")) return closeDialog(*dialog, message);
    // Hearing H2, rule 4: a question that spends the person's disk (a speech model of up to
    // 1.5 GB) is theirs alone. An AI may ASK it and may close it, never answer it.
    if (isPersonOnlyDialog(*dialog)) {
        message = "Only the person can answer \"" + dialog->getName().toStdString() + "\": it spends their disk. "
                  "Ask them to choose in Tocco's window. You may close it with choice \"close\".";
        return false;
    }
    // "AI may miss, never damage": on a dialog about unsaved work, only the buttons that keep it.
    if (dialog->getName().containsIgnoreCase("unsaved") && !(wanted.equalsIgnoreCase("yes")
            || wanted.equalsIgnoreCase("save") || wanted.equalsIgnoreCase("cancel"))) {
        message = "Tocco will not let an AI throw away unsaved work. Press Yes (save) or Cancel, or ask the person.";
        return false;
    }
    juce::StringArray offered;
    for (auto* b : buttonsOf(*dialog)) {
        offered.add(b->getButtonText());
        if (b->getButtonText().trim().equalsIgnoreCase(wanted)) {
            message = "Pressed \"" + b->getButtonText().toStdString() + "\" on \"" + dialog->getName().toStdString() + "\".";
            b->triggerClick();  // asynchronous, exactly as a mouse click is
            return true;
        }
    }
    message = "\"" + choice + "\" is not a button on \"" + dialog->getName().toStdString() + "\". Its buttons: "
            + offered.joinIntoString(", ").toStdString() + " (or \"close\").";
    return false;
}

} // namespace MusiqueBox
