/* F77 parent-side codec isolation. A codec can stall only its owned child;
   deadlines and cancellation kill its entire job before staged files are removed. */
#include "MovieService.h"
#include "MovieIpc.h"
#include "MovieWorkerClient.h"
#include "MovieDelivery.h"
#include <cmath>
#include <juce_cryptography/juce_cryptography.h>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace MusiqueBox {
namespace {
bool localMoviePath(const std::string& path) {
#if JUCE_WINDOWS
    const juce::String value(path);
    if(value.length()<3 || value[1]!=':' || (value[2]!='\\' && value[2]!='/'))return false;
    const auto type=GetDriveTypeW(value.substring(0,3).toWideCharPointer());
    return type!=DRIVE_REMOTE && type!=DRIVE_UNKNOWN && type!=DRIVE_NO_ROOT_DIR;
#else
    juce::ignoreUnused(path);return false;
#endif
}
juce::var encodeMovie(const MovieReference& m) {
    juce::DynamicObject::Ptr o=new juce::DynamicObject(); o->setProperty("path",juce::String(m.path)); o->setProperty("identity",juce::String(m.identity));
    o->setProperty("duration",m.durationSeconds); o->setProperty("offset",m.offsetSeconds); o->setProperty("fps",m.frameRate);
    o->setProperty("width",m.width); o->setProperty("height",m.height); o->setProperty("audio",m.hasAudio); return juce::var(o.get());
}
void decodeMovie(const juce::var& v,MovieReference& m) {
    m.path=v["path"].toString().toStdString(); m.identity=v["identity"].toString().toStdString();
    m.durationSeconds=(double)v["duration"]; m.offsetSeconds=(double)v["offset"]; m.frameRate=(double)v["fps"];
    m.width=(int)v["width"]; m.height=(int)v["height"]; m.hasAudio=(bool)v["audio"];
}
juce::var requestFor(const char* operation,const MovieReference& movie={}) {
    juce::DynamicObject::Ptr o=new juce::DynamicObject(); o->setProperty("op",operation); o->setProperty("movie",encodeMovie(movie)); return juce::var(o.get());
}
using MovieDetail::MovieChild;
}
struct MovieDecoder::Impl { MovieChild child; MovieReference movie; bool failed{false}; };
MovieDecoder::MovieDecoder():impl(std::make_unique<Impl>()) {}
MovieDecoder::~MovieDecoder()=default;
MovieResult MovieDecoder::open(const MovieReference& movie) {
    impl->failed=true;
#if JUCE_WINDOWS
    impl->child.stop();
#endif
    if(!localMoviePath(movie.path))return {false,"Movie references require a local drive, not a network path."};
    juce::var reply;auto result=impl->child.call(requestFor("open",movie),reply,30000);
    impl->movie=movie;impl->failed=!result.success;return result;
}
MovieResult MovieDecoder::frameAt(double seconds,MovieFrame& frame) {
    if(impl->failed)return {false,"Movie decoder stopped after a codec failure; reopen the movie to retry."};
#if JUCE_WINDOWS
    DWORD exitCode=STILL_ACTIVE;
    if(impl->child.process && GetExitCodeProcess(impl->child.process,&exitCode) && exitCode==0) {
        const auto movie=impl->movie;auto reopened=open(movie);if(!reopened.success)return reopened;
    }
#endif
    auto request=requestFor("frame");request.getDynamicObject()->setProperty("seconds",seconds);juce::var reply;
    auto result=impl->child.call(request,reply,5000);
#if JUCE_WINDOWS
    if(!result.success && impl->child.lastExitCode==0) {
        const auto movie=impl->movie;auto reopened=open(movie);if(!reopened.success)return reopened;
        result=impl->child.call(request,reply,5000);
    }
#endif
    if(!result.success){impl->failed=true;return result;}
#if JUCE_WINDOWS
    const auto& ipc=*impl->child.ipc;frame={};if(!ipc.width || !ipc.height)return result;
    if(ipc.width<0 || ipc.width>960 || ipc.height<0 || ipc.height>540 || !std::isfinite(ipc.timestamp) || !std::isfinite(ipc.duration) || ipc.duration<0)return {false,"Invalid movie worker frame."};
    frame.image=juce::Image(juce::Image::RGB,ipc.width,ipc.height,false); frame.timestampSeconds=ipc.timestamp;frame.durationSeconds=ipc.duration;
    juce::Image::BitmapData bitmap(frame.image,juce::Image::BitmapData::writeOnly);
    for(int y=0;y<ipc.height;++y)for(int x=0;x<ipc.width;++x) { auto* p=ipc.pixels+(y*ipc.width+x)*4;reinterpret_cast<juce::PixelRGB*>(bitmap.getPixelPointer(x,y))->setARGB(255,p[0],p[1],p[2]); }
#endif
    return result;
}
MovieResult MovieService::probe(const std::string& path,MovieReference& movie) {
    if(!localMoviePath(path))return {false,"Movie references require a local drive, not a network path."};
    MovieChild child;auto request=requestFor("probe");request.getDynamicObject()->setProperty("path",juce::String(path));juce::var reply;
    auto result=child.call(request,reply,30000);if(result.success)decodeMovie(reply["movie"],movie);return result;
}
bool MovieService::sourceMatches(const MovieReference& movie) { if(!localMoviePath(movie.path))return false;MovieChild child;juce::var reply;return child.call(requestFor("matches",movie),reply,30000).success; }
double MovieService::movieTime(double transportSeconds,double offsetSeconds) { return transportSeconds-offsetSeconds; }
namespace MovieDetail {
MovieResult deliver(const MovieReference& movie,juce::var request,const std::string& destination,const std::function<bool()>& cancelled,const juce::File& workerExecutable,int timeoutMs) {
    if(!localMoviePath(movie.path) || !localMoviePath(destination))return {false,"Movie source and output must use local drives; network paths are not supported."};
#if JUCE_WINDOWS
    struct Lease { HANDLE h;~Lease(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);} } lease{CreateFileW(juce::String(movie.path).toWideCharPointer(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    if(lease.h==INVALID_HANDLE_VALUE)return {false,"Movie is missing or open for writing."};
#endif
    juce::File target{juce::String(destination)};
    if(target==juce::File(juce::String(movie.path)))return {false,"Cannot overwrite source movie."};
    struct Staged { juce::File directory,file;~Staged(){directory.deleteRecursively();} };
    const auto directory=target.getSiblingFile(".tocco-movie-job-"+juce::Uuid().toString());
    if(!directory.createDirectory())return {false,"Cannot create staged movie output directory."};
    Staged staged{directory,directory.getChildFile("output"+target.getFileExtension())};
    request.getDynamicObject()->setProperty("destination",staged.file.getFullPathName());juce::var reply;
    MovieChild child(workerExecutable);auto result=child.call(request,reply,timeoutMs,cancelled);if(!result.success)return result;
#if JUCE_WINDOWS
    child.stop();
#endif
    if(cancelled && cancelled())return {false,"Movie operation cancelled; destination preserved."};
    if(!MovieService::sourceMatches(movie))return {false,"Source movie changed; destination preserved."};
    if(cancelled && cancelled())return {false,"Movie operation cancelled; destination preserved."};
#if JUCE_WINDOWS
    // Rename the completed sibling in one step, as project saves do. ReplaceFile's
    // metadata merge can fail with 1175 even for a writable owned destination.
    const bool committed=MoveFileExW(staged.file.getFullPathName().toWideCharPointer(),target.getFullPathName().toWideCharPointer(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
    const auto commitError = committed ? 0UL : GetLastError();
#else
    const bool committed=false;
    const auto commitError = 0UL;
#endif
    return committed?MovieResult{true,{}}:MovieResult{false,"Cannot replace output; previous destination preserved (Windows error " + std::to_string(commitError) + ")."};
}
}
MovieResult MovieService::extractAudio(const MovieReference& movie,const std::string& destination,const std::function<bool()>& cancelled) { return MovieDetail::deliver(movie,requestFor("extract",movie),destination,cancelled); }
MovieResult MovieService::exportSoundtrack(const MovieReference& movie,const std::string& wav,const std::string& destination,bool mix,bool output,const std::function<bool()>& cancelled) {
    if(!juce::File(juce::String(destination)).hasFileExtension(output?"mp4":"wav"))return {false,output?"Choose an .mp4 movie output.":"Choose a .wav soundtrack output."};
    if(juce::File(juce::String(wav))==juce::File(juce::String(destination)))return {false,"Cannot overwrite rendered soundtrack."};
    auto request=requestFor("export",movie);auto* o=request.getDynamicObject();o->setProperty("wav",juce::String(wav));o->setProperty("mix",mix);o->setProperty("movieOutput",output);
    return MovieDetail::deliver(movie,request,destination,cancelled);
}
}
