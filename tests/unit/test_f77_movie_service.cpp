/* F77: original generated movies. Literal flash timestamps independently specify
   the alignment oracle. No personal media, network, or external codec install. */
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <state/MovieService.h>
#include <state/MovieWorkerClient.h>
#include <state/MovieDelivery.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif
using namespace MusiqueBox;
namespace {
#if JUCE_WINDOWS
using Microsoft::WRL::ComPtr;
struct FixtureRuntime {
    HRESULT com{CoInitializeEx(nullptr,COINIT_MULTITHREADED)}, mf{MFStartup(MF_VERSION)};
    ~FixtureRuntime() { if (SUCCEEDED(mf)) MFShutdown(); if (SUCCEEDED(com)) CoUninitialize(); }
};
bool retimeFixture(const juce::File& file,int fps,bool variable,int timestampScale);
bool fixture(const juce::File& file,int fps,bool variable=false,int seconds=2,int timestampScale=1) {
    FixtureRuntime runtime; if (FAILED(runtime.mf)) return false;
    ComPtr<IMFSinkWriter> writer;
    if (FAILED(MFCreateSinkWriterFromURL(file.getFullPathName().toWideCharPointer(),nullptr,nullptr,&writer))) return false;
    ComPtr<IMFMediaType> output,input; MFCreateMediaType(&output); MFCreateMediaType(&input);
    output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video); output->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
    output->SetUINT32(MF_MT_AVG_BITRATE,400000); output->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    MFSetAttributeSize(output.Get(),MF_MT_FRAME_SIZE,160,96); MFSetAttributeRatio(output.Get(),MF_MT_FRAME_RATE,fps,1);
    MFSetAttributeRatio(output.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
    DWORD index=0; if (FAILED(writer->AddStream(output.Get(),&index))) return false;
    input->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video); input->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);
    input->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    input->SetUINT32(MF_MT_DEFAULT_STRIDE,160*4); // generated rows are explicitly top-down
    MFSetAttributeSize(input.Get(),MF_MT_FRAME_SIZE,160,96); MFSetAttributeRatio(input.Get(),MF_MT_FRAME_RATE,fps,1);
    MFSetAttributeRatio(input.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
    if (FAILED(writer->SetInputMediaType(index,input.Get(),nullptr)) || FAILED(writer->BeginWriting())) return false;
    LONGLONG timestamp=0;
    for (int f=0;f<fps*seconds;++f) {
        ComPtr<IMFSample> sample; ComPtr<IMFMediaBuffer> buffer; MFCreateSample(&sample); MFCreateMemoryBuffer(160*96*4,&buffer);
        juce::Image picture(juce::Image::RGB,160,96,true);
        { juce::Graphics graphics(picture);
        graphics.fillAll((f==fps || f==(int)std::lround(fps*0.2) || f==(int)std::lround(fps*1.8)) ? juce::Colour(0,255,0) : f<fps ? juce::Colours::red : juce::Colours::black);
        graphics.setColour(juce::Colours::white); graphics.setFont(14.0f);
        graphics.drawText("Frame "+juce::String(f)+" / "+juce::String(fps)+" fps",0,0,160,20,juce::Justification::centred); }
        BYTE* bytes=nullptr; buffer->Lock(&bytes,nullptr,nullptr);
        juce::Image::BitmapData pixels(picture,juce::Image::BitmapData::readOnly);
        for (int y=0;y<96;++y) for (int x=0;x<160;++x) {
            const auto colour=pixels.getPixelColour(x,y); const int p=(y*160+x)*4; bytes[p]=colour.getBlue(); bytes[p+1]=colour.getGreen(); bytes[p+2]=colour.getRed(); bytes[p+3]=255;
        }
        buffer->Unlock(); buffer->SetCurrentLength(160*96*4); sample->AddBuffer(buffer.Get());
        const LONGLONG duration=10000000LL/fps;
        sample->SetSampleTime(timestamp); sample->SetSampleDuration(duration); timestamp+=duration;
        if (FAILED(writer->WriteSample(index,sample.Get()))) return false;
    }
    const bool success=SUCCEEDED(writer->Finalize());writer.Reset();
    return success && (!(variable || timestampScale!=1) || retimeFixture(file,fps,variable,timestampScale));
}
bool retimeFixture(const juce::File& file,int fps,bool variable,int timestampScale) {
    ComPtr<IMFSourceReader> reader;ComPtr<IMFSinkWriter> writer;ComPtr<IMFMediaType> type;
    if(FAILED(MFCreateSourceReaderFromURL(file.getFullPathName().toWideCharPointer(),nullptr,&reader)))return false;
    if(FAILED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,&type)))return false;
    if(FAILED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,type.Get())))return false;
    const auto staged=file.getSiblingFile("retimed-"+file.getFileName());
    if(FAILED(MFCreateSinkWriterFromURL(staged.getFullPathName().toWideCharPointer(),nullptr,nullptr,&writer)))return false;
    DWORD index=0;if(FAILED(writer->AddStream(type.Get(),&index)) || FAILED(writer->SetInputMediaType(index,type.Get(),nullptr)) || FAILED(writer->BeginWriting()))return false;
    LONGLONG timestamp=0;bool ended=false;int frame=0;
    for(int attempt=0;attempt<1000;++attempt) {
        DWORD flags=0;LONGLONG oldTime=0;ComPtr<IMFSample> sample;
        if(FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,nullptr,&flags,&oldTime,&sample)))return false;
        if(flags & MF_SOURCE_READERF_ENDOFSTREAM){ended=true;break;}if(!sample)continue;
        const LONGLONG duration=(variable?(frame%2==0?200000LL:600000LL):10000000LL/fps)*timestampScale;
        sample->SetSampleTime(timestamp);sample->SetSampleDuration(duration);sample->SetUINT64(MFSampleExtension_DecodeTimestamp,(UINT64)timestamp);
        if(FAILED(writer->WriteSample(index,sample.Get())))return false;timestamp+=duration;++frame;
    }
    if(!ended || FAILED(writer->Finalize()))return false;writer.Reset();reader.Reset();
    return staged.replaceFileIn(file);
}
#endif
struct Folder {
    juce::File dir{juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f77-"+juce::Uuid().toString())};
    Folder() { dir.createDirectory(); }
};
void clickWav(const juce::File& file) {
    juce::WavAudioFormat format; auto stream=file.createOutputStream();
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.release(),48000,2,24,{},0));
    REQUIRE(writer); juce::AudioBuffer<float> audio(2,144000); audio.clear();
    for(int sample:{33600,72000,110400}) { audio.setSample(0,sample,0.75f);audio.setSample(1,sample,0.75f); }
    REQUIRE(writer->writeFromAudioSampleBuffer(audio,0,audio.getNumSamples()));
}
}
#if JUCE_WINDOWS
bool f77MakeMovieFixture(const juce::File& file,int fps,int seconds) { return fixture(file,fps,false,seconds); }
#endif
TEST_CASE("F77 rejects unsupported input without replacing metadata", "[f77]") {
    MovieReference movie; movie.path="unchanged";
    REQUIRE_FALSE(MovieService::probe("missing.mp4",movie).success);
    REQUIRE(movie.path=="unchanged");
    REQUIRE(MovieService::movieTime(7.5,2.0)==5.5);
    REQUIRE(MovieService::movieTime(1.0,2.0)==-1.0);
}
#if JUCE_WINDOWS
TEST_CASE("F77 original 24 25 30 fps movies use presentation timestamps", "[f77]") {
    Folder folder;
    for (int fps : {24,25,30}) {
        auto file=folder.dir.getChildFile("flash-"+juce::String(fps)+".mp4"); REQUIRE(fixture(file,fps));
        MovieReference movie; auto result=MovieService::probe(file.getFullPathName().toStdString(),movie);
        INFO(result.error); REQUIRE(result.success); REQUIRE(movie.width==160); REQUIRE(movie.height==96);
        REQUIRE(movie.durationSeconds>1.9); REQUIRE(MovieService::sourceMatches(movie));
        MovieDecoder decoder; REQUIRE(decoder.open(movie).success); MovieFrame frame;
        result=decoder.frameAt(MovieService::movieTime(1.501,0.5),frame); INFO(result.error); REQUIRE(result.success);
        REQUIRE(std::abs(frame.timestampSeconds-1.0)<1.0/fps);
        REQUIRE(frame.image.getPixelAt(80,48).getGreen()>180);
        juce::PNGImageFormat png;auto imageOutput=folder.dir.getChildFile("decoded-"+juce::String(fps)+".png").createOutputStream();REQUIRE(imageOutput);REQUIRE(png.writeImageToStream(frame.image,*imageOutput));
        REQUIRE(decoder.frameAt(0.1,frame).success); REQUIRE(frame.image.getPixelAt(80,48).getRed()>180);
        REQUIRE(decoder.frameAt(-0.1,frame).success); REQUIRE_FALSE(frame.image.isValid());
    }
}
TEST_CASE("F77 variable frame timestamps are not nominal frame numbers", "[f77]") {
    Folder folder; auto file=folder.dir.getChildFile("variable.mp4"); REQUIRE(fixture(file,25,true));
    MovieReference movie; REQUIRE(MovieService::probe(file.getFullPathName().toStdString(),movie).success);
    MovieDecoder decoder; REQUIRE(decoder.open(movie).success); MovieFrame frame;
    REQUIRE(decoder.frameAt(0.99,frame).success);
    REQUIRE(std::abs(frame.timestampSeconds-0.98)<0.001);
    REQUIRE(frame.image.getPixelAt(80,48).getGreen()>180);
    REQUIRE(decoder.frameAt(1.03,frame).success);
    REQUIRE(std::abs(frame.timestampSeconds-0.98)<0.001);
    REQUIRE(decoder.frameAt(1.05,frame).success);
    REQUIRE(std::abs(frame.timestampSeconds-1.04)<0.001);
}
TEST_CASE("F77 offset WAV and movie export preserve source and old destinations", "[f77]") {
    Folder folder; auto source=folder.dir.getChildFile("original.mp4"); REQUIRE(fixture(source,25));
    MovieReference movie; REQUIRE(MovieService::probe(source.getFullPathName().toStdString(),movie).success); movie.offsetSeconds=0.5;
    auto song=folder.dir.getChildFile("song.wav"), wav=folder.dir.getChildFile("aligned.wav"), mp4=folder.dir.getChildFile("delivered.mp4"); clickWav(song);
    auto result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),wav.getFullPathName().toStdString(),false,false);
    INFO(result.error); REQUIRE(result.success);
    juce::WavAudioFormat format; std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(wav.createInputStream().release(),true));
    REQUIRE(reader); juce::AudioBuffer<float> audio(2,3); REQUIRE(reader->read(&audio,0,3,47999,true,true));
    REQUIRE(std::abs(audio.getSample(0,1)-0.75f)<0.0001f);
    REQUIRE(std::abs(audio.getSample(0,0))<0.0001f);
    for(int landmark:{9600,48000,86400}) {
        REQUIRE(reader->read(&audio,0,3,landmark-1,true,true));
        REQUIRE(std::abs(audio.getSample(0,1)-0.75f)<0.0001f);
    }
    const auto old=juce::SHA256(wav).toHexString();
    REQUIRE_FALSE(MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),wav.getFullPathName().toStdString(),false,false,[]{return true;}).success);
    REQUIRE(juce::SHA256(wav).toHexString()==old);
    result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),mp4.getFullPathName().toStdString(),false,true);
    INFO(result.error); REQUIRE(result.success); REQUIRE(MovieService::sourceMatches(movie));
    MovieReference delivered;result=MovieService::probe(mp4.getFullPathName().toStdString(),delivered);INFO(result.error);REQUIRE(result.success); REQUIRE(delivered.hasAudio);
    auto* manifest=new juce::DynamicObject();manifest->setProperty("audio_movie",mp4.getFullPathName());manifest->setProperty("sha256",juce::String(delivered.identity));
    manifest->setProperty("width",delivered.width);manifest->setProperty("height",delivered.height);manifest->setProperty("flash_seconds",1.0);manifest->setProperty("click_seconds",1.0);
    juce::Array<juce::var> landmarks;for(double second:{0.2,1.0,1.8})landmarks.add(second);manifest->setProperty("landmarks_seconds",juce::var(landmarks));
    REQUIRE(folder.dir.getParentDirectory().getChildFile("f77-fixtures.json").replaceWithText(juce::JSON::toString(juce::var(manifest),true)));
    auto extracted=folder.dir.getChildFile("reference.wav");
    result=MovieService::extractAudio(delivered,extracted.getFullPathName().toStdString()); INFO(result.error); REQUIRE(result.success);
    std::unique_ptr<juce::AudioFormatReader> reference(format.createReaderFor(extracted.createInputStream().release(),true));
    REQUIRE(reference); juce::AudioBuffer<float> click(2,4800);
    REQUIRE(reference->read(&click,0,4800,(juce::int64)(reference->sampleRate*0.95),true,true));
    REQUIRE(click.getMagnitude(0,4800)>0.1f);
    auto mixed=folder.dir.getChildFile("mixed.wav");
    result=MovieService::exportSoundtrack(delivered,song.getFullPathName().toStdString(),mixed.getFullPathName().toStdString(),true,false);
    INFO(result.error); REQUIRE(result.success);
    std::unique_ptr<juce::AudioFormatReader> mix(format.createReaderFor(mixed.createInputStream().release(),true));
    REQUIRE(mix); REQUIRE(mix->read(&click,0,4800,45600,true,true)); REQUIRE(click.getMagnitude(0,4800)>0.1f);
    REQUIRE(mix->read(&click,0,4800,69600,true,true)); REQUIRE(click.getMagnitude(0,4800)>0.7f);
    source.appendText("changed"); REQUIRE_FALSE(MovieService::sourceMatches(movie));
    REQUIRE_FALSE(MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),wav.getFullPathName().toStdString(),false,false).success);
    REQUIRE(juce::SHA256(wav).toHexString()==old);
}
#endif

