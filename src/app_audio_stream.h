#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include <utility>
#include "app_audio_devices.h"
#pragma comment(lib,"mmdevapi.lib")
#pragma comment(lib,"ole32.lib")

namespace appAudio {
namespace streamDetail {
constexpr unsigned sampleRate=48000;
constexpr size_t frameBytes=4; // Two 16-bit PCM channels
inline WAVEFORMATEX pcmFormat() {
    return {WAVE_FORMAT_PCM,2,sampleRate,sampleRate*frameBytes,frameBytes,16,0};
}

// The microphone has unity gain. Give the combined desktop mix 6 dB of
// headroom, then saturate the final sum instead of wrapping loud samples.
inline std::pair<bool,bool> mixPcm(BYTE* output,BYTE const* microphone,int32_t const* desktopSum,size_t frames) noexcept {
    bool desktopAudible=false,microphoneAudible=false;
    for(size_t i=0;i<frames*2;++i){
        int16_t voice;
        std::memcpy(&voice,microphone+i*sizeof(voice),sizeof(voice));
        const int32_t media=desktopSum[i]/2;
        desktopAudible|=media>=128||media<=-128;
        microphoneAudible|=voice>=128||voice<=-128;
        const int16_t mixed=static_cast<int16_t>(std::clamp(media+voice,int32_t{-32768},int32_t{32767}));
        std::memcpy(output+i*sizeof(mixed),&mixed,sizeof(mixed));
    }
    return {desktopAudible,microphoneAudible};
}
struct SignalActivity {
    ULONGLONG lastSignal=0;
    bool active=false;
    bool committed(bool audible,ULONGLONG now) {
        if(audible)lastSignal=now;
        bool next=audible||(active&&now-lastSignal<1500);
        const bool changed=next!=active;
        active=next;
        return changed;
    }
};

// Capture and output clocks run independently. Drop oldest frames on overrun
// and supply silence on underrun so a stalled renderer never replays a backlog.
class FrameQueue {
    static constexpr size_t capacity=8192;
    std::array<BYTE,capacity*frameBytes> pcm{};
    size_t head=0,used=0;
public:
    void clear() noexcept {head=used=0;}
    void append(BYTE const* data,size_t frames) noexcept {
        if(frames>capacity){
            if(data)data+=(frames-capacity)*frameBytes;
            frames=capacity;
        }
        const size_t drop=used+frames>capacity?used+frames-capacity:0;
        head=(head+drop)%capacity;used-=drop;
        size_t tail=(head+used)%capacity;
        for(size_t left=frames;left;){
            size_t chunk=std::min(left,capacity-tail);
            auto dest=pcm.data()+tail*frameBytes;
            if(data){std::memcpy(dest,data,chunk*frameBytes);data+=chunk*frameBytes;}
            else std::memset(dest,0,chunk*frameBytes);
            left-=chunk;tail=0;
        }
        used+=frames;
    }
    size_t take(BYTE* output,size_t requested) noexcept {
        const size_t available=std::min(requested,used);
        for(size_t left=available;left;){
            size_t chunk=std::min(left,capacity-head);
            std::memcpy(output,pcm.data()+head*frameBytes,chunk*frameBytes);
            output+=chunk*frameBytes;head=(head+chunk)%capacity;left-=chunk;
        }
        std::memset(output,0,(requested-available)*frameBytes);
        used-=available;return available;
    }
};

inline winrt::handle makeEvent(bool manualReset=false){
    winrt::handle event{CreateEventW(nullptr,manualReset,FALSE,nullptr)};
    if(!event)winrt::throw_last_error();
    return event;
}
struct Apartment {
    Apartment(){winrt::check_hresult(CoInitializeEx(nullptr,COINIT_MULTITHREADED));}
    ~Apartment(){CoUninitialize();}
};
struct Activation : winrt::implements<Activation,IActivateAudioInterfaceCompletionHandler> {
    winrt::handle done=makeEvent(true);
    HRESULT result=E_PENDING;
    winrt::com_ptr<IAudioClient> client;
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    PROPVARIANT blob{};
    explicit Activation(DWORD pid){
        params.ActivationType=AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId=pid;
        params.ProcessLoopbackParams.ProcessLoopbackMode=PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        blob.vt=VT_BLOB;blob.blob.cbSize=sizeof(params);
        blob.blob.pBlobData=reinterpret_cast<BYTE*>(&params);
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) noexcept override {
        winrt::com_ptr<IUnknown> object;
        HRESULT activation=E_UNEXPECTED;
        result=operation->GetActivateResult(&activation,object.put());
        if(SUCCEEDED(result))result=activation;
        if(SUCCEEDED(result))result=object?object->QueryInterface(IID_PPV_ARGS(client.put())):E_POINTER;
        SetEvent(done.get());
        return S_OK;
    }
};

inline winrt::com_ptr<IAudioClient> openCapture(DWORD pid,HANDLE stop,HANDLE source){
    auto callback=winrt::make_self<Activation>(pid);
    winrt::com_ptr<IActivateAudioInterfaceAsyncOperation> op;
    winrt::check_hresult(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,__uuidof(IAudioClient),
        &callback->blob,callback.get(),op.put()));
    HANDLE signals[]={stop,source,callback->done.get()};
    DWORD wait=WaitForMultipleObjects(3,signals,FALSE,10000);
    if(wait==WAIT_OBJECT_0)return {};
    if(wait==WAIT_OBJECT_0+1)throw std::runtime_error("The selected audio app has closed.");
    if(wait==WAIT_TIMEOUT)throw std::runtime_error("Windows timed out opening the selected app's audio.");
    if(wait!=WAIT_OBJECT_0+2)winrt::throw_last_error();
    // Windows retains the callback (including its event and parameter blob)
    // until activation completes, even when the caller stops waiting early.
    winrt::check_hresult(callback->result);
    return callback->client;
}

inline winrt::com_ptr<IAudioClient> openEndpoint(std::wstring const& endpointId,EDataFlow expected){
    winrt::com_ptr<IMMDeviceEnumerator> endpointEnumerator;
    winrt::check_hresult(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(endpointEnumerator.put())));
    winrt::com_ptr<IMMDevice> device;
    winrt::check_hresult(endpointEnumerator->GetDevice(endpointId.c_str(),device.put()));
    EDataFlow flow{};winrt::check_hresult(device.as<IMMEndpoint>()->GetDataFlow(&flow));
    DWORD state=0;winrt::check_hresult(device->GetState(&state));
    if(flow!=expected||!(state&DEVICE_STATE_ACTIVE))
        throw std::runtime_error(expected==eCapture?"The selected microphone is unavailable.":"The iPhone call output is unavailable.");
    winrt::com_ptr<IAudioClient> client;
    winrt::check_hresult(device->Activate(__uuidof(IAudioClient),CLSCTX_INPROC_SERVER,nullptr,client.put_void()));
    return client;
}

