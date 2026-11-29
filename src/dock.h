#pragma once
#include <windows.h>
#include <shellapi.h>
#include <algorithm>

namespace blueDock {
enum class Launch : WPARAM { Standalone, Dock, Phone };
constexpr UINT_PTR attachTimer=6;
constexpr UINT selectDockTab=WM_APP+1;
constexpr WPARAM blueDialTab=3;

inline Launch launchReason(){
    int count=0;
    auto arguments=CommandLineToArgvW(GetCommandLineW(),&count);
    Launch reason=Launch::Standalone;
    if(arguments&&count>1){
        if(_wcsicmp(arguments[1],L"--messenger-dock")==0)reason=Launch::Dock;
        else if(_wcsicmp(arguments[1],L"--phone-call")==0)reason=Launch::Phone;
    }
    if(arguments)LocalFree(arguments);
    return reason;
}

inline HWND dockOwner(HWND client){
    auto owner=GetWindow(client,GW_OWNER);
    if(!owner)return nullptr;
    DWORD pid=0;GetWindowThreadProcessId(owner,&pid);
    auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return nullptr;
    wchar_t path[32768];DWORD length=static_cast<DWORD>(std::size(path));
    bool found=QueryFullProcessImageNameW(process,0,path,&length)!=FALSE;
    CloseHandle(process);
    if(!found)return nullptr;
    auto slash=wcsrchr(path,L'\\');
    return slash&&_wcsicmp(slash+1,L"MessengerDock.exe")==0?owner:nullptr;
}

// The host discovers this ordinary (initially hidden) top-level HWND and owns
// visibility from attachment until detach. A failed cold launch stays reachable.
inline ULONGLONG attachDeadline=0;
inline void startHidden(HWND hwnd){
    attachDeadline=GetTickCount64()+40000;
    if(!SetTimer(hwnd,attachTimer,500,nullptr)){
        attachDeadline=0;ShowWindow(hwnd,SW_SHOWNOACTIVATE);
    }
}
inline void finishWaiting(HWND hwnd){
    if(attachDeadline){KillTimer(hwnd,attachTimer);attachDeadline=0;}
}
inline void checkAttachment(HWND hwnd){
    if(!attachDeadline)return;
    if(dockOwner(hwnd)||IsWindowVisible(hwnd))finishWaiting(hwnd);
    else if(GetTickCount64()>=attachDeadline){
        finishWaiting(hwnd);ShowWindow(hwnd,SW_SHOWNOACTIVATE);
    }
}
inline void activate(HWND hwnd,Launch reason){
    if(reason==Launch::Dock)return;
    if(auto owner=dockOwner(hwnd)){
        finishWaiting(hwnd);
        if(reason==Launch::Standalone){
            DWORD pid=0;GetWindowThreadProcessId(owner,&pid);AllowSetForegroundWindow(pid);
            PostMessageW(owner,selectDockTab,blueDialTab,0);
        }
        return;
    }
    if(reason==Launch::Phone&&attachDeadline)return;
    finishWaiting(hwnd);
    ShowWindow(hwnd,IsIconic(hwnd)?SW_RESTORE:SW_SHOW);SetForegroundWindow(hwnd);
}
}