#if JUCE_WINDOWS
TEST_CASE("F77 codec deadline and malformed child responses are failures", "[f77]") {
    const auto helper=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ToccoMovieFaultWorker.exe");
    REQUIRE(helper.existsAsFile());
    MovieDetail::MovieChild missing(helper.getSiblingFile("not-installed-f77-worker.exe"));juce::var missingReply;
    auto unavailable=missing.call(juce::JSON::parse("{\"op\":\"probe\"}"),missingReply,500);
    REQUIRE_FALSE(unavailable.success);REQUIRE(unavailable.error.find("missing")!=std::string::npos);
    auto* request=new juce::DynamicObject();request->setProperty("op","stall");juce::var reply;
    MovieDetail::MovieChild stalled(helper);
    const auto start=juce::Time::getMillisecondCounterHiRes();
    auto result=stalled.call(juce::var(request),reply,500);
    REQUIRE_FALSE(result.success); REQUIRE(result.error.find("deadline")!=std::string::npos);
    REQUIRE(juce::Time::getMillisecondCounterHiRes()-start<6000);
    REQUIRE(stalled.process==nullptr);
    auto* malformed=new juce::DynamicObject();malformed->setProperty("op","malformed");
    MovieDetail::MovieChild invalid(helper);result=invalid.call(juce::var(malformed),reply,5000);
    REQUIRE_FALSE(result.success);REQUIRE(result.error.find("malformed")!=std::string::npos);
}
TEST_CASE("F77 codec and output replacement failures preserve previous destination", "[f77]") {
    Folder folder;auto source=folder.dir.getChildFile("invalid.mp4"),song=folder.dir.getChildFile("song.wav"),destination=folder.dir.getChildFile("old.mp4");
    REQUIRE(source.replaceWithText("Not H264"));REQUIRE(destination.replaceWithText("previous delivery"));clickWav(song);
    MovieReference movie;movie.path=source.getFullPathName().toStdString();movie.identity=juce::SHA256(source).toHexString().toStdString();movie.durationSeconds=2;
    const auto previous=juce::SHA256(destination).toHexString();
    auto result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),false,true);
    REQUIRE_FALSE(result.success);REQUIRE(juce::SHA256(destination).toHexString()==previous);
    REQUIRE(source.deleteFile());REQUIRE(fixture(source,25));REQUIRE(MovieService::probe(source.getFullPathName().toStdString(),movie).success);
    REQUIRE(destination.setReadOnly(true));
    result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),false,true);
    destination.setReadOnly(false);
    REQUIRE_FALSE(result.success);REQUIRE(juce::SHA256(destination).toHexString()==previous);
}
#endif

