#pragma once
/* F77: picture follows the audio clock. The worker owns its decoder and at most
   one requested and one decoded frame; it never calls a Component. */
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/MovieService.h>
#include <functional>
namespace MusiqueBox {
class MoviePanel : public juce::Component, private juce::Timer {
public:
    MoviePanel(std::function<double()> clock, std::function<void(double)> offsetChanged);
    ~MoviePanel() override;
    void setMovie(const MovieReference& movie);
    void paint(juce::Graphics&) override;
    void resized() override;
    double presentationLagSeconds() const { return lagSeconds; }
    uint64_t droppedFrames() const { return drops; }
    double presentedTimestampSeconds() const { return presentedTimestamp; }
    bool hasPicture() const { return image.isValid(); }
private:
    struct Worker;
    std::shared_ptr<Worker> worker;
    std::function<double()> clock;
    std::function<void(double)> offsetChanged;
    juce::TextEditor offset;
    juce::Label caption, status;
    juce::Image image;
    MovieReference movie;
    double lagSeconds{0}, previousTimestamp{-1}, previousRequested{-1};
    double previousClock{-1}, presentedTimestamp{0};
    uint64_t drops{0}, lastDelivery{0};
    void timerCallback() override;
};
}
