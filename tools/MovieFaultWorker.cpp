/* Qualification-only stalled codec child. Never install or distribute. */
#include <state/MovieIpc.h>
#include <juce_core/juce_core.h>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
int main(int argc,char** argv) {
#if JUCE_WINDOWS
    if(argc!=2)return 2;const juce::String name(argv[1]);
    auto mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name.toWideCharPointer());
    auto request=OpenEventW(SYNCHRONIZE,FALSE,(name+"-request").toWideCharPointer());
    auto response=OpenEventW(EVENT_MODIFY_STATE,FALSE,(name+"-response").toWideCharPointer());
    if(!mapping || !request || !response)return 3;
    auto* ipc=static_cast<MusiqueBox::MovieIpc*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(MusiqueBox::MovieIpc)));
    if(!ipc || WaitForSingleObject(request,5000)!=WAIT_OBJECT_0)return 4;
    const auto value=juce::JSON::parse(juce::String::fromUTF8(ipc->request));
    if(value["op"].toString()=="stall_export") juce::File(value["destination"].toString()).replaceWithText("partial stalled output");
    if(value["op"].toString()=="export") {
        juce::File(value["destination"].toString()).replaceWithText("partial simulated disk-full output");
        strcpy_s(ipc->response,"{\"success\":false,\"error\":\"Simulated disk full during worker write\"}");SetEvent(response);
    }
    if(juce::String::fromUTF8(ipc->request).contains("malformed")) { strcpy_s(ipc->response,"{broken");SetEvent(response); }
    Sleep(60000); return 0;
#else
    return 2;
#endif
}