#if JUCE_WINDOWS
TEST_CASE("F77 simulated disk-full worker preserves destination and removes partial staging", "[f77]") {
    Folder folder;auto source=folder.dir.getChildFile("source.mp4"),destination=folder.dir.getChildFile("old.mp4");
    REQUIRE(source.replaceWithText("owned generated fixture"));REQUIRE(destination.replaceWithText("old output bytes"));
    MovieReference movie;movie.path=source.getFullPathName().toStdString();movie.identity=juce::SHA256(source).toHexString().toStdString();
    auto* request=new juce::DynamicObject();request->setProperty("op","export");
    const auto helper=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ToccoMovieFaultWorker.exe");
    auto result=MovieDetail::deliver(movie,juce::var(request),destination.getFullPathName().toStdString(),{},helper);
    REQUIRE_FALSE(result.success);REQUIRE(result.error.find("disk full")!=std::string::npos);
    REQUIRE(destination.loadFileAsString()=="old output bytes");
    REQUIRE(folder.dir.findChildFiles(juce::File::findDirectories,false,".tocco-movie-job-*").isEmpty());
    auto* stalled=new juce::DynamicObject();stalled->setProperty("op","stall_export");
    result=MovieDetail::deliver(movie,juce::var(stalled),destination.getFullPathName().toStdString(),{},helper,500);
    REQUIRE_FALSE(result.success);REQUIRE(result.error.find("deadline")!=std::string::npos);
    REQUIRE(destination.loadFileAsString()=="old output bytes");
    REQUIRE(folder.dir.findChildFiles(juce::File::findDirectories,false,".tocco-movie-job-*").isEmpty());
}
#endif

