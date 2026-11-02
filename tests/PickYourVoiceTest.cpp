#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <agent/GuestServiceClient.h>
#include <agent/McpServer.h>
#include <fstream>

using namespace MusiqueBox;

TEST_CASE("F10 - Pick Your Voice: Voice Enumeration & License Verification", "[voice][f10]") {
    ProjectState project;
    GuestServiceClient client(project);

    std::vector<GuestVoice> voices = {
        { "fable-soprano-v1", "Fable Soprano", {"soprano", "clean"}, "CC0-1.0", "Fable Voice Lab", true, "" },
        { "tocco-tenor-v1", "Tocco Tenor", {"tenor", "warm"}, "CC-BY-4.0", "Tocco Corpus v1", true, "" },
        { "unverified-voice-v1", "Unverified Voice", {"experimental"}, "", "", false, "Unverifiable: missing required license or provenance fields" }
    };
    client.setVoicesWithMetadata(voices);

    auto retrievedVoices = client.getVoicesWithMetadata();
    REQUIRE(retrievedVoices.size() == 3);
    REQUIRE(retrievedVoices[0].isVerified == true);
    REQUIRE(retrievedVoices[1].isVerified == true);
    REQUIRE(retrievedVoices[2].isVerified == false);
    REQUIRE(retrievedVoices[2].rejectionReason.find("Unverifiable") != std::string::npos);

    // Available voices list filters out unverified voices
    auto avail = client.getAvailableVoices();
    REQUIRE(avail.size() == 2);
    REQUIRE(avail[0] == "fable-soprano-v1");
    REQUIRE(avail[1] == "tocco-tenor-v1");
}

TEST_CASE("F10 - Pick Your Voice: SetTrackVoiceCommand & Rule 7 Refusal", "[voice][f10]") {
    ProjectState project;
    Track t;
    t.id = "trk_1";
    t.name = "Vocal Track";
    project.tracks.push_back(t);

    GuestServiceClient client(project);
    std::vector<GuestVoice> voices = {
        { "fable-soprano-v1", "Fable Soprano", {"soprano"}, "CC0-1.0", "Fable Voice Lab", true, "" },
        { "unverified-voice-v1", "Unverified Voice", {"experimental"}, "", "", false, "Missing license" }
    };
    client.setVoicesWithMetadata(voices);

    // Valid verified voice succeeds
    SetTrackVoiceCommand validCmd("trk_1", "fable-soprano-v1");
    REQUIRE(validCmd.execute(project) == true);
    REQUIRE(project.tracks[0].voiceId == "fable-soprano-v1");

    // Undo restores previous voice
    REQUIRE(validCmd.undo(project) == true);
    REQUIRE(project.tracks[0].voiceId == "");

    // Unverified voice is refused (Rule 7: honest refusal)
    SetTrackVoiceCommand invalidCmd("trk_1", "unverified-voice-v1");
    REQUIRE(invalidCmd.execute(project) == false);
    REQUIRE(invalidCmd.getErrorMessage().find("refused") != std::string::npos);
    REQUIRE(project.tracks[0].voiceId == "");
}

TEST_CASE("F10 - Pick Your Voice: Project Default Voice", "[voice][f10]") {
    ProjectState project;
    REQUIRE(project.defaultVoiceId == "fable-soprano-v1");

    GuestServiceClient client(project);
    std::vector<GuestVoice> voices = {
        { "tocco-tenor-v1", "Tocco Tenor", {"tenor"}, "CC-BY-4.0", "Tocco Corpus v1", true, "" }
    };
    client.setVoicesWithMetadata(voices);

    SetProjectDefaultVoiceCommand cmd("tocco-tenor-v1");
    REQUIRE(cmd.execute(project) == true);
    REQUIRE(project.defaultVoiceId == "tocco-tenor-v1");

    REQUIRE(cmd.undo(project) == true);
    REQUIRE(project.defaultVoiceId == "fable-soprano-v1");
}

TEST_CASE("F10 - Pick Your Voice: Audition & Job Queue Path", "[voice][f10]") {
    juce::File cacheDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_voice_auditions");
    if (!cacheDir.exists()) cacheDir.createDirectory();

    std::string voiceA = "fable-soprano-v1";
    std::string voiceB = "tocco-tenor-v1";

    juce::File fileA = cacheDir.getChildFile(voiceA + "_audition.wav");
    juce::File fileB = cacheDir.getChildFile(voiceB + "_audition.wav");

    fileA.deleteFile();
    fileB.deleteFile();

    // Enqueue audition generation jobs on JobQueue
    auto& queue = JobQueue::getSharedJobQueue();
    std::string jobIdA = queue.enqueue("svs_audition", "Audition Voice: " + voiceA, 2, [voiceA, fileA](std::function<bool()> isCancelled, std::function<void(float)>, std::string&, std::string&) -> bool {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> outStream(fileA.createOutputStream());
        if (outStream) {
            std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
            if (writer) {
                juce::AudioBuffer<float> buf(1, 44100);
                buf.clear();
                float* p = buf.getWritePointer(0);
                for (int i = 0; i < buf.getNumSamples(); ++i) p[i] = 0.2f * std::sin(2.0f * 3.14159f * 440.0f * i / 44100.0f);
                writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
            }
        }
        return true;
    });

    std::string jobIdB = queue.enqueue("svs_audition", "Audition Voice: " + voiceB, 2, [voiceB, fileB](std::function<bool()> isCancelled, std::function<void(float)>, std::string&, std::string&) -> bool {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> outStream(fileB.createOutputStream());
        if (outStream) {
            std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
            if (writer) {
                juce::AudioBuffer<float> buf(1, 44100);
                buf.clear();
                float* p = buf.getWritePointer(0);
                for (int i = 0; i < buf.getNumSamples(); ++i) p[i] = 0.3f * std::sin(2.0f * 3.14159f * 220.0f * i / 44100.0f);
                writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
            }
        }
        return true;
    });

    // Wait for jobs to complete
    Job snapA, snapB;
    while (!queue.getJob(jobIdA, snapA) || !queue.getJob(jobIdB, snapB) || snapA.status != JobStatus::Done || snapB.status != JobStatus::Done) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    REQUIRE(fileA.existsAsFile() == true);
    REQUIRE(fileB.existsAsFile() == true);
    REQUIRE(fileA.getSize() > 0);
    REQUIRE(fileB.getSize() > 0);

    std::ifstream sA(fileA.getFullPathName().toStdString(), std::ios::binary);
    std::ifstream sB(fileB.getFullPathName().toStdString(), std::ios::binary);
    std::string contentA((std::istreambuf_iterator<char>(sA)), std::istreambuf_iterator<char>());
    std::string contentB((std::istreambuf_iterator<char>(sB)), std::istreambuf_iterator<char>());

    REQUIRE(contentA != contentB);
}
