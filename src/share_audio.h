#pragma once
#include "app_audio_devices.h"
#include "app_audio_stream.h"

#include "call_playback.h"

namespace callSharing {
enum class Phase { Off, Starting, Live, Failed };
struct State {
    uint64_t call=0,ticket=0;
    Phase phase=Phase::Off;
    bool ending=false,micSignal=false,desktopSignal=false;
    unsigned failures=0;
    ULONGLONG retryAt=0;
    winrt::handle cancel;
    std::thread worker;
    std::wstring micName;
} state;

void closeStream(){
    ++state.ticket;
    if(state.cancel)SetEvent(state.cancel.get());
    if(state.worker.joinable())state.worker.join();
    state.cancel.close();
    state.phase=Phase::Off;
    state.micName.clear();
    state.micSignal=false;
    state.desktopSignal=false;
}

void stop(){
    callPlayback::stop();
    state.ending=false;
    state.failures=0;
    state.retryAt=0;
    closeStream();
}

void failed(std::wstring const& error){
    closeStream();
    state.phase=Phase::Failed;
    // The hands-free endpoint may still be opening after the PC route is confirmed.
    state.retryAt=++state.failures<=2?GetTickCount64()+2000*state.failures:0;
    status(L"PC call audio unavailable. "+error);
}

void startStream(){
    state.cancel.attach(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if(!state.cancel){failed(L"Windows could not create the audio stream.");return;}
    state.phase=Phase::Starting;
    auto cancel=state.cancel.get();auto ticket=++state.ticket;
    auto phone=connectedName;auto transport=preferredDevice;
    try{
        state.worker=std::thread([cancel,ticket,phone,transport]{
            std::wstring error;
            try{
                init_apartment(apartment_type::multi_threaded);
                auto output=appAudio::phoneRenderId(transport,phone);
                appAudio::Stream{}.run(output,cancel,[ticket](std::wstring mic){
                    ui([ticket,mic=std::move(mic)]{
                        if(ticket!=state.ticket)return;
                        state.phase=Phase::Live;state.micName=mic;
                        log(L"PC microphone and app sound connected to the iPhone call output.");
                        updateControls();
                    });
                },[ticket](bool desktop,bool mic){
                    ui([ticket,desktop,mic]{
                        if(ticket!=state.ticket||state.phase!=Phase::Live)return;
                        state.micSignal=mic;state.desktopSignal=desktop;
                        updateControls();
                    });
                },[ticket](std::wstring warning){
                    ui([ticket,warning=std::move(warning)]{
                        if(ticket==state.ticket)status(warning);
                    });
                });
            }catch(hresult_error const& e){
                error=e.code()==E_ACCESSDENIED?L"Allow Phone to use the microphone in Windows Settings > Privacy & security > Microphone.":errorText(e);
            }catch(std::exception const& e){error=to_hstring(e.what()).c_str();}
            ui([ticket,error=std::move(error)]{
                if(ticket!=state.ticket)return;
                failed(error.empty()?L"The iPhone call output closed.":error);
                updateControls();
            });
        });
    }catch(std::exception const&){failed(L"Windows could not start the audio worker.");}
}

void refreshReadout(bool local){
    if(!callInputTitle||!callInputText)return;
    std::wstring title=L"Phone line";
    std::wstring detail=activeLine?connectedName:L"No phone connected";
    if(local){
        title=state.micName.empty()?L"PC microphone":state.micName;
        if(callAudio.muted.value_or(true)||callAudio.pending==MuteCall)detail=L"Microphone and PC sound paused";
        else if(state.phase==Phase::Failed)detail=state.retryAt?L"Reconnecting PC audio\u2026":L"PC audio unavailable";
        else if(state.phase==Phase::Live){
            detail=state.micSignal?L"Voice detected":L"Waiting for voice";
            detail+=state.desktopSignal?L"  \u00b7  PC sound detected":L"  \u00b7  Waiting for PC sound";
        }else detail=L"Connecting PC audio\u2026";
    }
    setTextIfChanged(callInputTitle,title);
    setTextIfChanged(callInputText,detail);
}
}

void updatePcAudio(bool talking){
    using namespace callSharing;
    if(state.call!=callAudio.generation){stop();state.call=callAudio.generation;}
    bool active=talking&&callAudio.call;
    bool local=active&&callAudio.route==PhoneCallAudioDevice::LocalDevice;
    bool available=active&&callAudio.muted.has_value()&&!*callAudio.muted;
    bool mutingOrLeaving=callAudio.pending==MuteCall||(callAudio.pending==Audio&&local);
    if(!busy)state.ending=false;
    if(!local||!available||mutingOrLeaving||state.ending){
        if(state.phase!=Phase::Off){
            closeStream();state.failures=0;state.retryAt=0;
        }
    }else if(state.phase==Phase::Off){
        startStream();
    }else if(state.phase==Phase::Failed&&state.retryAt&&GetTickCount64()>=state.retryAt){
        state.retryAt=0;startStream();
    }
    callPlayback::update(local && !state.ending && callAudio.pending!=Audio);
    refreshReadout(local);
    auto button=GetDlgItem(window,RetryCallAudio);if(!button)return;
    const bool retry=currentPage==CallsTab&&state.phase==Phase::Failed;
    if(((GetWindowLongPtrW(button,GWL_STYLE)&WS_VISIBLE)!=0)!=retry)ShowWindow(button,retry?SW_SHOW:SW_HIDE);
    enableControl(RetryCallAudio,retry&&!busy&&!callAudio.pending);
}

void retryPcAudio(){
    using namespace callSharing;
    if(state.phase!=Phase::Failed||busy||!IsWindowEnabled(GetDlgItem(window,RetryCallAudio)))return;
    state.failures=0;state.retryAt=0;state.phase=Phase::Off;
    updateControls();
}