struct StartedClient {
    IAudioClient* client;
    explicit StartedClient(IAudioClient* audio):client(audio){winrt::check_hresult(client->Start());}
    ~StartedClient(){client->Stop();}
};
template<class Queue> void collect(IAudioCaptureClient* capture,Queue& queue) {
    // Limit the work per wake so a slow input cannot starve stop or output.
    for(unsigned packets=0;packets<32;++packets){
        UINT32 size=0;winrt::check_hresult(capture->GetNextPacketSize(&size));
        if(!size)break;
        BYTE* data=nullptr;UINT32 frames=0;DWORD flags=0;
        HRESULT hr=capture->GetBuffer(&data,&frames,&flags,nullptr,nullptr);
        if(hr==AUDCLNT_S_BUFFER_EMPTY)break;
        winrt::check_hresult(hr);
        if(flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)queue.clear();
        queue.append(flags&AUDCLNT_BUFFERFLAGS_SILENT?nullptr:data,frames);
        winrt::check_hresult(capture->ReleaseBuffer(frames));
    }
}

constexpr DWORD sharedFlags=AUDCLNT_STREAMFLAGS_EVENTCALLBACK|AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM|
    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
struct Input {
    winrt::com_ptr<IAudioClient> client;
    winrt::handle ready=makeEvent();
    winrt::com_ptr<IAudioCaptureClient> reader;
    Input(winrt::com_ptr<IAudioClient> audio,DWORD extraFlags):client(std::move(audio)){
        const auto format=pcmFormat();
        winrt::check_hresult(client->Initialize(AUDCLNT_SHAREMODE_SHARED,sharedFlags|extraFlags,0,0,&format,nullptr));
        winrt::check_hresult(client->SetEventHandle(ready.get()));
        winrt::check_hresult(client->GetService(IID_PPV_ARGS(reader.put())));
    }
};

