/* F77: bounded latest-frame presentation; decoder lifetime is independent of
   the window, so closing a window never waits for a codec on the message thread. */
#include "MoviePanel.h"
#include <mutex>
#include <thread>
#include <condition_variable>
#include <atomic>
#include <cmath>
namespace MusiqueBox {
namespace { std::atomic<int> movieWorkers{0}; }
struct MoviePanel::Worker {
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> stop{false};
    bool admitted{true};
    MovieReference movie;
    double requested{0}, decodeSeconds{0};
    uint64_t generation{0}, request{0}, delivered{0};
    MovieFrame frame;
    std::string error;
    static void run(std::shared_ptr<Worker> state);
};
void MoviePanel::Worker::run(std::shared_ptr<Worker> state) {
    struct ReleaseSlot { ~ReleaseSlot() { --movieWorkers; } } releaseSlot;
    MovieDecoder decoder;
    uint64_t opened = 0, handled = 0;
    while (!state->stop) {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->changed.wait_for(lock, std::chrono::milliseconds(100), [&] { return state->stop || state->request != handled; });
        if (state->stop) return;
        if (state->request == handled) continue;
        auto movie = state->movie; auto generation = state->generation;
        auto seconds = state->requested; handled = state->request;
        lock.unlock();
        MovieResult result{true, {}}; MovieFrame frame;
        if (movie.path.empty()) { result = {false, "No movie in this song."}; }
        else if (opened != generation) { result = decoder.open(movie); if (result.success) opened = generation; }
        const auto started = std::chrono::steady_clock::now();
        if (result.success && seconds >= 0 && seconds < movie.durationSeconds) result = decoder.frameAt(seconds, frame);
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        lock.lock();
        if (state->generation != generation) continue;
        state->decodeSeconds = elapsed; state->frame = std::move(frame); state->error = result.error; state->delivered = handled;
    }
}
MoviePanel::MoviePanel(std::function<double()> source, std::function<void(double)> edit)
    : worker(std::make_shared<Worker>()), clock(std::move(source)), offsetChanged(std::move(edit)) {
    caption.setText("Movie start in song (seconds):", juce::dontSendNotification);
    addAndMakeVisible(caption); addAndMakeVisible(offset); addAndMakeVisible(status);
    offset.setInputRestrictions(16, "0123456789.-");
    offset.onReturnKey = [this] { if (offsetChanged) offsetChanged(offset.getText().getDoubleValue()); };
    if (movieWorkers.fetch_add(1) < 2) std::thread([state = worker] { Worker::run(state); }).detach();
    else { --movieWorkers; worker->admitted = false; worker->error = "Previous movie decoder is still closing; reopen the window shortly."; }
    setSize(720, 480); startTimerHz(120);
}
MoviePanel::~MoviePanel() { stopTimer(); worker->stop = true; worker->changed.notify_one(); }
void MoviePanel::setMovie(const MovieReference& value) {
    if (movie.path == value.path && movie.identity == value.identity && movie.offsetSeconds == value.offsetSeconds) return;
    movie = value; image = {}; drops = 0; previousTimestamp = previousRequested = previousClock = -1; lastDelivery = 0; offset.setText(juce::String(movie.offsetSeconds, 3), false);
    std::lock_guard<std::mutex> lock(worker->mutex);
    worker->movie = value; worker->frame = {}; if (worker->admitted) worker->error.clear(); ++worker->generation; ++worker->request; worker->changed.notify_one();
}
void MoviePanel::timerCallback() {
    std::lock_guard<std::mutex> lock(worker->mutex);
    const double seconds = MovieService::movieTime(clock(), movie.offsetSeconds);
    const double advance = previousClock >= 0 ? seconds - previousClock : 0;
    const double frameDuration = worker->frame.durationSeconds > 0 ? worker->frame.durationSeconds : 1.0 / std::max(1.0, movie.frameRate);
    // Decode one source frame ahead and poll twice per 60 Hz display interval.
    // This leaves room for decoder and message-queue jitter instead of spending
    // the whole sync budget on one timer interval. Pause and seeks stay exact.
    const double lead = advance > 0 && advance < 0.1 ? frameDuration : 0;
    const double requested = seconds >= 0 && seconds < movie.durationSeconds
        ? std::min(seconds + lead, movie.durationSeconds - 0.0000001) : seconds;
    previousClock = seconds;
    if (requested != worker->requested) { worker->requested = requested; ++worker->request; worker->changed.notify_one(); }
    image = worker->frame.image;
    presentedTimestamp = worker->frame.timestampSeconds;
    lagSeconds = image.isValid() ? seconds - worker->frame.timestampSeconds : 0;
    if (worker->delivered != lastDelivery && image.isValid()) {
        const double timestamp = worker->frame.timestampSeconds, duration = worker->frame.durationSeconds;
        // A discontinuous request is a seek/cycle, not a presentation loss.
        if (duration > 0 && previousTimestamp >= 0 && seconds >= previousRequested && seconds - previousRequested < 0.25
            && timestamp > previousTimestamp + duration * 1.5)
            drops += static_cast<uint64_t>(std::max(0.0, std::round((timestamp - previousTimestamp) / duration) - 1));
        previousTimestamp = timestamp; previousRequested = seconds; lastDelivery = worker->delivered;
    }
    status.setText(worker->error.empty() ? "Movie " + juce::String(seconds, 3) + " s | frame " + juce::String(worker->frame.timestampSeconds, 3) + " s | lag " + juce::String(lagSeconds * 1000, 1) + " ms | skipped " + juce::String(static_cast<juce::int64>(drops))
                                       : juce::String(worker->error), juce::dontSendNotification);
    repaint();
}
void MoviePanel::paint(juce::Graphics& g) {
    g.fillAll(juce::Colours::black);
    auto area = getLocalBounds().withTrimmedTop(42).withTrimmedBottom(28);
    if (image.isValid()) g.drawImageWithin(image, area.getX(), area.getY(), area.getWidth(), area.getHeight(), juce::RectanglePlacement::centred);
    else { g.setColour(juce::Colours::white); g.drawFittedText("No picture at this time", area, juce::Justification::centred, 1); }
}
void MoviePanel::resized() {
    caption.setBounds(10, 6, 245, 28); offset.setBounds(260, 6, 110, 28);
    status.setBounds(10, getHeight() - 27, getWidth() - 20, 24);
}
}
