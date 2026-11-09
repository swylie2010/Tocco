/* F77 MovieService: bounded, worker-owned native Windows movie I/O.
   Presentation timestamps, not nominal frame rates, select displayed frames. */
#include "MovieService.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <algorithm>
#include <mutex>
#include <condition_variable>
#include <chrono>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <propvarutil.h>
#pragma comment(lib,"mfplat.lib")
#pragma comment(lib,"mfreadwrite.lib")
#pragma comment(lib,"mfuuid.lib")
#pragma comment(lib,"propsys.lib")
#endif
namespace MusiqueBox {
namespace {
MovieResult failure(const std::string& text) { return {false,text}; }
#if JUCE_WINDOWS
using Microsoft::WRL::ComPtr;
struct SourceLease {
    HANDLE handle{INVALID_HANDLE_VALUE};
    explicit SourceLease(const std::string& path) {
        handle=CreateFileW(juce::String(path).toWideCharPointer(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    }
    ~SourceLease() { if (handle!=INVALID_HANDLE_VALUE) CloseHandle(handle); }
    bool valid() const { return handle!=INVALID_HANDLE_VALUE; }
};
struct Runtime {
    HRESULT com{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    HRESULT mf{MFStartup(MF_VERSION)};
    ~Runtime() { if (SUCCEEDED(mf)) MFShutdown(); if (SUCCEEDED(com)) CoUninitialize(); }
};
MovieResult hrFailure(const char* operation, HRESULT hr) {
    return failure(std::string(operation)+" (Windows media error "+juce::String::toHexString((int)hr).toStdString()+")");
}
class ReaderCallback final : public IMFSourceReaderCallback {
public:
    std::atomic<ULONG> refs{1};
    std::mutex mutex; std::condition_variable event;
    bool ready{false}; HRESULT status{S_OK}; DWORD flags{0}; LONGLONG stamp{0}; ComPtr<IMFSample> sample;
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER; *out=nullptr;
        if (iid==__uuidof(IUnknown) || iid==__uuidof(IMFSourceReaderCallback)) { *out=this; AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override { auto n=--refs; if (!n) delete this; return n; }
    STDMETHODIMP OnReadSample(HRESULT hr,DWORD,DWORD f,LONGLONG t,IMFSample* value) override {
        { std::lock_guard<std::mutex> lock(mutex); status=hr; flags=f; stamp=t; sample=value; ready=true; }
        event.notify_one(); return S_OK;
    }
    STDMETHODIMP OnEvent(DWORD,IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
};
struct MediaReader {
    ComPtr<IMFSourceReader> reader; ComPtr<ReaderCallback> callback; bool poisoned{false};
    IMFSourceReader* operator->() const { return reader.Get(); }
    IMFSourceReader* Get() const { return reader.Get(); }
    explicit operator bool() const { return reader.Get()!=nullptr; }
    void Reset() { reader.Reset(); callback.Reset(); poisoned=false; }
    HRESULT read(DWORD stream,DWORD* flags,LONGLONG* stamp,ComPtr<IMFSample>& sample) {
        if (poisoned) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        { std::lock_guard<std::mutex> lock(callback->mutex); callback->ready=false; callback->sample.Reset(); }
        auto hr=reader->ReadSample(stream,0,nullptr,nullptr,nullptr,nullptr); if (FAILED(hr)) return hr;
        std::unique_lock<std::mutex> lock(callback->mutex);
        if (!callback->event.wait_for(lock,std::chrono::seconds(5),[&]{return callback->ready;})) { poisoned=true; return HRESULT_FROM_WIN32(WAIT_TIMEOUT); }
        *flags=callback->flags; *stamp=callback->stamp; sample=callback->sample; return callback->status;
    }
};
HRESULT readerFor(const std::string& path, MediaReader& reader, bool video) {
    ComPtr<IMFAttributes> attrs;
    HRESULT hr=MFCreateAttributes(&attrs,3); if (FAILED(hr)) return hr;
    reader.callback.Attach(new ReaderCallback());
    attrs->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK,reader.callback.Get());
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,video ? TRUE : FALSE);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,FALSE);
    return MFCreateSourceReaderFromURL(juce::String(path).toWideCharPointer(),attrs.Get(),&reader.reader);
}
HRESULT selectType(IMFSourceReader* reader,DWORD stream, const GUID& major,const GUID& subtype) {
    ComPtr<IMFMediaType> type;
    HRESULT hr=MFCreateMediaType(&type);
    if (FAILED(hr)) return hr;
    type->SetGUID(MF_MT_MAJOR_TYPE,major); type->SetGUID(MF_MT_SUBTYPE,subtype);
    return reader->SetCurrentMediaType(stream,nullptr,type.Get());
}
#endif
}
double MovieService::movieTime(double transportSeconds,double offsetSeconds) { return transportSeconds-offsetSeconds; }
bool MovieService::sourceMatches(const MovieReference& movie) {
    const juce::File file{juce::String(movie.path)};
    if (!file.existsAsFile() || movie.identity.empty()) return false;
    return juce::SHA256(file).toHexString().toStdString()==movie.identity;
}
#if JUCE_WINDOWS
namespace {
MovieResult verifyVideoDecoder(MediaReader& reader) {
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE);reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM,TRUE);
    auto hr=selectType(reader.Get(),MF_SOURCE_READER_FIRST_VIDEO_STREAM,MFMediaType_Video,MFVideoFormat_RGB32);
    if(FAILED(hr))return hrFailure("H.264 decoder unavailable",hr);
    for(int attempt=0;attempt<8;++attempt) {
        DWORD flags=0;LONGLONG timestamp=0;ComPtr<IMFSample> sample;
        hr=reader.read(MF_SOURCE_READER_FIRST_VIDEO_STREAM,&flags,&timestamp,sample);
        if(FAILED(hr))return hrFailure("Cannot decode movie's first frame",hr);
        if(sample)return {true,{}};
        if(flags & MF_SOURCE_READERF_ENDOFSTREAM)break;
    }
    return failure("Movie contains no decodable first frame.");
}
MovieResult verifyAudioDecoder(MediaReader& reader) {
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE);reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM,TRUE);
    auto hr=selectType(reader.Get(),MF_SOURCE_READER_FIRST_AUDIO_STREAM,MFMediaType_Audio,MFAudioFormat_PCM);
    if(FAILED(hr))return hrFailure("AAC decoder unavailable",hr);
    PROPVARIANT beginning;PropVariantInit(&beginning);beginning.vt=VT_I8;beginning.hVal.QuadPart=0;
    hr=reader->SetCurrentPosition(GUID_NULL,beginning);if(FAILED(hr))return hrFailure("Cannot rewind reference audio for admission",hr);
    for(int attempt=0;attempt<8;++attempt) {
        DWORD flags=0;LONGLONG timestamp=0;ComPtr<IMFSample> sample;
        hr=reader.read(MF_SOURCE_READER_FIRST_AUDIO_STREAM,&flags,&timestamp,sample);
        if(FAILED(hr))return hrFailure("Cannot decode movie's reference audio",hr);
        if(sample)return {true,{}};
        if(flags & MF_SOURCE_READERF_ENDOFSTREAM)break;
    }
    return failure("Movie contains no decodable reference audio.");
}
MovieResult readVideoMetadata(MediaReader& reader,MovieReference& candidate) {
    ComPtr<IMFMediaType> type; auto hr=reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,&type);
    if (FAILED(hr)) return hrFailure("Movie has no readable video",hr);
    GUID subtype{}; type->GetGUID(MF_MT_SUBTYPE,&subtype);
    if (subtype!=MFVideoFormat_H264) return failure("Supported movie video is H.264 in MP4.");
    UINT32 w=0,h=0,n=0,d=0; MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&w,&h);
    MFGetAttributeRatio(type.Get(),MF_MT_FRAME_RATE,&n,&d);
    if (!w || !h || w>3840 || h>2160) return failure("Movie dimensions must be at most 3840 x 2160.");
    candidate.width=(int)w; candidate.height=(int)h; candidate.frameRate=d ? double(n)/d : 0;
    return {true,{}};
}
MovieResult readDuration(MediaReader& reader,MovieReference& candidate) {
    PROPVARIANT duration; PropVariantInit(&duration);
    const auto hr=reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE,MF_PD_DURATION,&duration);
    if (SUCCEEDED(hr) && duration.vt==VT_UI8) candidate.durationSeconds=double(duration.uhVal.QuadPart)/1e7;
    PropVariantClear(&duration);
    if (!(candidate.durationSeconds>0) || candidate.durationSeconds>21600) return failure("Movie duration must be between zero and six hours.");
    return {true,{}};
}
MovieResult readAudioMetadata(MediaReader& reader,MovieReference& candidate) {
    ComPtr<IMFMediaType> audio;
    if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,0,&audio))) {
        GUID subtype{};audio->GetGUID(MF_MT_SUBTYPE,&subtype);
        if (subtype!=MFAudioFormat_AAC) return failure("Supported reference audio is AAC.");
        candidate.hasAudio=true;
    }
    return {true,{}};
}
}
#endif
MovieResult MovieService::probe(const std::string& path,MovieReference& result) {
    try {
        const juce::File file{juce::String(path)};
        if (!file.existsAsFile() || !file.hasFileExtension("mp4")) return failure("Choose a local MP4 movie (H.264 video, optional AAC audio).");
        if (file.getSize()<=0 || file.getSize()>32LL*1024*1024*1024) return failure("Movie must be nonempty and at most 32 GiB.");
#if JUCE_WINDOWS
        Runtime runtime; MediaReader reader;
        auto hr=readerFor(path,reader,true); if (FAILED(hr)) return hrFailure("Cannot open movie",hr);
        MovieReference candidate; candidate.path=file.getFullPathName().toStdString();
        auto admission=readVideoMetadata(reader,candidate); if(!admission.success)return admission;
        admission=readDuration(reader,candidate); if(!admission.success)return admission;
        admission=readAudioMetadata(reader,candidate); if(!admission.success)return admission;
        admission=verifyVideoDecoder(reader);if(!admission.success)return admission;
        if(candidate.hasAudio) { admission=verifyAudioDecoder(reader);if(!admission.success)return admission; }
        candidate.identity=juce::SHA256(file).toHexString().toStdString(); result=candidate; return {true,{}};
#else
        return failure("Movie support requires Windows Media Foundation.");
#endif
    } catch (const std::exception& e) { return failure(e.what()); }
}
#if JUCE_WINDOWS
MovieResult imageFromSample(IMFSample* sample,const MovieReference& movie,double pts,LONG fallbackStride,MovieFrame& decoded) {
    ComPtr<IMFMediaBuffer> buffer; auto hr=sample->GetBufferByIndex(0,&buffer);
    if (FAILED(hr)) return hrFailure("Movie frame buffer failed",hr);
    ComPtr<IMF2DBuffer> planar; buffer.As(&planar);
    BYTE* bytes=nullptr; DWORD length=0; LONG stride=fallbackStride;
    hr=planar ? planar->Lock2D(&bytes,&stride) : buffer->Lock(&bytes,nullptr,&length);
    if (FAILED(hr)) return hrFailure("Movie frame lock failed",hr);
    const int w=movie.width,h=movie.height;
    if (!planar && length<(DWORD)(std::abs(stride)*h)) { buffer->Unlock(); return failure("Movie decoder returned an incomplete frame."); }
    if (!planar && stride<0) bytes+=std::abs(stride)*(h-1);
    decoded.image=juce::Image(juce::Image::RGB,w,h,false);
    {
        juce::Image::BitmapData pixels(decoded.image,juce::Image::BitmapData::writeOnly);
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const auto* pixel=bytes+y*stride+x*4;
            reinterpret_cast<juce::PixelRGB*>(pixels.getPixelPointer(x,y))->setARGB(255,pixel[2],pixel[1],pixel[0]);
        }
    }
    if(planar) planar->Unlock2D(); else buffer->Unlock();
    decoded.timestampSeconds=pts; LONGLONG duration=0; sample->GetSampleDuration(&duration);
    decoded.durationSeconds=double(duration)/1e7; return {true,{}};
}
#endif
struct MovieDecoder::Impl {
#if JUCE_WINDOWS
    Runtime runtime;
    MediaReader reader;
    LONG stride{0};
#endif
    MovieReference movie;
    MovieFrame previous, future;
    double lastRequest{-1};
};
MovieDecoder::MovieDecoder():impl(std::make_unique<Impl>()) {}
MovieDecoder::~MovieDecoder()=default;
MovieResult MovieDecoder::open(const MovieReference& movie) {
#if JUCE_WINDOWS
    MovieReference verified; auto validation=MovieService::probe(movie.path,verified);
    if (!validation.success) return validation;
    if (verified.identity!=movie.identity) return failure("Movie is missing or changed; relink it before playing.");
    verified.offsetSeconds=movie.offsetSeconds;
    impl->reader.Reset(); auto hr=readerFor(movie.path,impl->reader,true);
    if (FAILED(hr)) return hrFailure("Cannot open movie decoder",hr);
    impl->reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE);
    impl->reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM,TRUE);
    hr=selectType(impl->reader.Get(),MF_SOURCE_READER_FIRST_VIDEO_STREAM,MFMediaType_Video,MFVideoFormat_RGB32);
    if (FAILED(hr)) return hrFailure("H.264 decoder unavailable",hr);
    ComPtr<IMFMediaType> actual;impl->reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,&actual);
    UINT32 stride=0;if(!actual || FAILED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE,&stride))) {
        LONG fallback=0;MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1,verified.width,&fallback);stride=(UINT32)fallback;
    }
    impl->stride=(LONG)stride;
    impl->movie=verified; impl->lastRequest=-1; impl->previous={}; impl->future={}; return {true,{}};