// A source owns its COM interfaces on its own MTA thread. Only buffered PCM
// crosses to the render thread; probing another app can never block the mic.
struct SharedFrames {
    std::mutex mutex;
    FrameQueue frames;
    void clear(){std::lock_guard lock(mutex);frames.clear();}
    void append(BYTE const* data,size_t size){std::lock_guard lock(mutex);frames.append(data,size);}
    size_t take(BYTE* output,size_t size){std::lock_guard lock(mutex);return frames.take(output,size);}
};
struct DesktopTrack {
    Source source;
    std::shared_ptr<SharedFrames> pcm=std::make_shared<SharedFrames>();
    winrt::handle stop=makeEvent(true);
    std::atomic_bool ended=false,failed=false;
    ULONGLONG retryAfter=0;
    std::thread worker;
    explicit DesktopTrack(Source identity):source(std::move(identity)),worker([this]{capture();}){}
    ~DesktopTrack(){SetEvent(stop.get());if(worker.joinable())worker.join();}
    void capture() noexcept {
        winrt::handle process{OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,source.pid)};
        if(process&&source.created&&processStamp(process.get())==source.created){
            try{
                Apartment apartment;
                auto client=openCapture(source.pid,stop.get(),process.get());
                if(client){
                    Input input(std::move(client),AUDCLNT_STREAMFLAGS_LOOPBACK);
                    StartedClient running(input.client.get());
                    HANDLE events[]={stop.get(),process.get(),input.ready.get()};
                    for(;;){
                        DWORD wake=WaitForMultipleObjects(3,events,FALSE,INFINITE);
                        if(wake==WAIT_OBJECT_0||wake==WAIT_OBJECT_0+1)break;
                        if(wake!=WAIT_OBJECT_0+2)winrt::throw_last_error();
                        collect(input.reader.get(),*pcm);
                    }
                }
            }catch(...){
                failed=WaitForSingleObject(stop.get(),0)==WAIT_TIMEOUT&&WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT;
            }
        }
        pcm->clear();
        ended=true;
    }
};

using Inputs=std::vector<std::shared_ptr<SharedFrames>>;
class DesktopInputs {
    std::wstring phoneOutput;
    std::function<void(std::wstring)> warning;
    std::mutex mutex;
    std::shared_ptr<Inputs const> published;
    winrt::handle quit=makeEvent(true);
    std::wstring lastWarning;
    std::thread manager;
    void warn(std::wstring const& message) {
        if(warning&&!message.empty()&&message!=lastWarning)warning(message);
        lastWarning=message;
    }
    using Tracks=std::map<DWORD,std::unique_ptr<DesktopTrack>>;
    void reconcile(Tracks& tracks){
        const auto sourcesNow=sources(phoneOutput);
        auto next=std::make_shared<Inputs>();
        std::set<DWORD> keep;
        bool anyFailure=false;
        const auto now=GetTickCount64();
        for(auto const& source:sourcesNow){
            if(WaitForSingleObject(quit.get(),0)==WAIT_OBJECT_0)return;
            if(!source.pid||source.pid==GetCurrentProcessId()||!source.created)continue;
            keep.insert(source.pid);
            auto& track=tracks[source.pid];
            if(track&&track->source.created!=source.created)track.reset();
            if(track&&track->ended){
                if(track->failed){
                    anyFailure=true;
                    if(!track->retryAfter)track->retryAfter=now+5000;
                    if(now<track->retryAfter)continue;
                }
                track.reset();
            }
            if(!track)track=std::make_unique<DesktopTrack>(source);
            next->push_back(track->pcm);
        }
        {
            std::lock_guard lock(mutex);
            published=next;
        }
        for(auto it=tracks.begin();it!=tracks.end();){
            if(keep.count(it->first))++it;
            else it=tracks.erase(it);
        }
        warn(anyFailure?L"Windows could not share one or more playing apps. Your microphone is still connected.":L"");
    }
    void manage() noexcept {
        try{
            Apartment apartment;
            Tracks tracks;
            while(WaitForSingleObject(quit.get(),0)==WAIT_TIMEOUT){
                try{reconcile(tracks);}
                catch(...){
                    // Discard stale eligibility data before reporting a failed refresh.
                    {std::lock_guard lock(mutex);published.reset();}
                    tracks.clear();
                    warn(L"Windows could not list playing apps. Your microphone is still connected.");
                }
                const DWORD wake=WaitForSingleObject(quit.get(),600);
                if(wake==WAIT_OBJECT_0)break;
                if(wake!=WAIT_TIMEOUT)winrt::throw_last_error();
            }
            for(auto& entry:tracks)SetEvent(entry.second->stop.get());
        }catch(...){
            {std::lock_guard lock(mutex);published.reset();}
            if(warning)warning(L"Desktop sound is unavailable. Your microphone is still connected.");
        }
    }
public:
    DesktopInputs(std::wstring endpoint,std::function<void(std::wstring)> report):
        phoneOutput(std::move(endpoint)),warning(std::move(report)),manager([this]{manage();}){}
    ~DesktopInputs(){SetEvent(quit.get());if(manager.joinable())manager.join();}
    std::shared_ptr<Inputs const> inputs(){
        std::lock_guard lock(mutex);
        return published;
    }
};
}

