#pragma once
#include <optional>

// The audio settings belong to a call, not to a new wrapper returned by each
// GetAllActivePhoneCallsAsync poll. Keep one event source and command target per selected call.
struct CallAudioControls {
    PhoneCall call{nullptr};
    hstring id;
    uint64_t generation=0;
    std::optional<event_token> muteEvent,routeEvent;
    std::optional<bool> muted;
    PhoneCallAudioDevice route=PhoneCallAudioDevice::Unknown;
    int pending=0;
} callAudio;
uint64_t callPollRevision=0;

void readAudioProperty(int control){
    if(!callAudio.call)return;
    try{
        if(control==MuteCall)callAudio.muted=callAudio.call.IsMuted();
        else callAudio.route=callAudio.call.AudioDevice();
    }catch(hresult_error const&){
        if(control==MuteCall)callAudio.muted.reset();
        else callAudio.route=PhoneCallAudioDevice::Unknown;
    }
}
void bindCallAudio(PhoneCall const& selected){
    auto id=selected?selected.CallId():hstring{};
    if((!selected&&!callAudio.call)||(selected&&callAudio.call&&id==callAudio.id))return;
    auto generation=callAudio.generation+1;
    if(callAudio.call){
        if(callAudio.muteEvent)callAudio.call.IsMutedChanged(*callAudio.muteEvent);
        if(callAudio.routeEvent)callAudio.call.AudioDeviceChanged(*callAudio.routeEvent);
    }
    callAudio={};callAudio.generation=generation;
    if(!selected)return;
    callAudio.call=selected;callAudio.id=id;
    auto listener=[generation](int control){
        return [generation,control](auto const&,auto const&){
            ui([generation,control]{
                if(callAudio.generation!=generation||callAudio.pending==control)return;
                readAudioProperty(control);updateControls();
            });
        };
    };
    try{callAudio.muteEvent=selected.IsMutedChanged(listener(MuteCall));}catch(hresult_error const&){}
    try{callAudio.routeEvent=selected.AudioDeviceChanged(listener(Audio));}catch(hresult_error const&){}
    readAudioProperty(MuteCall);readAudioProperty(Audio);
}
void setSwitchState(int id,WPARAM state){
    auto hwnd=GetDlgItem(window,id);
    if(!hwnd||SendMessageW(hwnd,BM_GETCHECK,0,0)==static_cast<LRESULT>(state))return;
    SendMessageW(hwnd,BM_SETCHECK,state,0);
    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,hwnd,OBJID_CLIENT,CHILDID_SELF);
    InvalidateRect(hwnd,nullptr,FALSE);
}
bool updateCallSwitches(){
    PhoneCall target{nullptr};bool incoming=false,talking=false;
    for(auto const& c:calls){
        try{
            auto state=c.Status();
            incoming=incoming||state==PhoneCallStatus::Incoming;
            if(state==PhoneCallStatus::Talking&&!talking){target=c;talking=true;}
            else if(!target&&(state==PhoneCallStatus::Dialing||state==PhoneCallStatus::Incoming||state==PhoneCallStatus::Held))target=c;
        }catch(hresult_error const&){}
    }
    try{bindCallAudio(target);}catch(hresult_error const&){bindCallAudio(nullptr);}
    // A platform without event support can still read the retained object.
    if(callAudio.call&&!callAudio.pending){
        if(!callAudio.muteEvent||!callAudio.muted.has_value())readAudioProperty(MuteCall);
        if(!callAudio.routeEvent||callAudio.route==PhoneCallAudioDevice::Unknown)readAudioProperty(Audio);
    }
    setSwitchState(MuteCall,callAudio.muted.value_or(false)?BST_CHECKED:BST_UNCHECKED);
    auto route=callAudio.route;
    setSwitchState(Audio,route==PhoneCallAudioDevice::LocalDevice?BST_CHECKED:
        (callAudio.call&&route==PhoneCallAudioDevice::Unknown?BST_INDETERMINATE:BST_UNCHECKED));
    bool ready=!busy&&!callAudio.pending&&callAudio.call;
    enableControl(MuteCall,ready&&talking&&callAudio.muted.has_value());
    enableControl(Audio,ready);
    updatePcAudio(talking);
    return incoming;
}
void toggleCallSwitch(int control){
    auto hwnd=GetDlgItem(window,control);
    if(busy||callAudio.pending||!callAudio.call||!IsWindowEnabled(hwnd))return;
    bool turnOn=SendMessageW(hwnd,BM_GETCHECK,0,0)!=BST_CHECKED;
    auto call=callAudio.call;auto generation=callAudio.generation;
    auto desiredRoute=turnOn?PhoneCallAudioDevice::LocalDevice:PhoneCallAudioDevice::RemoteDevice;
    callAudio.pending=control;++callPollRevision;
    status(control==MuteCall?(turnOn?L"Muting the call microphone\u2026":L"Unmuting the call microphone\u2026"):
        (turnOn?L"Moving call audio to this PC\u2026":L"Moving call audio to the iPhone\u2026"));
    work([call,generation,control,turnOn,desiredRoute]{
        std::wstring feedback;
        try{
            auto operation=control==MuteCall?(turnOn?call.MuteAsync():call.UnmuteAsync()):call.ChangeAudioDeviceAsync(desiredRoute);
            auto result=waitFor(operation);
            if(result!=PhoneCallOperationStatus::Succeeded){
                feedback=(control==MuteCall?L"Microphone change declined":L"Audio route change declined")+std::wstring(L" (Windows result ")+std::to_wstring(static_cast<int>(result))+L").";
            }else{
                // The HFP audio route may settle shortly after Windows accepts the operation.
                bool confirmed=false;
                for(int attempt=0;attempt<12;++attempt){
                    confirmed=control==MuteCall?(call.IsMuted()==turnOn):(call.AudioDevice()==desiredRoute);
                    if(confirmed)break;
                    if(attempt<11)std::this_thread::sleep_for(std::chrono::milliseconds(150));
                }
                if(confirmed)feedback=control==MuteCall?(turnOn?L"Call microphone muted.":L"Call microphone unmuted."):
                    (turnOn?L"Call audio is on this PC.":L"Call audio is on the iPhone.");
                else feedback=control==MuteCall?L"Windows accepted the request but has not confirmed the microphone change.":L"Windows accepted the request but has not confirmed the audio route.";
            }
        }catch(hresult_error const& e){feedback=L"Could not change the call setting. "+errorText(e);}
        catch(std::exception const& e){feedback=to_hstring(e.what()).c_str();}
        ui([generation,control,feedback]{
            if(callAudio.generation!=generation)return;
            callAudio.pending=0;readAudioProperty(control);status(feedback);updateControls();
        });
    });
}
