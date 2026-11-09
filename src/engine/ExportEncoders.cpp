/*
 * ExportEncoders.cpp -- F72 stage 2 (review finding 3): is the MP3 / AAC encoder really here?
 *
 * The format table (ExportFormats.h) lists what Tocco CAN write. MP3 and AAC are written by
 * Windows Media Foundation, which "N" editions of Windows lack until the Media Feature Pack is
 * installed. So the table's compressed rows are only offered after asking Windows whether an
 * encoder producing that format is registered on THIS computer -- never assumed.
 */
#include "engine/ExportFormats.h"
#include "engine/WmfMp3Encoder.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#endif

namespace MusiqueBox {

namespace {
#if defined(_WIN32)
/** True when Windows has at least one audio encoder whose output is `subtype`. */
bool windowsHasAudioEncoder(const GUID& subtype) {
    MFT_REGISTER_TYPE_INFO output{MFMediaType_Audio, subtype};
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    const HRESULT hr = MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_ALL, nullptr, &output, &found, &count);
    for (UINT32 i = 0; i < count; ++i) found[i]->Release();
    CoTaskMemFree(found);
    return SUCCEEDED(hr) && count > 0;
}
#endif
} // namespace

bool exportEncoderAvailable(const std::string& id) {
    const auto* format = findExportFormat(id);
    if (format == nullptr) return false;
    if (!format->compressed) return true; // Tocco writes WAV and AIFF itself
#if defined(_WIN32)
    // Asked once per run: whether an encoder is installed does not change while Tocco is open.
    static const bool mp3 = windowsHasAudioEncoder(MFAudioFormat_MP3);
    static const bool aac = windowsHasAudioEncoder(MFAudioFormat_AAC);
    return format->id == "mp3" ? mp3 : aac;
#else
    return false;
#endif
}

std::string missingEncoderSentence(const std::string& id) {
    return "This computer has no Windows " + std::string(canonicalExportFormatId(id) == "mp3" ? "MP3" : "AAC")
        + " encoder (Windows \"N\" editions need the Media Feature Pack), so Tocco cannot write "
        + canonicalExportFormatId(id) + " here. WAV and AIFF always work.";
}

} // namespace MusiqueBox

namespace MusiqueBox {
/** N18: see WmfMp3Encoder.h. Measured against several amounts; the smallest that keeps the whole tail. */
int wmfMp3FlushSamples() { return 1152; }   // measured: 1152 left 288 samples short; 1728, 2304, 3456 overshoot by 90+ ms
}