#else
    juce::ignoreUnused(movie); return failure("Movie support requires Windows.");
#endif
}
MovieResult MovieDecoder::frameAt(double seconds,MovieFrame& frame) {
#if JUCE_WINDOWS
    if (!impl->reader || !std::isfinite(seconds)) return failure("Movie decoder is not ready.");
    if (seconds<0 || seconds>=impl->movie.durationSeconds) { frame={}; return {true,{}}; }
    const bool seek=impl->lastRequest<0 || seconds<impl->lastRequest || seconds-impl->lastRequest>0.5;
    HRESULT hr=S_OK;
    MovieFrame selected=impl->previous;
    if (seek) {
        PROPVARIANT position; PropVariantInit(&position); position.vt=VT_I8; position.hVal.QuadPart=(LONGLONG)(seconds*1e7);
        hr=impl->reader->SetCurrentPosition(GUID_NULL,position);
        if (FAILED(hr)) return hrFailure("Movie seek failed",hr);
        selected={}; impl->future={};
    }
    impl->lastRequest=seconds;
    if (impl->future.image.isValid()) {
        if (impl->future.timestampSeconds>seconds) { frame=selected; return {true,{}}; }
        selected=impl->future; impl->future={};
    }
    const auto deadline=juce::Time::getMillisecondCounterHiRes()+5000;bool located=false;
    for (int i=0;i<600 && juce::Time::getMillisecondCounterHiRes()<deadline;++i) {
        DWORD flags=0; LONGLONG stamp=0; ComPtr<IMFSample> sample;
        hr=impl->reader.read(MF_SOURCE_READER_FIRST_VIDEO_STREAM,&flags,&stamp,sample);
        if (FAILED(hr)) return hrFailure("Movie decode failed",hr);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { located=true;break; }
        if (!sample) continue;
        const double pts=double(stamp)/1e7;
        MovieFrame decoded;
        auto imageResult=imageFromSample(sample.Get(),impl->movie,pts,impl->stride,decoded);
        if (!imageResult.success) return imageResult;
        if (pts>seconds) { impl->future=std::move(decoded);located=true;break; }
        selected=std::move(decoded);
        if (pts>=seconds) { located=true;break; }
    }
    if(!located)return failure("Movie frame search exhausted its 600-sample/5-second budget.");
    if(!selected.image.isValid() && !impl->future.image.isValid())return failure("No movie frame at the requested timestamp.");
    impl->previous=selected; frame=std::move(selected); return {true,{}};
#else
    juce::ignoreUnused(seconds,frame); return failure("Movie support requires Windows.");
#endif
}
}
namespace MusiqueBox {
namespace {
#if JUCE_WINDOWS
MovieResult writePcmSample(IMFSample* sample,UINT32 channels,juce::int64 skip,juce::int64& cursor,juce::AudioFormatWriter& writer) {
    ComPtr<IMFMediaBuffer> buffer;auto hr=sample->ConvertToContiguousBuffer(&buffer);
    if(FAILED(hr))return hrFailure("Reference audio buffer failed",hr);
    BYTE* data=nullptr;DWORD length=0;hr=buffer->Lock(&data,nullptr,&length);
    if(FAILED(hr))return hrFailure("Reference audio lock failed",hr);
    if(length>8*1024*1024) { buffer->Unlock();return failure("Reference audio sample exceeds 8 MiB limit."); }
    const int count=(int)(length/(channels*2));juce::AudioBuffer<float> audio((int)channels,count);
    const auto* pcm=reinterpret_cast<const short*>(data);
    for(int ch=0;ch<(int)channels;++ch)for(int i=0;i<count;++i)audio.setSample(ch,i,pcm[i*channels+ch]/32768.0f);
    buffer->Unlock();
    const int omitted=(int)std::min<juce::int64>(count,skip);const int remaining=count-omitted;
    if(remaining && !writer.writeFromAudioSampleBuffer(audio,omitted,remaining))return failure("Reference audio write failed (disk full?).");
    cursor+=remaining;return {true,{}};
}
MovieResult copyDecodedAudio(MediaReader& reader,UINT32 channels,juce::AudioFormatWriter& writer,const std::function<bool()>& cancelled) {
    const auto deadline=juce::Time::getMillisecondCounterHiRes()+120000;juce::int64 cursor=0;
    juce::AudioBuffer<float> silence((int)channels,4096);silence.clear();
    while(juce::Time::getMillisecondCounterHiRes()<deadline) {
        if(cancelled && cancelled())return failure("Movie audio extraction cancelled.");
        DWORD flags=0;LONGLONG stamp=0;ComPtr<IMFSample> sample;
        auto hr=reader.read(MF_SOURCE_READER_FIRST_AUDIO_STREAM,&flags,&stamp,sample);
        if(FAILED(hr))return hrFailure("Reference audio decode failed",hr);
        if(flags & MF_SOURCE_READERF_ENDOFSTREAM)return {true,{}};
        if(!sample)continue;
        const auto target=(juce::int64)std::llround(double(stamp)*writer.getSampleRate()/1e7);
        while(cursor<target) {
            const int count=(int)std::min<juce::int64>(4096,target-cursor);
            if(!writer.writeFromAudioSampleBuffer(silence,0,count))return failure("Reference audio gap write failed.");cursor+=count;
        }
        auto result=writePcmSample(sample.Get(),channels,std::max<juce::int64>(0,cursor-target),cursor,writer);if(!result.success)return result;
    }
    return failure("Reference audio decode exceeded 120 seconds.");
}
MovieResult decodeAudio(const MovieReference& movie,const juce::File& destination,const std::function<bool()>& cancelled) {
    Runtime runtime;MediaReader reader;
    auto hr=readerFor(movie.path,reader,false);if(FAILED(hr))return hrFailure("Cannot read reference audio",hr);
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE);reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM,TRUE);
    hr=selectType(reader.Get(),MF_SOURCE_READER_FIRST_AUDIO_STREAM,MFMediaType_Audio,MFAudioFormat_PCM);
    if(FAILED(hr))return hrFailure("AAC decoder unavailable",hr);
    ComPtr<IMFMediaType> type;hr=reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,&type);
    if(FAILED(hr))return hrFailure("Cannot read reference PCM format",hr);
    UINT32 rate=0,channels=0,bits=0;
    type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,&rate);type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS,&channels);type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,&bits);
    if(!rate || channels<1 || channels>2 || bits!=16)return failure("Reference audio must decode to mono/stereo 16-bit PCM.");
    juce::WavAudioFormat wav;auto stream=destination.createOutputStream();if(!stream)return failure("Cannot create reference WAV.");
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.release(),rate,channels,16,{},0));
    if(!writer)return failure("Cannot write reference WAV.");
    auto result=copyDecodedAudio(reader,channels,*writer,cancelled);
    if(result.success && !writer->flush())return failure("Reference WAV final write failed (disk full?).");return result;
}
MovieResult prepareVideoCopy(const MovieReference& movie,MediaReader& video,IMFSinkWriter* sink,DWORD& index) {
    auto hr=readerFor(movie.path,video,false); if (FAILED(hr)) return hrFailure("Cannot read movie for export",hr);
    video->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE); video->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM,TRUE);
    ComPtr<IMFMediaType> type; hr=video->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,&type);
    if (FAILED(hr)) return hrFailure("Cannot read original video format",hr);
    hr=video->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,type.Get());
    if(FAILED(hr))return hrFailure("Cannot select original video format",hr);
    hr=sink->AddStream(type.Get(),&index);if(FAILED(hr))return hrFailure("Cannot retain original H.264 video",hr);
    hr=sink->SetInputMediaType(index,type.Get(),nullptr);
    return FAILED(hr)?hrFailure("Cannot copy video stream",hr):MovieResult{true,{}};
}
MovieResult prepareSoundtrack(const juce::File& wav,MediaReader& audio,IMFSinkWriter* sink,DWORD& index) {
    auto hr=readerFor(wav.getFullPathName().toStdString(),audio,false);if(FAILED(hr))return hrFailure("Cannot read soundtrack",hr);
    ComPtr<IMFMediaType> aac; MFCreateMediaType(&aac);
    aac->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio); aac->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
    aac->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2); aac->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,48000);
    aac->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16); aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,24000);
    hr=sink->AddStream(aac.Get(),&index);if(FAILED(hr))return hrFailure("AAC encoder unavailable",hr);
    ComPtr<IMFMediaType> pcm;hr=audio->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,&pcm);
    if(FAILED(hr))return hrFailure("Cannot read soundtrack PCM format",hr);
    hr=sink->SetInputMediaType(index,pcm.Get(),nullptr);
    return FAILED(hr)?hrFailure("Cannot encode soundtrack PCM",hr):MovieResult{true,{}};
}
struct PendingSample {
    MediaReader& reader; DWORD source,target; ComPtr<IMFSample> sample; LONGLONG stamp{}; bool ended{};
    HRESULT read() {
        if(ended || sample)return S_OK;DWORD flags=0;
        const auto hr=reader.read(source,&flags,&stamp,sample);ended=(flags & MF_SOURCE_READERF_ENDOFSTREAM)!=0;return hr;
    }
};
MovieResult copyInterleaved(IMFSinkWriter* sink,PendingSample& video,PendingSample& audio,const std::function<bool()>& cancelled) {
    const auto deadline=juce::Time::getMillisecondCounterHiRes()+300000;
    while(!video.ended || !audio.ended || video.sample || audio.sample) {
        if(cancelled && cancelled())return failure("Movie export cancelled.");
        if(juce::Time::getMillisecondCounterHiRes()>deadline)return failure("Movie export exceeded five minutes.");
        auto hr=video.read();if(FAILED(hr))return hrFailure("Movie export video read failed",hr);
        hr=audio.read();if(FAILED(hr))return hrFailure("Movie export audio read failed",hr);
        auto* next=video.sample?&video:&audio;
        if(video.sample && audio.sample && audio.stamp<video.stamp)next=&audio;
        if(!next->sample)continue;
        hr=sink->WriteSample(next->target,next->sample.Get());next->sample.Reset();
        if(FAILED(hr))return hrFailure("Movie export write failed (disk full?)",hr);
    }
    return {true,{}};
}
MovieResult mux(const MovieReference& movie,const juce::File& wav,const juce::File& output,const std::function<bool()>& cancelled) {
    Runtime runtime;MediaReader video,audio;ComPtr<IMFSinkWriter> sink;
    auto hr=MFCreateSinkWriterFromURL(output.getFullPathName().toWideCharPointer(),nullptr,nullptr,&sink);
    if(FAILED(hr))return hrFailure("MP4 writer unavailable",hr);
    DWORD videoIndex=0,audioIndex=0;
    auto result=prepareVideoCopy(movie,video,sink.Get(),videoIndex);if(!result.success)return result;
    result=prepareSoundtrack(wav,audio,sink.Get(),audioIndex);if(!result.success)return result;
    hr=sink->BeginWriting();if(FAILED(hr))return hrFailure("Cannot begin movie export",hr);
    PendingSample v{video,static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),videoIndex},a{audio,static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),audioIndex};
    result=copyInterleaved(sink.Get(),v,a,cancelled);if(!result.success)return result;
    hr=sink->Finalize();return FAILED(hr)?hrFailure("Movie finalization failed",hr):MovieResult{true,{}};
}
#endif
struct ScratchFile { juce::File file; ~ScratchFile(){file.deleteFile();} };
bool addReader(juce::AudioFormatReader& reader,double offset,juce::int64 pos,int count,juce::AudioBuffer<float>& source,juce::AudioBuffer<float>& out) {
    const double first=(double(pos)/48000+offset)*reader.sampleRate;
    const auto start=(juce::int64)std::floor(first);const double ratio=reader.sampleRate/48000;
    const int needed=(int)std::ceil(count*ratio)+2;if(needed>source.getNumSamples())return false;
    source.clear();if(!reader.read(&source,0,needed,start,true,true))return false;
    for(int ch=0;ch<2;++ch)for(int i=0;i<count;++i) {
        const double index=first-double(start)+i*ratio;const int a=(int)index;const float f=(float)(index-a);
        out.addSample(ch,i,source.getSample(ch,a)*(1-f)+source.getSample(ch,a+1)*f);
    }
    return true;
}
MovieResult writeAlignedBlocks(const MovieReference& movie,juce::AudioFormatReader& song,juce::AudioFormatReader* reference,juce::AudioFormatWriter& writer,const std::function<bool()>& cancelled) {
    constexpr int block=4096;const auto total=(juce::int64)std::llround(movie.durationSeconds*48000);
    juce::AudioBuffer<float> out(2,block),source(2,block*8+16);
    const auto deadline=juce::Time::getMillisecondCounterHiRes()+120000;
    for(juce::int64 pos=0;pos<total;pos+=block) {
        if(cancelled && cancelled())return failure("Soundtrack export cancelled.");
        if(juce::Time::getMillisecondCounterHiRes()>deadline)return failure("Soundtrack alignment exceeded two minutes.");
        const int count=(int)std::min<juce::int64>(block,total-pos);out.clear();
        if(!addReader(song,movie.offsetSeconds,pos,count,source,out))return failure("Soundtrack read failed or sample rate exceeds supported bounds.");
        if(reference && !addReader(*reference,0,pos,count,source,out))return failure("Reference read failed or sample rate exceeds supported bounds.");
        for(int ch=0;ch<2;++ch)for(int i=0;i<count;++i)out.setSample(ch,i,juce::jlimit(-1.0f,1.0f,out.getSample(ch,i)));
        if(!writer.writeFromAudioSampleBuffer(out,0,count))return failure("Soundtrack write failed (disk full?).");
    }
    return {true,{}};
}
MovieResult alignedWav(const MovieReference& movie,const juce::File& input,const juce::File& original,const juce::File& output,const std::function<bool()>& cancelled) {
    juce::AudioFormatManager formats;MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> song(formats.createReaderFor(input));
    if(!song)return failure("Cannot decode rendered soundtrack WAV.");
    std::unique_ptr<juce::AudioFormatReader> reference(original.existsAsFile()?formats.createReaderFor(original):nullptr);
    if(original.existsAsFile() && !reference)return failure("Cannot decode reference soundtrack WAV.");
    auto stream=std::make_unique<juce::FileOutputStream>(output);
    if(!stream->openedOk())return failure("Cannot create soundtrack WAV: "+stream->getStatus().getErrorMessage().toStdString());
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.release(),48000,2,24,{},0));
    if(!writer)return failure("Cannot write soundtrack WAV.");
    auto result=writeAlignedBlocks(movie,*song,reference.get(),*writer,cancelled);
    if(result.success && !writer->flush())return failure("Soundtrack WAV final write failed (disk full?).");return result;
}
MovieResult commitOutput(const MovieReference& movie,const juce::File& staged,const juce::File& destination,const std::function<bool()>& cancelled) {
    if (cancelled && cancelled()) return failure("Movie operation cancelled.");
    if (!MovieService::sourceMatches(movie)) return failure("Source movie changed during export; destination preserved.");
#if JUCE_WINDOWS
    // Staging is on the destination volume: replace by rename, never delete first.
    const bool moved=MoveFileExW(staged.getFullPathName().toWideCharPointer(),destination.getFullPathName().toWideCharPointer(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
    const auto commitError = moved ? 0UL : GetLastError();
#else
    const bool moved=staged.replaceFileIn(destination);
    const auto commitError = 0UL;
#endif
    if (!moved) return failure("Cannot replace movie worker output; previous destination preserved (Windows error " + std::to_string(commitError) + ").");
    return {true,{}};
}
}
MovieResult MovieService::extractAudio(const MovieReference& movie,const std::string& destination,const std::function<bool()>& cancelled) {
    try {
#if JUCE_WINDOWS
        SourceLease lease(movie.path); if (!lease.valid()) return failure("Movie is missing or in use for writing.");
#endif
        if (!sourceMatches(movie)) return failure("Movie is missing or changed.");
        if (!movie.hasAudio) return failure("Movie has no reference audio.");
        const juce::File target{juce::String(destination)};
        if (target==juce::File(juce::String(movie.path))) return failure("Cannot overwrite source movie.");
        ScratchFile staged{target.getSiblingFile("."+juce::Uuid().toString()+".wav")};
#if JUCE_WINDOWS
        const auto result=decodeAudio(movie,staged.file,cancelled);
        return result.success?commitOutput(movie,staged.file,target,cancelled):result;
#else
        return failure("Movie support requires Windows.");
#endif
    } catch(const std::exception& e) { return failure(e.what()); }
}
MovieResult MovieService::exportSoundtrack(const MovieReference& movie,const std::string& renderedWav,const std::string& destination,bool mixOriginal,bool movieOutput,const std::function<bool()>& cancelled) {
    try {
#if JUCE_WINDOWS
        SourceLease lease(movie.path); if (!lease.valid()) return failure("Movie is missing or in use for writing.");
#endif
        if (!sourceMatches(movie)) return failure("Movie is missing or changed.");
        if (!std::isfinite(movie.offsetSeconds) || !(movie.durationSeconds>0) || movie.durationSeconds>21600) return failure("Invalid movie timing.");
        const juce::File target{juce::String(destination)},song{juce::String(renderedWav)};
        if (target==juce::File(juce::String(movie.path)) || target==song) return failure("Choose an output different from the source files.");
        // Full UUIDs protect ordinary directories too; compact names avoid wasting
        // Windows path space inside the parent's independently owned job folder.
        const auto prefix="."+juce::Uuid().toString();
        ScratchFile audio{target.getSiblingFile(prefix+".wav")}, original{target.getSiblingFile(prefix+"-r.wav")}, movieFile{target.getSiblingFile(prefix+".mp4")};
        if (mixOriginal && movie.hasAudio) {
            auto result=extractAudio(movie,original.file.getFullPathName().toStdString(),cancelled); if (!result.success) return result;
        }
        auto result=alignedWav(movie,song,original.file,audio.file,cancelled); if (!result.success) return result;
        if (!movieOutput) return commitOutput(movie,audio.file,target,cancelled);
#if JUCE_WINDOWS
        result=mux(movie,audio.file,movieFile.file,cancelled); if (!result.success) return result;
        return commitOutput(movie,movieFile.file,target,cancelled);
#else
        return failure("Movie support requires Windows.");
#endif
    } catch(const std::exception& e) { return failure(e.what()); }
}
}

