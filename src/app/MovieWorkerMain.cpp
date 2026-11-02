/* F77 isolated codec host. Only fixed-size local named objects are accepted;
   the parent owns this process in a kill-on-close Windows job. */
#include <state/MovieService.h>
#include <state/MovieIpc.h>
#include <juce_core/juce_core.h>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
using namespace MusiqueBox;
namespace {
juce::var movieJson(const MovieReference& m) {
    juce::DynamicObject::Ptr o=new juce::DynamicObject(); o->setProperty("path",juce::String(m.path)); o->setProperty("identity",juce::String(m.identity));
    o->setProperty("duration",m.durationSeconds); o->setProperty("offset",m.offsetSeconds);
    o->setProperty("fps",m.frameRate); o->setProperty("width",m.width); o->setProperty("height",m.height); o->setProperty("audio",m.hasAudio); return juce::var(o.get());
}
MovieReference readMovie(const juce::var& v) {
    MovieReference m; m.path=v["path"].toString().toStdString(); m.identity=v["identity"].toString().toStdString();
    m.durationSeconds=(double)v["duration"]; m.offsetSeconds=(double)v["offset"]; m.frameRate=(double)v["fps"];
    m.width=(int)v["width"]; m.height=(int)v["height"]; m.hasAudio=(bool)v["audio"]; return m;
}
MovieResult presentFrame(const juce::var& request,MovieDecoder& decoder,MovieIpc& ipc) {
        MovieFrame frame; auto result=decoder.frameAt((double)request["seconds"],frame); ipc.width=ipc.height=0;
        if (result.success && frame.image.isValid()) {
            const double scale=std::min(1.0,std::min(960.0/frame.image.getWidth(),540.0/frame.image.getHeight()));
            auto image=frame.image.rescaled(std::max(1,(int)(frame.image.getWidth()*scale)),std::max(1,(int)(frame.image.getHeight()*scale)));
            ipc.width=image.getWidth(); ipc.height=image.getHeight(); ipc.timestamp=frame.timestampSeconds; ipc.duration=frame.durationSeconds;
            juce::Image::BitmapData bitmap(image,juce::Image::BitmapData::readOnly);
            for(int y=0;y<ipc.height;++y) for(int x=0;x<ipc.width;++x) {
                auto c=bitmap.getPixelColour(x,y); auto* p=ipc.pixels+(y*ipc.width+x)*4; p[0]=c.getRed();p[1]=c.getGreen();p[2]=c.getBlue();p[3]=255;
            }
        }
    return result;
}
juce::var dispatch(const juce::var& request, MovieDecoder& decoder,MovieIpc& ipc) {
    const auto op=request["op"].toString(); auto m=readMovie(request["movie"]);
    MovieResult result; juce::var metadata;
    if (op=="probe") { result=MovieService::probe(request["path"].toString().toStdString(),m); metadata=movieJson(m); }
    else if (op=="open") result=decoder.open(m);
    else if (op=="matches") result={MovieService::sourceMatches(m),"Movie is missing or changed."};
    else if (op=="extract") result=MovieService::extractAudio(m,request["destination"].toString().toStdString());
    else if (op=="export") result=MovieService::exportSoundtrack(m,request["wav"].toString().toStdString(),request["destination"].toString().toStdString(),(bool)request["mix"],(bool)request["movieOutput"]);
    else if (op=="frame") result=presentFrame(request,decoder,ipc); else result={false,"Unknown movie worker operation."};
    juce::DynamicObject::Ptr response=new juce::DynamicObject(); response->setProperty("success",result.success); response->setProperty("error",juce::String(result.error)); response->setProperty("movie",metadata); return juce::var(response.get());
}
}
int main(int argc,char** argv) {
#if JUCE_WINDOWS
    if (argc!=2) return 2; const juce::String name(argv[1]);
    if (!name.startsWith("Local\\ToccoMovie-") || name.length()>100) return 2;
    HANDLE mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name.toWideCharPointer());
    HANDLE request=OpenEventW(SYNCHRONIZE|EVENT_MODIFY_STATE,FALSE,(name+"-request").toWideCharPointer());
    HANDLE response=OpenEventW(SYNCHRONIZE|EVENT_MODIFY_STATE,FALSE,(name+"-response").toWideCharPointer());
    if (!mapping || !request || !response) return 3;
    auto* ipc=static_cast<MovieIpc*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(MovieIpc))); if(!ipc) return 4;
    MovieDecoder decoder;
    while(WaitForSingleObject(request,30000)==WAIT_OBJECT_0) {
        try {
            ipc->request[movieIpcTextSize-1]=0;
            auto reply=juce::JSON::toString(dispatch(juce::JSON::parse(juce::String::fromUTF8(ipc->request)),decoder,*ipc),true);
            if (reply.getNumBytesAsUTF8()>=movieIpcTextSize) return 5;
            memcpy(ipc->response,reply.toRawUTF8(),reply.getNumBytesAsUTF8()+1);
        } catch(const std::exception& e) {
            juce::DynamicObject::Ptr error=new juce::DynamicObject(); error->setProperty("success",false); error->setProperty("error",e.what());
            auto reply=juce::JSON::toString(juce::var(error.get()),true); memcpy(ipc->response,reply.toRawUTF8(),std::min((size_t)movieIpcTextSize-1,reply.getNumBytesAsUTF8()+1));
        }
        SetEvent(response);
    }
    UnmapViewOfFile(ipc); CloseHandle(mapping); CloseHandle(request); CloseHandle(response); return 0;
#else
    return 2;
#endif
}
