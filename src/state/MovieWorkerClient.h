#pragma once
/* F77 private bounded worker transport, shared by service and failure fixtures. */
#include "MovieService.h"
#include "MovieIpc.h"
#include <cwchar>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace MusiqueBox::MovieDetail {
class MovieChild {
public:
    explicit MovieChild(juce::File executable={}) : executableOverride(std::move(executable)) {}
    MovieChild(const MovieChild&)=delete; MovieChild& operator=(const MovieChild&)=delete;
    juce::File executableOverride;juce::String channelName;
#if JUCE_WINDOWS
    HANDLE process{},job{},mapping{},request{},response{}; MovieIpc* ipc{}; DWORD lastExitCode{STILL_ACTIVE};
    ~MovieChild() { stop(); }
    void stop() {
        if(job) { TerminateJobObject(job,1); CloseHandle(job); job=nullptr; }
        if(process) { WaitForSingleObject(process,5000);CloseHandle(process);process=nullptr; }
        if(ipc) { UnmapViewOfFile(ipc);ipc=nullptr; }
        for(auto* h:{&mapping,&request,&response}) if(*h) { CloseHandle(*h);*h=nullptr; }
    }
    MovieResult start() {
        lastExitCode=STILL_ACTIVE;
        auto exe=juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        auto helper=exe.getSiblingFile("ToccoMovieWorker.exe");
        if(!helper.existsAsFile()) helper=exe.getParentDirectory().getParentDirectory().getParentDirectory().getChildFile(exe.getParentDirectory().getFileName()).getChildFile("ToccoMovieWorker.exe");
        if(executableOverride!=juce::File()) helper=executableOverride;
        if(!helper.existsAsFile()) return {false,"Movie codec worker is missing from this installation."};
        auto ready=createChannel();if(!ready.success)return ready;
        return launch(helper);
    }
    MovieResult createChannel() {
        channelName="Local\\ToccoMovie-"+juce::Uuid().toString();const auto& name=channelName;
        mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(MovieIpc),name.toWideCharPointer());
        request=CreateEventW(nullptr,FALSE,FALSE,(name+"-request").toWideCharPointer()); response=CreateEventW(nullptr,FALSE,FALSE,(name+"-response").toWideCharPointer());
        if(!mapping || !request || !response) return {false,"Cannot create movie worker channel."};
        ipc=static_cast<MovieIpc*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(MovieIpc))); if(!ipc) return {false,"Cannot map movie worker channel."};
        return {true,{}};
    }
    MovieResult launch(const juce::File& helper) {
        const auto& name=channelName;
        job=CreateJobObjectW(nullptr,nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_PROCESS_MEMORY|JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.ProcessMemoryLimit=512ULL*1024*1024;limits.BasicLimitInformation.ActiveProcessLimit=1;
        if(!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return {false,"Cannot contain movie worker."};
        auto command="\""+helper.getFullPathName()+"\" \""+name+"\""; std::vector<wchar_t> buffer(command.toWideCharPointer(),command.toWideCharPointer()+std::wcslen(command.toWideCharPointer())+1);
        STARTUPINFOW startup{};startup.cb=sizeof(startup); PROCESS_INFORMATION info{};
        if(!CreateProcessW(helper.getFullPathName().toWideCharPointer(),buffer.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,nullptr,&startup,&info)) return {false,"Cannot start movie worker."};
        process=info.hProcess;
        if(!AssignProcessToJobObject(job,process)) { TerminateProcess(process,1);CloseHandle(info.hThread);return {false,"Cannot own movie worker."}; }
        ResumeThread(info.hThread);CloseHandle(info.hThread);return {true,{}};
    }
    MovieResult call(const juce::var& value,juce::var& reply,int timeoutMs,const std::function<bool()>& cancelled={}) {
        if(!process) { auto result=start();if(!result.success)return result; }
        auto json=juce::JSON::toString(value,true);if(json.getNumBytesAsUTF8()>=movieIpcTextSize)return {false,"Movie request exceeds 64 KiB."};
        memcpy(ipc->request,json.toRawUTF8(),json.getNumBytesAsUTF8()+1); ResetEvent(response);SetEvent(request);
        const auto deadline=juce::Time::getMillisecondCounterHiRes()+timeoutMs; HANDLE handles[]{response,process};
        for(;;) {
            if(cancelled && cancelled()) { stop();return {false,"Movie operation cancelled; destination preserved."}; }
            if(juce::Time::getMillisecondCounterHiRes()>deadline) { stop();return {false,"Movie "+value["op"].toString().toStdString()+" worker exceeded "+std::to_string(timeoutMs)+" ms deadline; destination preserved."}; }
            auto wait=WaitForMultipleObjects(2,handles,FALSE,25);
            if(wait==WAIT_OBJECT_0) break;
            if(wait!=WAIT_TIMEOUT) { GetExitCodeProcess(process,&lastExitCode);stop();return {false,"Movie codec worker stopped unexpectedly."}; }
        }
        ipc->response[movieIpcTextSize-1]=0;reply=juce::JSON::parse(juce::String::fromUTF8(ipc->response));
        if(!reply.isObject() || !reply["success"].isBool() || !reply["error"].isString())
            return {false,"Movie worker returned a malformed response: "+juce::String::fromUTF8(ipc->response).substring(0,160).replaceCharacters("\r\n\t","   ").toStdString()};
        return {(bool)reply["success"],reply["error"].toString().toStdString()};
    }
#else
    MovieResult call(const juce::var&,juce::var&,int,const std::function<bool()>& cancelled={}) { return {false,"Movie support requires Windows."}; }
#endif
};
}
