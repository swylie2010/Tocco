#pragma once
#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mfreadwrite.lib")

// {3AC822C8-4B61-4751-90D0-48C1C9C79B44}
static const GUID k_MF_SD_TITLE = { 0x3ac822c8, 0x4b61, 0x4751, { 0x90, 0xd0, 0x48, 0xc1, 0xc9, 0xc7, 0x9b, 0x44 } };
#endif

namespace MusiqueBox {

/** R37 N18: how much silence the mp3 encoder is fed before it finishes. Defined in
    ExportEncoders.cpp, measured by test_r37_third_retest.cpp, so changing it rebuilds one file. */
int wmfMp3FlushSamples();

class WmfMp3Encoder {
public:
    WmfMp3Encoder() = default;
    ~WmfMp3Encoder() { close(); }

    bool open(const juce::File& file, int sampleRate, int numChannels, int bitrateKbps, const std::string& title = "") {
        close();
#if JUCE_WINDOWS
        HRESULT hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) return false;
        mMfStarted = true;

        IMFAttributes* pAttr = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&pAttr, 2))) {
            pAttr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            if (!title.empty()) {
                pAttr->SetString(k_MF_SD_TITLE, juce::String(title).toWideCharPointer());
            }
        }

        IMFSinkWriter* writer = nullptr;
        hr = MFCreateSinkWriterFromURL(file.getFullPathName().toWideCharPointer(), NULL, pAttr, &writer);
        if (pAttr) pAttr->Release();
        if (FAILED(hr) || !writer) return false;
        mSinkWriter = writer;

        // Configure output MP3 media type
        IMFMediaType* mediaTypeOut = nullptr;
        hr = MFCreateMediaType(&mediaTypeOut);
        if (FAILED(hr)) return false;

        mediaTypeOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        mediaTypeOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_MP3);
        mediaTypeOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(numChannels));
        mediaTypeOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(sampleRate));
        mediaTypeOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, static_cast<UINT32>((bitrateKbps * 1000) / 8));

        DWORD streamIndex = 0;
        hr = mSinkWriter->AddStream(mediaTypeOut, &streamIndex);
        mediaTypeOut->Release();
        if (FAILED(hr)) return false;

        mStreamIndex = streamIndex;

        // Configure input PCM media type
        IMFMediaType* mediaTypeIn = nullptr;
        hr = MFCreateMediaType(&mediaTypeIn);
        if (FAILED(hr)) return false;

        mediaTypeIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        mediaTypeIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(numChannels));
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(sampleRate));
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, static_cast<UINT32>(numChannels * 2));
        mediaTypeIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, static_cast<UINT32>(sampleRate * numChannels * 2));

        hr = mSinkWriter->SetInputMediaType(mStreamIndex, mediaTypeIn, NULL);
        mediaTypeIn->Release();
        if (FAILED(hr)) return false;

        hr = mSinkWriter->BeginWriting();
        if (FAILED(hr)) return false;

        mSampleRate = sampleRate;
        mNumChannels = numChannels;
        mIsOpen = true;
        mSampleTimeNs = 0;
        return true;
#else
        juce::ignoreUnused(file, sampleRate, numChannels, bitrateKbps);
        return false;
#endif
    }

    bool writeBlock(const juce::AudioBuffer<float>& buffer, int numSamples) {
        if (!mIsOpen) return false;
#if JUCE_WINDOWS
        if (numSamples <= 0) return true;
        DWORD cbBuffer = static_cast<DWORD>(numSamples * mNumChannels * sizeof(int16_t));

        BYTE* pData = nullptr;
        IMFMediaBuffer* pMediaBuffer = nullptr;
        HRESULT hr = MFCreateMemoryBuffer(cbBuffer, &pMediaBuffer);
        if (FAILED(hr) || !pMediaBuffer) return false;

        hr = pMediaBuffer->Lock(&pData, NULL, NULL);
        if (FAILED(hr)) {
            pMediaBuffer->Release();
            return false;
        }

        int16_t* pPcm = reinterpret_cast<int16_t*>(pData);
        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < mNumChannels; ++ch) {
                float sample = buffer.getSample(std::min(ch, buffer.getNumChannels() - 1), i);
                sample = std::clamp(sample, -1.0f, 1.0f);
                *pPcm++ = static_cast<int16_t>(sample * 32767.0f);
            }
        }

        pMediaBuffer->Unlock();
        hr = pMediaBuffer->SetCurrentLength(cbBuffer);

        IMFSample* pSample = nullptr;
        hr = MFCreateSample(&pSample);
        if (SUCCEEDED(hr) && pSample) {
            pSample->AddBuffer(pMediaBuffer);
            pSample->SetSampleTime(mSampleTimeNs);
            LONGLONG duration = (LONGLONG)((10000000.0 * numSamples) / mSampleRate);
            pSample->SetSampleDuration(duration);

            hr = mSinkWriter->WriteSample(mStreamIndex, pSample);
            pSample->Release();
            mSampleTimeNs += duration;
        }
        pMediaBuffer->Release();
        return SUCCEEDED(hr);
#else
        juce::ignoreUnused(buffer, numSamples);
        return false;
#endif
    }

    /** Finishes the file; `flushSamples` of silence go in first (N18). Safe to call twice. */
    void close(int flushSamples = wmfMp3FlushSamples()) {
#if JUCE_WINDOWS
        if (mSinkWriter) {
            if (mIsOpen) {
                // R37 N18: Windows' mp3 encoder holds back its last frames and drops them at
                // Finalize; a Tocco export came back 33 ms short, cutting the fading tail.
                // Silence fed first pushes most of the ending through: 6.5 ms short instead
                // of 33 (measured). More silence overshoots in jumps; see wmfMp3FlushSamples.
                if (flushSamples > 0) {
                    juce::AudioBuffer<float> silence(mNumChannels, flushSamples);
                    silence.clear();
                    writeBlock(silence, flushSamples);
                }
                mSinkWriter->Finalize();
            }
            mSinkWriter->Release();
            mSinkWriter = nullptr;
        }
        if (mMfStarted) {
            MFShutdown();
            mMfStarted = false;
        }
#endif
        mIsOpen = false;
    }

    bool isOpen() const { return mIsOpen; }

private:
    bool mIsOpen{false};
    bool mMfStarted{false};
#if JUCE_WINDOWS
    IMFSinkWriter* mSinkWriter{nullptr};
    DWORD mStreamIndex{0};
    int mSampleRate{44100};
    int mNumChannels{2};
    LONGLONG mSampleTimeNs{0};
#endif
};

} // namespace MusiqueBox