#if JUCE_WINDOWS
// Resource: one original 2s movie and a deliberate bounded 31s pause. This is
// longer than the production helper's 30s idle lifetime, without changing it.
TEST_CASE("F77 paused decoder reopens after its real idle process exits", "[f77]") {
    Folder folder;auto source=folder.dir.getChildFile("paused.mp4");REQUIRE(fixture(source,25));
    MovieReference movie;REQUIRE(MovieService::probe(source.getFullPathName().toStdString(),movie).success);
    MovieDecoder decoder;REQUIRE(decoder.open(movie).success);MovieFrame before,after;
    REQUIRE(decoder.frameAt(1.001,before).success);
    juce::Thread::sleep(31000);
    auto result=decoder.frameAt(1.001,after);INFO(result.error);REQUIRE(result.success);
    REQUIRE(std::abs(after.timestampSeconds-before.timestampSeconds)<0.0001);
    REQUIRE(after.image.getPixelAt(80,48).getGreen()>180);
}
#endif

#if JUCE_WINDOWS
// Fifty coded frames span ten minutes: bounded fixture cost, genuine late
// presentation timestamps. This does not claim a dense long-film stress run.
TEST_CASE("F77 sparse long movie seeks by literal late presentation timestamp", "[f77]") {
    Folder folder;auto source=folder.dir.getChildFile("ten-minute-sparse.mp4");REQUIRE(fixture(source,25,false,2,300));
    MovieReference movie;auto result=MovieService::probe(source.getFullPathName().toStdString(),movie);INFO(result.error);REQUIRE(result.success);
    REQUIRE(movie.durationSeconds>580);
    MovieDecoder decoder;REQUIRE(decoder.open(movie).success);MovieFrame frame;
    result=decoder.frameAt(550.0,frame);INFO(result.error);REQUIRE(result.success);
    REQUIRE(std::abs(frame.timestampSeconds-540.0)<0.001);
    REQUIRE(frame.image.getPixelAt(80,48).getGreen()>180);
}
#endif

