/** F62 oracles: no AudioEngine/MainComponent. One case constructs PitchEditor;
 * owned jobs open temporary WAV/PNG files, with <=0.8 seconds of audio per fixture.
 * Pitch is measured by interpolated rising zero crossings, independently of YIN.
 * Excludes the first/last 200 ms (renderer and analysis boundary transients).
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/PitchAnalyzer.h>
#include <cmath>
#include <iostream>
using namespace MusiqueBox;
namespace {
juce::AudioBuffer<float> tone(double cents) {
    juce::AudioBuffer<float> b(1, 35280);
    const double hz = 440.0 * std::pow(2.0, cents / 1200.0);
    for (int n = 0; n < b.getNumSamples(); ++n)
        b.setSample(0, n, static_cast<float>(0.6 * std::sin(2.0 * juce::MathConstants<double>::pi * hz * n / 44100.0)));
    return b;
}
double measured(const juce::AudioBuffer<float>& b) {
    std::vector<double> crossings;
    for (int n = 8821; n < b.getNumSamples() - 8820; ++n) {
        const double a = b.getSample(0, n - 1), z = b.getSample(0, n);
        if (a <= 0 && z > 0) crossings.push_back(n - 1.0 - a / (z - a));
    }
    REQUIRE(crossings.size() > 20);
    return 44100.0 * (crossings.size() - 1) / (crossings.back() - crossings.front());
}
}
TEST_CASE("F62: independent steady pitch and bit exact bypass", "[f62]") {
    for (double detune : {35.0, -40.0}) {
        const auto source = tone(detune);
        const auto profile = PitchAnalyzer::analyzeBuffer(source, 44100, "region", "take");
        REQUIRE_FALSE(profile.noteEvents.empty());
        auto corrected = PitchAnalyzer::tuneAudioBuffer(source, 44100, profile, 100);
        const double cents = 1200 * std::log2(measured(*corrected) / 440.0);
        std::cout << "F62_MEASURE detune=" << detune << " target_hz=440 error_cents=" << cents << '\n';
        REQUIRE(std::abs(cents) <= 5);
        REQUIRE(corrected->getNumSamples() == source.getNumSamples());
        auto bypass = PitchAnalyzer::tuneAudioBuffer(source, 44100, profile, 0);
        REQUIRE(std::memcmp(source.getReadPointer(0), bypass->getReadPointer(0), 35280 * sizeof(float)) == 0);
    }
}

#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "MessageDispatchProof.h"
#include "DeleteAtExit.h"
#include <chrono>

namespace {
struct PitchFixture {
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File dir{TestTempDirs::deleteAtExit(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco-f62-" + juce::Uuid().toString()))};
    ProjectState song;
    UndoStack undo;
    PitchFixture() {
        REQUIRE(dir.createDirectory());
        song.projectFilePath=dir.getChildFile("song.tocco").getFullPathName().toStdString();
        auto file=dir.getChildFile("source.wav");
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(file.createOutputStream().release(),44100,1,24,{},0));
        REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(tone(35),0,35280)); writer.reset();
        Track track; track.id="track"; track.type=TrackType::Audio;
        Region region; region.id="region"; region.type=RegionType::Audio; region.lengthBeats=1.6;
        Take take; take.takeId="original"; take.fileReference=file.getFullPathName().toStdString(); take.label="Original";
        region.takes.push_back(take); region.activeTakeId=take.takeId; region.fileReference=take.fileReference;
        track.regions.push_back(region); song.tracks.push_back(track);
    }
    std::string start(double transpose=0) {
        auto command=std::make_unique<TuneTakeCommand>("region","original",100.0f);
        command->setTranspose(transpose);
        std::string job; REQUIRE(undo.executeCommand(std::move(command),song,&job)); REQUIRE_FALSE(job.empty()); return job;
    }
    Job wait(const std::string& id) {
        Job job;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while (std::chrono::steady_clock::now()<deadline) {
            pumpProofMessages(10);
            if (JobQueue::getSharedJobQueue().getJob(id,job) && job.status!=JobStatus::Queued && job.status!=JobStatus::Running) {
                if (job.status == JobStatus::Done && !job.completionClaimed) continue;
                return job;
            }
        }
        FAIL("F62 pitch job exceeded 10 seconds; inspect job id " << id); return job;
    }
    Region& region() { return song.tracks[0].regions[0]; }
};
}
TEST_CASE("F62: an accepted pitch take is one Undo and exact Redo", "[f62]") {
    PitchFixture f;
    juce::MemoryBlock before,after;
    juce::File(f.region().fileReference).loadFileAsData(before);
    const auto job=f.start(); REQUIRE(f.undo.getUndoSize()==0);
    REQUIRE(f.wait(job).status==JobStatus::Done);
    REQUIRE(f.region().takes.size()==2); REQUIRE(f.undo.getUndoSize()==1);
    const auto accepted=f.region().activeTakeId, path=f.region().fileReference;
    REQUIRE(f.region().takes.back().pitchProfileJson.find("source_sha256")!=std::string::npos);
    REQUIRE(f.undo.undo(f.song)); REQUIRE(f.region().activeTakeId=="original");
    REQUIRE(f.undo.redo(f.song)); REQUIRE(f.region().activeTakeId==accepted); REQUIRE(f.region().fileReference==path);
    juce::File(f.region().takes.front().fileReference).loadFileAsData(after); REQUIRE(before==after);
}
TEST_CASE("F62: stale pitch results do not replace a changed take", "[f62]") {
    PitchFixture f;
    const auto job=f.start();
    f.region().takes.front().pitchProfileJson="analysis revision changed";
    f.wait(job);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
    REQUIRE(f.undo.getLastErrorMsg().find("changed")!=std::string::npos);
}
TEST_CASE("F62: unrelated edits survive pitch acceptance", "[f62]") {
    PitchFixture f;
    const auto job=f.start(); f.song.bpm=123;
    REQUIRE(f.wait(job).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
    REQUIRE(f.undo.undo(f.song)); REQUIRE(f.song.bpm==123);
}
TEST_CASE("F62: unsupported material refuses without an undo entry", "[f62]") {
    PitchFixture f;
    auto command=std::make_unique<TuneTakeCommand>("region","original",100.0f);
    command->setMaterial("polyphonic");
    REQUIRE_FALSE(f.undo.executeCommand(std::move(command),f.song));
    REQUIRE(f.undo.getLastErrorMsg().find("Polyphonic")!=std::string::npos);
    REQUIRE(f.undo.getUndoSize()==0); REQUIRE(f.region().takes.size()==1);
}
TEST_CASE("F62: two semitone shifts preserve duration and pitch", "[f62]") {
    for (double shift : {-2.0,2.0}) {
        PitchFixture f; const auto job=f.start(shift);
        REQUIRE(f.wait(job).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(resolveAssetPath(f.region().fileReference,f.song)));
        REQUIRE(reader); REQUIRE(reader->lengthInSamples==35280);
        juce::AudioBuffer<float> output(1,35280); REQUIRE(reader->read(&output,0,35280,0,true,true));
        const double target=440*std::pow(2.0,(35+100*shift)/1200.0);
        const double error=1200*std::log2(measured(output)/target);
        std::cout << "F62_TRANSPOSE shift="<<shift<<" target_hz="<<target<<" error_cents="<<error<<" samples="<<reader->lengthInSamples<<'\n';
        REQUIRE(std::abs(error)<=5);
    }
}


TEST_CASE("F62: silence and unvoiced noise do not acquire notes", "[f62]") {
    juce::AudioBuffer<float> source(1,8820); source.clear();
    for (bool noise : {false,true}) {
        juce::Random random(6217);
        if (noise) for (int n=0;n<source.getNumSamples();++n) source.setSample(0,n,0.1f*(2*random.nextFloat()-1));
        const auto profile=PitchAnalyzer::analyzeBuffer(source,44100,"region","take");
        REQUIRE(profile.noteEvents.empty());
        const auto output=PitchAnalyzer::tuneAudioBuffer(source,44100,profile,100);
        REQUIRE(std::memcmp(source.getReadPointer(0),output->getReadPointer(0),8820*sizeof(float))==0);
    }
}
TEST_CASE("F62: non octave declared tuning reaches its own target", "[f62]") {
    PitchFixture f;
    TuningSystem system; system.id="f62-tritave"; system.periodNumerator=3;
    system.degreeCount=13; system.referenceFrequencyHz=440;
    f.song.tuningSystems={system}; f.song.projectTuning=system.id;
    const double target=440*std::pow(3.0,1.0/13.0);
    const auto source=tone(1200*std::log2(target/440)+35);
    const auto file=juce::File(f.region().fileReference);
    REQUIRE(file.deleteFile());
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(file.createOutputStream().release(),44100,1,24,{},0));
    REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(source,0,35280)); writer.reset();
    const auto job=f.start(); REQUIRE(f.wait(job).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(resolveAssetPath(f.region().fileReference,f.song)));
    REQUIRE(reader); juce::AudioBuffer<float> output(1,35280); REQUIRE(reader->read(&output,0,35280,0,true,true));
    const double error=1200*std::log2(measured(output)/target);
    std::cout<<"F62_TRITAVE target_hz="<<target<<" error_cents="<<error<<'\n';
    REQUIRE(std::abs(error)<=5);
}
TEST_CASE("F62: writer failure leaves the original and Undo intact", "[f62]") {
    PitchFixture f;
    REQUIRE(f.dir.getChildFile("recorded_audio").replaceWithText("A file blocks the required output directory."));
    const auto job=f.start(); const auto result=f.wait(job);
    REQUIRE(result.status==JobStatus::Failed);
    REQUIRE(result.error.find("output")!=std::string::npos);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
}
TEST_CASE("F62: cancelled request cannot accept a take", "[f62]") {
    PitchFixture f;
    const auto job=f.start(); REQUIRE(JobQueue::getSharedJobQueue().cancelJob(job));
    REQUIRE(f.wait(job).status==JobStatus::Cancelled);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
}
TEST_CASE("F62: saved accepted source and settings survive serialization", "[f62]") {
    PitchFixture f;
    REQUIRE(f.wait(f.start()).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
    const auto encoded=serializeProject(f.song,0,false);
    ProjectState restored; REQUIRE(deserializeProject(encoded,restored));
    const auto& take=restored.tracks[0].regions[0].takes.back();
    REQUIRE(take.fileReference==f.region().fileReference);
    REQUIRE(take.pitchProfileJson==f.region().takes.back().pitchProfileJson);
    REQUIRE(take.tunedFromTakeId=="original");
}

TEST_CASE("F62: correction retains modest vibrato and a separate portamento", "[f62]") {
    for (bool glide : {false,true}) {
        juce::AudioBuffer<float> source(1,35280); double phase=0;
        for (int n=0;n<35280;++n) {
            const double t=n/44100.0;
            const double cents=35+(glide ? 200*t/.8 : 20*std::sin(2*juce::MathConstants<double>::pi*5*t));
            phase+=2*juce::MathConstants<double>::pi*440*std::pow(2.0,cents/1200)/44100;
            source.setSample(0,n,static_cast<float>(.6*std::sin(phase)));
        }
        const auto profile=PitchAnalyzer::analyzeBuffer(source,44100,"region","take");
        REQUIRE_FALSE(profile.noteEvents.empty());
        const auto output=PitchAnalyzer::tuneAudioBuffer(source,44100,profile,100);
        std::vector<double> frequencies;
        for (int window=0;window<10;++window) {
            const int start=8820+window*1764;
            std::vector<double> crossings;
            for (int n=start+1;n<start+1764;++n) {
                const double a=output->getSample(0,n-1), b=output->getSample(0,n);
                if (a<=0 && b>0) crossings.push_back(n-1-a/(b-a));
            }
            REQUIRE(crossings.size()>10);
            frequencies.push_back(44100*(crossings.size()-1)/(crossings.back()-crossings.front()));
        }
        const double span=1200*std::log2(*std::max_element(frequencies.begin(),frequencies.end()) / *std::min_element(frequencies.begin(),frequencies.end()));
        std::cout<<"F62_EXPRESSION "<<(glide ? "portamento" : "vibrato")<<" span_cents="<<span<<'\n';
        REQUIRE(span>(glide ? 60 : 15));
        REQUIRE(span<(glide ? 130 : 65));
    }
}

#include <engine/PitchRevision.h>
TEST_CASE("F62: a new analysis invalidates only its own take result", "[f62]") {
    PitchFixture f;
    const auto job=f.start();
    ++(*pitchRevision(f.song,"region","original"));
    f.wait(job);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
    Job snapshot; REQUIRE(JobQueue::getSharedJobQueue().getJob(job,snapshot));
    REQUIRE(snapshot.status==JobStatus::Stale);
    const auto second=f.start(); ++(*pitchRevision(f.song,"other-region","other-take"));
    REQUIRE(f.wait(second).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
}
TEST_CASE("F62: a selected note leaves other samples unchanged", "[f62]") {
    const auto source=tone(35);
    auto profile=PitchAnalyzer::analyzeBuffer(source,44100,"region","take");
    REQUIRE_FALSE(profile.noteEvents.empty());
    profile.noteEvents.front().startSec=.25; profile.noteEvents.front().durationSec=.3;
    profile.noteEvents.resize(1);
    const auto output=PitchAnalyzer::tuneAudioBuffer(source,44100,profile,100);
    REQUIRE(std::memcmp(source.getReadPointer(0),output->getReadPointer(0),11025*sizeof(float))==0);
    REQUIRE(std::memcmp(source.getReadPointer(0)+24256,output->getReadPointer(0)+24256,(35280-24256)*sizeof(float))==0);
}

#include <engine/PitchAudioIdentity.h>
TEST_CASE("F62: missing or changed accepted audio is unavailable", "[f62]") {
    PitchFixture f;
    REQUIRE(f.wait(f.start()).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
    const auto take=f.region().takes.back();
    REQUIRE(pitchAudioRefusal(f.song,take).empty());
    const auto file=resolveAssetPath(take.fileReference,f.song);
    juce::MemoryBlock accepted; REQUIRE(file.loadFileAsData(accepted));
    REQUIRE(file.deleteFile());
    REQUIRE(pitchAudioRefusal(f.song,take).find("missing")!=std::string::npos);
    REQUIRE(file.replaceWithData(accepted.getData(),accepted.getSize()));
    REQUIRE(pitchAudioRefusal(f.song,take).empty());
    REQUIRE(file.appendText("changed derived bytes"));
    REQUIRE(pitchAudioRefusal(f.song,take).find("changed")!=std::string::npos);
}
TEST_CASE("F62: changed pending source cannot publish a stale take", "[f62]") {
    PitchFixture f;
    const auto source=juce::File(f.region().fileReference);
    const auto job=f.start();
    REQUIRE(source.replaceWithText("The source was replaced while pitch was queued."));
    f.wait(job);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
}
TEST_CASE("F62: licensed voice shifts retain source and duration", "[f62]") {
    const auto source=juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f62/0_jackson_0.wav");
    REQUIRE(source.existsAsFile());
    REQUIRE(juce::SHA256(source).toHexString()=="eea86018ce1730baaf7f5dd6ec88c1f727dd90203521a9115b489310a248ea05");
    const auto output=juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f62-listening-"+juce::Uuid().toString());
    REQUIRE(output.createDirectory()); REQUIRE(source.copyFileTo(output.getChildFile("original.wav")));
    for (double shift : {-2.0,2.0}) {
        PitchFixture f; const auto target=juce::File(f.region().fileReference);
        REQUIRE(target.deleteFile()); REQUIRE(source.copyFileTo(target));
        REQUIRE(f.wait(f.start(shift)).status==JobStatus::Done); REQUIRE(f.region().takes.size()==2);
        const auto derived=resolveAssetPath(f.region().fileReference,f.song);
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> before(formats.createReaderFor(source)), after(formats.createReaderFor(derived));
        REQUIRE(before); REQUIRE(after); REQUIRE(after->sampleRate==before->sampleRate);
        REQUIRE(after->lengthInSamples==before->lengthInSamples);
        REQUIRE(juce::SHA256(target)==juce::SHA256(source));
        REQUIRE(derived.copyFileTo(output.getChildFile(shift<0 ? "down-two.wav" : "up-two.wav")));
    }
    std::cout<<"F62_LICENSED_VOICE_LISTENING "<<output.getFullPathName()<<" human_verdict=pending formants=unsupported\n";
}

#include <ui/PitchEditorComponent.h>
TEST_CASE("F62: editor exposes the analysis and refuses a changed source", "[f62]") {
    PitchFixture f;
    PitchEditorComponent editor(f.song,f.undo,[]{});
    editor.setSize(1100,500); editor.setRegion("track","region");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (editor.getProfile().noteEvents.empty() && std::chrono::steady_clock::now()<deadline)
        pumpProofMessages(10);
    REQUIRE_FALSE(editor.getProfile().noteEvents.empty());
    REQUIRE(editor.getProfile().takeId=="original");
    const auto path=f.dir.getChildFile("pitch-editor.png");
    auto stream=path.createOutputStream(); REQUIRE(stream);
    juce::PNGImageFormat png;
    REQUIRE(png.writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds()),*stream));
    stream.reset(); std::cout<<"F62_EDITOR_IMAGE "<<path.getFullPathName()<<'\n';
    REQUIRE(juce::File(f.region().fileReference).replaceWithText("Changed source"));
    REQUIRE(editor.applyTuningAndCreateTake().empty());
    REQUIRE(editor.getStatusText().find("source changed")!=std::string::npos);
    REQUIRE(f.region().takes.size()==1);
}

#include <state/PitchTakeJobs.h>
TEST_CASE("F62: agent operation rejects stale analysis and unknown tuning", "[f62]") {
    PitchFixture f; PitchTakeOptions options; options.regionId="region"; options.takeId="original";
    std::string error; options.tuning="not-a-tuning";
    REQUIRE(enqueuePitchTake(f.song,f.undo,options,error).empty());
    REQUIRE(error.find("tuning is unavailable")!=std::string::npos);
    options.tuning.clear(); options.expectedSourceHash=std::string(64,'0');
    const auto job=enqueuePitchTake(f.song,f.undo,options,error); REQUIRE_FALSE(job.empty());
    const auto result=f.wait(job); REQUIRE(result.status==JobStatus::Failed);
    REQUIRE(result.error.find("changed since")!=std::string::npos);
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.undo.getUndoSize()==0);
}

TEST_CASE("F62: imported implicit original is retained only on acceptance", "[f62]") {
    PitchFixture f; f.region().takes.clear(); f.region().activeTakeId.clear();
    PitchTakeOptions options; options.regionId="region"; options.strength=100;
    std::string error; auto job=enqueuePitchTake(f.song,f.undo,options,error);
    REQUIRE_FALSE(job.empty()); REQUIRE(f.region().takes.empty()); REQUIRE(f.undo.getUndoSize()==0);
    REQUIRE(f.wait(job).status==JobStatus::Done);
    REQUIRE(f.region().takes.size()==2); REQUIRE(f.region().takes.front().takeId=="region_take_1");
    const auto originalFile=f.region().takes.front().fileReference;
    REQUIRE(f.undo.undo(f.song));
    // Existing snapshot migration materializes legacy audio as Take 1 on restore.
    REQUIRE(f.region().takes.size()==1); REQUIRE(f.region().activeTakeId=="region_take_1");
    REQUIRE(f.region().fileReference==originalFile); REQUIRE(f.region().takes.front().pitchProfileJson.empty());
}


TEST_CASE("F62: accepted identity survives editor note gestures", "[f62][f62_review]") {
    PitchFixture f;
    REQUIRE(f.wait(f.start()).status==JobStatus::Done);
    const auto originalJson=f.region().takes.back().pitchProfileJson;
    const auto original=juce::JSON::parse(juce::String(originalJson));
    const auto originalProfile=PitchProfile::fromVar(original).toJsonString();
    const auto file=resolveAssetPath(f.region().takes.back().fileReference,f.song);
    PitchEditorComponent editor(f.song,f.undo,[]{});
    editor.setSize(1100,500); editor.setRegion("track","region");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (editor.getProfile().noteEvents.empty() && std::chrono::steady_clock::now()<deadline)
        pumpProofMessages(10);
    REQUIRE_FALSE(editor.getProfile().noteEvents.empty());
    const auto note=editor.getProfile().noteEvents.front();
    const auto duration=editor.getProfile().frames.back().timeSec;
    const juce::Point<float> down(10+static_cast<float>((note.startSec+note.durationSec/2)/duration)*1080,
        110+354*(1.0f-(note.targetPitch-48.0f)/36));
    const auto event=[&](juce::Point<float> at) {
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),at,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),1,0,0,0,0,
            &editor,&editor,juce::Time::getCurrentTime(),down,juce::Time::getCurrentTime(),1,true);
    };
    editor.mouseDown(event(down)); REQUIRE(editor.getSelectedNoteIndex()==0);
    editor.mouseDrag(event(down.translated(0,-20))); editor.mouseUp(event(down.translated(0,-20)));
    REQUIRE(editor.getProfile().noteEvents.front().targetPitch!=note.targetPitch);
    const auto editedJson=f.region().takes.back().pitchProfileJson;
    const auto edited=juce::JSON::parse(juce::String(editedJson));
    for (const auto* field : {"output_sha256","source_sha256","strength_pct","transpose_semitones",
            "tuning","operation","key_root","key_scale","quantize_to_key","formants"})
        REQUIRE(edited.getProperty(field,juce::var())==original.getProperty(field,juce::var()));
    REQUIRE(PitchProfile::fromVar(edited.getProperty("accepted_render_profile",juce::var())).toJsonString()==originalProfile);
    REQUIRE(f.undo.undo(f.song)); REQUIRE(f.region().takes.back().pitchProfileJson==originalJson);
    REQUIRE(f.undo.redo(f.song)); REQUIRE(f.region().takes.back().pitchProfileJson==editedJson);
    REQUIRE(file.appendText("changed accepted audio after note edit"));
    OfflineRenderParams params; params.endBeat=1.6;
    const auto exported=OfflineRenderService::renderToFile(f.song,params,f.dir.getChildFile("must-refuse.wav").getFullPathName().toStdString());
    REQUIRE_FALSE(exported.success); REQUIRE(exported.errorMessage.find("Pitch audio unavailable")!=std::string::npos);
    const auto frozen=OfflineRenderService::renderFreezeGeneration(f.song,"track");
    REQUIRE_FALSE(frozen.success); REQUIRE(frozen.errorMessage.find("Pitch audio unavailable")!=std::string::npos);
}

TEST_CASE("F62: zero strength bypasses both transpose directions through commands", "[f62][f62_review]") {
    for (double shift : {-2.0,2.0}) {
        PitchFixture f;
        const auto source=resolveAssetPath(f.region().fileReference,f.song);
        auto command=std::make_unique<TuneTakeCommand>("region","original",0.0f);
        command->setTranspose(shift);
        std::string id; REQUIRE(f.undo.executeCommand(std::move(command),f.song,&id));
        REQUIRE(f.wait(id).status==JobStatus::Done);
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> before(formats.createReaderFor(source));
        std::unique_ptr<juce::AudioFormatReader> after(formats.createReaderFor(resolveAssetPath(f.region().fileReference,f.song)));
        REQUIRE(before); REQUIRE(after); REQUIRE(after->lengthInSamples==before->lengthInSamples);
        juce::AudioBuffer<float> a(1,static_cast<int>(before->lengthInSamples)),b(1,static_cast<int>(after->lengthInSamples));
        REQUIRE(before->read(&a,0,a.getNumSamples(),0,true,false)); REQUIRE(after->read(&b,0,b.getNumSamples(),0,true,false));
        double maximum=0;
        for(int n=0;n<a.getNumSamples();++n) maximum=std::max(maximum,std::abs(static_cast<double>(a.getSample(0,n)-b.getSample(0,n))));
        REQUIRE(maximum<=1.0/8388608.0); // One 24-bit conversion unit; no spectral oracle from the renderer.
    }
}