class Stream {
public:
    // The PC route owns both inputs. The controller signals stop on mute,
    // route changes, hang-up or shutdown.
    void run(std::wstring const& dedicatedHfpRenderId,HANDLE stop,
             std::function<void(std::wstring)> started,std::function<void(bool,bool)> signal={},
             std::function<void(std::wstring)> desktopWarning={}) {
        using namespace streamDetail;
        if(dedicatedHfpRenderId.empty()||!stop)
            throw std::invalid_argument("Connect the iPhone call to the PC before sending microphone audio.");
        if(WaitForSingleObject(stop,0)==WAIT_OBJECT_0)return;
        Apartment apartment;
        const auto microphone=defaultMic(dedicatedHfpRenderId);
        auto micClient=openEndpoint(microphone.id,eCapture);
        if(auto communications=micClient.try_as<IAudioClient2>()){
            AudioClientProperties properties{};
            properties.cbSize=sizeof(properties);
            properties.eCategory=AudioCategory_Communications;
            // Request the device's speech processing, including AEC where
            // supported. Older drivers may only support default processing.
            communications->SetClientProperties(&properties);
        }
        Input mic(std::move(micClient),0);
        auto output=openEndpoint(dedicatedHfpRenderId,eRender);
        auto outputReady=makeEvent();
        const auto format=pcmFormat();
        winrt::check_hresult(output->Initialize(AUDCLNT_SHAREMODE_SHARED,sharedFlags|AUDCLNT_STREAMFLAGS_NOPERSIST,0,0,&format,nullptr));
        winrt::check_hresult(output->SetEventHandle(outputReady.get()));
        winrt::com_ptr<IAudioRenderClient> writer;
        winrt::check_hresult(output->GetService(IID_PPV_ARGS(writer.put())));
        UINT32 bufferFrames=0;winrt::check_hresult(output->GetBufferSize(&bufferFrames));
        if(!bufferFrames||bufferFrames>sampleRate)throw std::runtime_error("The iPhone call output has an unsupported buffer size.");
        BYTE* buffer=nullptr;
        winrt::check_hresult(writer->GetBuffer(bufferFrames,&buffer));
        winrt::check_hresult(writer->ReleaseBuffer(bufferFrames,AUDCLNT_BUFFERFLAGS_SILENT));
        // Allocate all mixing scratch space before either device starts.
        std::vector<int16_t> mediaPart(bufferFrames*2);
        std::vector<int32_t> mediaSum(bufferFrames*2);
        std::vector<BYTE> voice(bufferFrames*frameBytes);
        FrameQueue micQueue;
        DesktopInputs desktop(dedicatedHfpRenderId,std::move(desktopWarning));
        if(WaitForSingleObject(stop,0)==WAIT_OBJECT_0)return;
        StartedClient microphoneRunning(mic.client.get()),outputRunning(output.get());
        if(WaitForSingleObject(stop,0)==WAIT_OBJECT_0)return;
        if(started)started(microphone.name);
        SignalActivity desktopActivity,micActivity;
        HANDLE events[]={stop,outputReady.get(),mic.ready.get()};
        ULONGLONG lastWrite=GetTickCount64();
        for(;;){
            DWORD wake=WaitForMultipleObjects(3,events,FALSE,3000);
            if(wake==WAIT_OBJECT_0)return;
            if(wake==WAIT_TIMEOUT)throw std::runtime_error("The PC call audio stream stopped responding.");
            if(wake!=WAIT_OBJECT_0+1&&wake!=WAIT_OBJECT_0+2)winrt::throw_last_error();
            collect(mic.reader.get(),micQueue);
            auto tracks=desktop.inputs();
            UINT32 padding=0;winrt::check_hresult(output->GetCurrentPadding(&padding));
            if(padding>=bufferFrames){
                if(GetTickCount64()-lastWrite>3000)throw std::runtime_error("The iPhone call output stopped consuming audio.");
                continue;
            }
            const UINT32 writable=bufferFrames-padding;
            std::fill_n(mediaSum.begin(),writable*2,0);
            if(tracks){
                for(auto const& pcm:*tracks){
                    const auto frames=pcm->take(reinterpret_cast<BYTE*>(mediaPart.data()),writable);
                    for(size_t i=0;i<frames*2;++i)mediaSum[i]+=mediaPart[i];
                }
            }
            micQueue.take(voice.data(),writable);
            if(WaitForSingleObject(stop,0)==WAIT_OBJECT_0)return;
            winrt::check_hresult(writer->GetBuffer(writable,&buffer));
            const auto activity=mixPcm(buffer,voice.data(),mediaSum.data(),writable);
            winrt::check_hresult(writer->ReleaseBuffer(writable,0));
            lastWrite=GetTickCount64();
            // Report activity only after frames have been submitted to the phone.
            const bool desktopChanged=desktopActivity.committed(activity.first,lastWrite);
            const bool micChanged=micActivity.committed(activity.second,lastWrite);
            if(signal&&(desktopChanged||micChanged))signal(desktopActivity.active,micActivity.active);
        }
    }
};
} // namespace appAudio
