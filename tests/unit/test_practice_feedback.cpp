/** F78 independent note/onset fixtures. Opens one tiny CSV; no engine/MainComponent.
 * Offline sine analysis uses <1 second of audio; expected suite cost below 5 seconds.
 * These literal C/D/E pitches and half-second onsets were authored from the promise,
 * never extracted from the reference using the detector under test.
 */
#include <catch2/catch_test_macros.hpp>
#include <practice/PracticeFeedback.h>
#include <engine/Tuner.h>
#include <engine/LoopContentDetector.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <fstream>
#include <sstream>
#include <map>
#include <cmath>
#include <limits>
#include <cstdint>
using namespace MusiqueBox;
namespace {
/** Load the on-disk independent performances through ordinary CSV fields. */
std::map<std::string, std::vector<PracticeEvent>> performances() {
    std::ifstream file("tests/fixtures/f78/events.csv");
    REQUIRE(file.good());
    std::map<std::string, std::vector<PracticeEvent>> result;
    std::string line; std::getline(file, line);
    while (std::getline(file, line)) {
        std::istringstream row(line); std::string name, note, time;
        std::getline(row, name, ','); std::getline(row, note, ','); std::getline(row, time);
        result[name].push_back({std::stoi(note), std::stod(time), 1, 0});
    }
    return result;
}
}
TEST_CASE("F78 incorrect performance fails pitch and onset matching by name", "[f78][practice]") {
    const auto p = performances(); PracticeCapture capture;
    capture.events = p.at("correct");
    REQUIRE(comparePractice(p.at("expected"), capture).matched == 3);
    capture.events = p.at("wrong"); const auto wrong = comparePractice(p.at("expected"), capture);
    REQUIRE(wrong.matched == 2); REQUIRE(wrong.missed == 1); REQUIRE(wrong.extra == 1);
    capture.events = p.at("missing"); REQUIRE(comparePractice(p.at("expected"), capture).missed == 1);
    capture.events = p.at("late"); const auto late = comparePractice(p.at("expected"), capture);
    REQUIRE(late.late == 1); REQUIRE(late.matched == 2);
}
TEST_CASE("F78 compensation and inclusive eighty millisecond boundary", "[f78][practice]") {
    PracticeCapture c; c.events = {{60, 1.18}}; PracticeSettings s; s.inputCompensationSeconds = .1;
    REQUIRE(comparePractice({{60, 1}}, c, s).matched == 1);
    c.events = {{60, .8}}; REQUIRE(comparePractice({{60, 1}}, c).early == 1);
    c.events = {{60, 1, .2}}; REQUIRE(comparePractice({{60, 1}}, c).status == "not_assessed");
}
TEST_CASE("F78 unavailable quiet and polyphonic input are not poor performances", "[f78][practice]") {
    PracticeCapture c; c.signalPresent = false;
    REQUIRE(comparePractice({{60, 1}}, c).status == "not_assessed");
    c.signalPresent = true; c.deviceAvailable = false;
    REQUIRE(comparePractice({{60, 1}}, c).reason == "Input device unavailable");
    c.deviceAvailable = true; c.permissionGranted = false;
    REQUIRE(comparePractice({{60, 1}}, c).reason == "Capture permission refused");
    c.permissionGranted = true; c.polyphonic = true;
    REQUIRE(comparePractice({{60, 1}}, c).reason == "Polyphonic pitch not assessed");
}
TEST_CASE("F78 isolated guitar A3 uses shared tuner with authored onset", "[f78][practice]") {
    constexpr double rate = 8000; std::vector<float> audio(6400, 0);
    for (int i = 1600; i < 5600; ++i) audio[static_cast<size_t>(i)] = .3f * static_cast<float>(std::sin(6.283185307179586 * 220 * (i-1600) / rate));
    const auto capture = detectPracticeAudio(audio.data(), static_cast<int>(audio.size()), rate);
    REQUIRE(capture.signalPresent); REQUIRE_FALSE(capture.events.empty());
    REQUIRE(capture.events.front().midiNote == 57);
    REQUIRE(std::abs(capture.events.front().onsetSeconds - .2) < .08);
    REQUIRE(comparePractice({{57, .2}}, capture).matched == 1);
}
TEST_CASE("F78 invalid values cannot become assessed feedback", "[f78][practice]") {
    PracticeCapture c; c.events = {{60, std::numeric_limits<double>::quiet_NaN()}};
    REQUIRE(comparePractice({{60, 1}}, c).status == "not_assessed");
    REQUIRE_FALSE(detectPracticeAudio(nullptr, 0, 48000).deviceAvailable);
}
TEST_CASE("F78 uncertain events are not extra mistakes and audio cancellation is bounded", "[f78][practice]") {
    PracticeCapture capture; capture.events={{60,1,1},{65,2,.1}};
    const auto result=comparePractice({{60,1}},capture);
    REQUIRE(result.matched==1); REQUIRE(result.extra==0); REQUIRE(result.uncertain==1);
    std::vector<float> samples(8192,.2f); int calls=0;
    const auto cancelled=detectPracticeAudio(samples.data(),static_cast<int>(samples.size()),8000,[&calls]{++calls;return true;});
    REQUIRE(cancelled.cancelled); REQUIRE(calls==1);
    REQUIRE(comparePractice({{60,1}},cancelled).reason=="Practice assessment cancelled");
}
TEST_CASE("F78 uncertain expected attack is not a missed note", "[f78][practice]") {
    PracticeCapture capture; capture.events={{60,0,1},{62,1,.1}};
    const auto result=comparePractice({{60,0},{62,1}},capture);
    REQUIRE(result.matched==1); REQUIRE(result.missed==0); REQUIRE(result.uncertain==1);
    capture.events[1]={-1,1.2,0};
    const auto lateUnknown=comparePractice({{60,0},{62,1}},capture);
    REQUIRE(lateUnknown.missed==0); REQUIRE(lateUnknown.uncertain==1);
    REQUIRE(comparePractice({{-1,1,0}},capture).status=="not_assessed");
    capture.events[1]={-1,1,1}; REQUIRE(comparePractice({{60,0},{62,1}},capture).status=="not_assessed");
}
namespace {
/** Independent waveform author: A3 at explicitly supplied onset, no detector-derived timing. */
void addA3(std::vector<float>& audio,double rate,double onset,double duration) {
    const int start=static_cast<int>(std::lround(onset*rate));
    const int count=static_cast<int>(std::lround(duration*rate));
    for(int i=0;i<count;++i) audio[static_cast<size_t>(start+i)]=.3f*static_cast<float>(std::sin(6.283185307179586*220*i/rate));
}
}
TEST_CASE("F78 repeated guitar note survives fifty and two hundred millisecond rests", "[f78][practice]") {
    std::ifstream file("tests/fixtures/f78/repeated-attacks.csv"); REQUIRE(file.good());
    std::string line; std::getline(file,line); int fixtures=0;
    while(std::getline(file,line)) {
        std::istringstream row(line); std::string field; double values[4]{};
        for(auto& value:values){std::getline(row,field,',');value=std::stod(field);}
        const double rate=values[0]; std::vector<float> audio(static_cast<size_t>(rate),0);
        addA3(audio,rate,values[1],values[2]); addA3(audio,rate,values[3],values[2]);
        const auto capture=detectPracticeAudio(audio.data(),static_cast<int>(audio.size()),rate);
        INFO("rate=" << rate << " second onset=" << values[3]); REQUIRE(capture.events.size()==2);
        const auto result=comparePractice({{57,values[1]},{57,values[3]}},capture);
        REQUIRE(result.matched==2); REQUIRE(result.missed==0); REQUIRE(result.extra==0); ++fixtures;
    }
    REQUIRE(fixtures==6);
}
TEST_CASE("F78 noisy attack is uncertain without inventing pitch or a missed note", "[f78][practice]") {
    constexpr double rate=44100; std::vector<float> audio(44100,0); addA3(audio,rate,.1,.2);
    uint32_t seed=17;
    for(int i=22050;i<30870;++i){seed=1664525u*seed+1013904223u;audio[static_cast<size_t>(i)]=.3f*(static_cast<float>(seed>>8)/8388608.f-1.f);}
    const auto capture=detectPracticeAudio(audio.data(),static_cast<int>(audio.size()),rate);
    REQUIRE(capture.events.size()==2); REQUIRE(capture.events[1].midiNote==-1); REQUIRE(capture.events[1].confidence==0);
    const auto result=comparePractice({{57,.1},{62,.5}},capture);
    REQUIRE(result.matched==1); REQUIRE(result.uncertain==1); REQUIRE(result.missed==0); REQUIRE(result.extra==0);
}
TEST_CASE("F78 licensed acoustic guitar plucks retain independently named pitch and onset", "[f78][practice]") {
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    for (const auto& example : std::vector<std::pair<const char*,int>>{{"E2.flac",40},{"E4.flac",64}}) {
        const auto file=LoopContentDetector::assetsDirectory().getChildFile("sounds/acoustic_guitar/samples").getChildFile(example.first);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file)); REQUIRE(reader!=nullptr);
        const int lead=static_cast<int>(reader->sampleRate*.2), count=static_cast<int>(reader->sampleRate*.8);
        juce::AudioBuffer<float> audio(1,lead+count); audio.clear();
        REQUIRE(reader->read(&audio,lead,count,0,true,false));
        const auto captured=detectPracticeAudio(audio.getReadPointer(0),audio.getNumSamples(),reader->sampleRate);
        INFO(example.first); const auto feedback=comparePractice({{example.second,.2}},captured);
        REQUIRE(feedback.status=="assessed"); REQUIRE(feedback.matched==1); REQUIRE(feedback.missed==0); REQUIRE(feedback.extra==0);
    }
}
TEST_CASE("F78 analysis deadline is reported without poor performance counters", "[f78][practice]") {
    PracticeCapture capture; capture.timedOut=true;
    const auto result=comparePractice({{60,0}},capture);
    REQUIRE(result.status=="not_assessed"); REQUIRE(result.reason.find("15 seconds")!=std::string::npos);
    REQUIRE(result.missed==0); REQUIRE(result.matched==0);
}
