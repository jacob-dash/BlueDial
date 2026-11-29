#pragma once
// Render only the paired handset's incoming call audio, independently of microphone mute.
namespace callPlayback {
inline std::thread worker;
inline winrt::handle cancel;
inline std::wstring preferred;
inline uint64_t generation=0;
inline void rememberSpeaker(){
    try{preferred=appAudio::localSpeaker();}catch(...){}
}
inline void stop(){
    ++generation;
    if(cancel)SetEvent(cancel.get());
    if(worker.joinable())worker.join();
    cancel.close();
}
inline void play(std::wstring const& source,std::wstring const& destination,HANDLE stopEvent){
    using namespace appAudio::streamDetail;
    Input phone(openEndpoint(source,eCapture),0);
    auto speakers=openEndpoint(destination,eRender);
    auto ready=makeEvent();
    auto format=pcmFormat();
    winrt::check_hresult(speakers->Initialize(AUDCLNT_SHAREMODE_SHARED,sharedFlags|AUDCLNT_STREAMFLAGS_NOPERSIST,0,0,&format,nullptr));
    winrt::check_hresult(speakers->SetEventHandle(ready.get()));
    winrt::com_ptr<IAudioRenderClient> writer;
    winrt::check_hresult(speakers->GetService(IID_PPV_ARGS(writer.put())));
    UINT32 capacity=0;winrt::check_hresult(speakers->GetBufferSize(&capacity));
    if(!capacity||capacity>sampleRate)throw std::runtime_error("Unsupported playback buffer.");
    FrameQueue queue;
    StartedClient capture(phone.client.get()), render(speakers.get());
    HANDLE events[]={stopEvent,ready.get(),phone.ready.get()};
    ULONGLONG lastWrite=GetTickCount64();
    for(;;){
        auto wake=WaitForMultipleObjects(3,events,FALSE,2500);
        if(wake==WAIT_OBJECT_0)return;
        if((wake!=WAIT_OBJECT_0+1&&wake!=WAIT_OBJECT_0+2)||GetTickCount64()-lastWrite>3000)
            throw std::runtime_error("The headset stopped responding.");
        collect(phone.reader.get(),queue);
        UINT32 padding=0;winrt::check_hresult(speakers->GetCurrentPadding(&padding));
        if(padding>=capacity)continue;
        BYTE* data=nullptr;auto frames=capacity-padding;
        winrt::check_hresult(writer->GetBuffer(frames,&data));
        auto copied=queue.take(data,frames);
        winrt::check_hresult(writer->ReleaseBuffer(frames,copied?0:AUDCLNT_BUFFERFLAGS_SILENT));
        lastWrite=GetTickCount64();
    }
}
inline void update(bool local){
    if(!local){if(worker.joinable())stop();return;}
    if(worker.joinable())return;
    cancel.attach(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if(!cancel)return;
    auto stopEvent=cancel.get();auto ticket=++generation;
    worker=std::thread([stopEvent,ticket,transport=preferredDevice,phone=connectedName,speaker=preferred]()mutable{
        try{
            init_apartment(apartment_type::multi_threaded);
            std::wstring previousError;
            while(WaitForSingleObject(stopEvent,0)==WAIT_TIMEOUT){
                try{
                    auto source=appAudio::phoneEndpoint(transport,phone,eCapture);
                    speaker=appAudio::localSpeaker(speaker);
                    play(source,speaker,stopEvent);return;
                }catch(hresult_error const& e){
                    auto error=errorText(e);
                    if(previousError!=error){previousError=error;ui([ticket,error]{if(ticket==generation)status(L"Reconnecting call playback. "+error);});}
                }catch(std::exception const& e){
                    std::wstring error=to_hstring(e.what()).c_str();
                    if(previousError!=error){previousError=error;ui([ticket,error]{if(ticket==generation)status(L"Reconnecting call playback. "+error);});}
                }
                if(WaitForSingleObject(stopEvent,1500)!=WAIT_TIMEOUT)return;
            }
        }catch(hresult_error const& e){auto error=errorText(e);ui([ticket,error]{if(ticket==generation)status(L"Call playback unavailable. "+error);});}
    });
}
}