TEST_CASE("F77 refuses network paths before accessing movies or outputs", "[f77]") {
    MovieReference movie;movie.path="\\\\not-contacted.invalid\\share\\movie.mp4";
    auto result=MovieService::probe(movie.path,movie);
    REQUIRE_FALSE(result.success);REQUIRE(result.error.find("local drive")!=std::string::npos);
    Folder folder;auto output=folder.dir.getChildFile("old.mp4");REQUIRE(output.replaceWithText("old"));
    result=MovieService::exportSoundtrack(movie,folder.dir.getChildFile("song.wav").getFullPathName().toStdString(),output.getFullPathName().toStdString(),false,true);
    REQUIRE_FALSE(result.success);REQUIRE(output.loadFileAsString()=="old");
}

#if JUCE_WINDOWS
// A valid174-character output previously expanded into an invalid261-character
// native scratch path. Exercise the real parent+child transaction, including mix.
TEST_CASE("F77 valid nested delivery paths survive owned staging expansion", "[f77]") {
    Folder folder;const int padding=161-folder.dir.getFullPathName().length()-1;REQUIRE(padding>0);
    const auto destinationFolder=folder.dir.getChildFile(juce::String::repeatedString("p",padding));REQUIRE(destinationFolder.createDirectory());
    auto source=folder.dir.getChildFile("original.mp4"),song=folder.dir.getChildFile("song.wav");REQUIRE(fixture(source,25));clickWav(song);
    MovieReference movie;REQUIRE(MovieService::probe(source.getFullPathName().toStdString(),movie).success);
    const auto destination=destinationFolder.getChildFile("preserve.wav"),copy=destinationFolder.getChildFile("preserve.mp4");
    REQUIRE(destination.getFullPathName().length()==174);REQUIRE(destination.replaceWithText("existing output"));
    auto result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),false,false);
    INFO(result.error);REQUIRE(result.success);
    juce::WavAudioFormat format;std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(destination.createInputStream().release(),true));
    REQUIRE(reader);REQUIRE(reader->lengthInSamples==96000);reader.reset();
    result=MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),copy.getFullPathName().toStdString(),false,true);
    INFO(result.error);REQUIRE(result.success);MovieReference withAudio;REQUIRE(MovieService::probe(copy.getFullPathName().toStdString(),withAudio).success);
    result=MovieService::exportSoundtrack(withAudio,song.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),true,false);
    INFO(result.error);REQUIRE(result.success);const auto preserved=juce::SHA256(destination).toHexString();
    REQUIRE_FALSE(MovieService::exportSoundtrack(movie,song.getFullPathName().toStdString(),destination.getFullPathName().toStdString(),false,false,[]{return true;}).success);
    REQUIRE(juce::SHA256(destination).toHexString()==preserved);REQUIRE(MovieService::sourceMatches(movie));
    REQUIRE(destinationFolder.findChildFiles(juce::File::findDirectories,false,".tocco-movie-job-*").isEmpty());
}
#endif
