#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <ks.h>
#include <ksmedia.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <devpkey.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <tlhelp32.h>
#include <map>
#include <set>
#include <vector>
#include <string>
#include <cstdint>
#include <stdexcept>
#include <algorithm>
#pragma comment(lib,"setupapi.lib")
#pragma comment(lib,"cfgmgr32.lib")
#pragma comment(lib,"uuid.lib")

namespace appAudio {
struct Source {DWORD pid=0; uint64_t created=0;};
struct Microphone {std::wstring id,name;};
inline uint64_t processStamp(HANDLE process){
    FILETIME created{},ended{},kernel{},user{};
    if(!GetProcessTimes(process,&created,&ended,&kernel,&user))return 0;
    return (static_cast<uint64_t>(created.dwHighDateTime)<<32)|created.dwLowDateTime;
}
namespace discovery {
using Microsoft::WRL::ComPtr;
struct DeviceSet {
    HDEVINFO value=INVALID_HANDLE_VALUE;
    ~DeviceSet(){if(value!=INVALID_HANDLE_VALUE)SetupDiDestroyDeviceInfoList(value);}
};
inline DEVPROPKEY deviceKey(PROPERTYKEY const& key){return {key.fmtid,key.pid};}
inline bool container(DEVINST node,GUID& out){
    const auto key=deviceKey(PKEY_Device_ContainerId);
    DEVPROPTYPE type{};ULONG len=sizeof(out);
    return CM_Get_DevNode_PropertyW(node,&key,&type,reinterpret_cast<PBYTE>(&out),&len,0)==CR_SUCCESS &&
        type==DEVPROP_TYPE_GUID && len==sizeof(out) && !IsEqualGUID(out,GUID_NULL);
}
inline std::wstring nodeId(DEVINST node){
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    return CM_Get_Device_IDW(node,id,MAX_DEVICE_ID_LEN,0)==CR_SUCCESS?id:L"";
}
inline std::wstring nodeString(DEVINST node,DEVPROPKEY const& key){
    wchar_t value[512]{};ULONG len=sizeof(value);DEVPROPTYPE type{};
    return CM_Get_DevNode_PropertyW(node,&key,&type,reinterpret_cast<PBYTE>(value),&len,0)==CR_SUCCESS&&type==DEVPROP_TYPE_STRING?value:L"";
}
inline bool transportContainer(std::wstring const& id,GUID& out){
    if(id.empty())return false;
    const auto key=deviceKey(PKEY_Device_InstanceId);
    wchar_t node[MAX_DEVICE_ID_LEN]{};DEVPROPTYPE type{};ULONG len=sizeof(node);
    if(CM_Get_Device_Interface_PropertyW(id.c_str(),&key,&type,reinterpret_cast<PBYTE>(node),&len,0)!=CR_SUCCESS||
            type!=DEVPROP_TYPE_STRING)return false;
    DEVINST dev{};return CM_Locate_DevNodeW(&dev,node,CM_LOCATE_DEVNODE_NORMAL)==CR_SUCCESS&&container(dev,out);
}
inline bool phoneHandsFree(DEVINST ep,std::wstring& adapterName){
    DEVINST adapter{},service{};
    if(CM_Get_Parent(&adapter,ep,0)!=CR_SUCCESS||CM_Get_Parent(&service,adapter,0)!=CR_SUCCESS)return false;
    if(_wcsicmp(nodeString(adapter,deviceKey(PKEY_Device_Service)).c_str(),L"BthHFAud")!=0)return false;
    auto serviceId=nodeId(service);
    // The remote device must advertise the telephony Audio Gateway role (0x111F).
    constexpr wchar_t gateway[]=L"BTHENUM\\{0000111f-0000-1000-8000-00805f9b34fb}";
    if(_wcsnicmp(serviceId.c_str(),gateway,std::size(gateway)-1)!=0)return false;
    adapterName=nodeString(adapter,deviceKey(PKEY_Device_FriendlyName));return true;
}
inline bool sameContainer(IMMDevice* endpoint,GUID const& wanted){
    ComPtr<IPropertyStore> props;if(FAILED(endpoint->OpenPropertyStore(STGM_READ,&props)))return false;
    PROPVARIANT value{};auto hr=props->GetValue(PKEY_Device_ContainerId,&value);
    bool ok=SUCCEEDED(hr)&&value.vt==VT_CLSID&&value.puuid&&IsEqualGUID(*value.puuid,wanted);
    PropVariantClear(&value);return ok;
}
inline ComPtr<IMMDeviceEnumerator> enumerator(){
    ComPtr<IMMDeviceEnumerator> value;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&value))))
        throw std::runtime_error("Windows audio devices are unavailable.");
    return value;
}
inline std::wstring endpointId(IMMDevice* endpoint){
    LPWSTR raw=nullptr;if(FAILED(endpoint->GetId(&raw))||!raw)return {};
    std::wstring id(raw);CoTaskMemFree(raw);return id;
}
inline std::wstring endpointString(IMMDevice* endpoint,PROPERTYKEY const& key){
    ComPtr<IPropertyStore> props;if(FAILED(endpoint->OpenPropertyStore(STGM_READ,&props)))return {};
    PROPVARIANT value{};props->GetValue(key,&value);
    std::wstring name=value.vt==VT_LPWSTR&&value.pwszVal?value.pwszVal:L"";
    PropVariantClear(&value);return name;
}
inline bool endpointNode(std::wstring const& id,DEVINST& node){
    auto path=std::wstring(L"SWD\\MMDEVAPI\\")+id;
    return CM_Locate_DevNodeW(&node,path.data(),CM_LOCATE_DEVNODE_NORMAL)==CR_SUCCESS;
}
inline bool callSubtreeHost(std::wstring const& processName){
    // These programs can relay the remote party through an ordinary PC speaker.
    // A helper with a different filename still belongs to the same capture tree.
    static constexpr const wchar_t* hosts[]={L"bluedial.exe",L"phoneexperiencehost.exe",L"yourphone.exe",
        L"crossdeviceservice.exe",L"crossdeviceexperiencehost.exe",L"callingshellapp.exe",L"audiodg.exe",
        L"voicemeeter.exe",L"voicemeeterpro.exe",L"voicemeeter8.exe",L"voicemeeterx64.exe",
        L"voicemeeterpro_x64.exe",L"voicemeeter8x64.exe",L"steelseries-sonar.exe"};
    for(auto name:hosts)if(_wcsicmp(processName.c_str(),name)==0)return true;
    return false;
}
inline bool isCallHost(std::wstring const& processName){
    if(callSubtreeHost(processName))return true;
    // Shells and brokers launch unrelated apps, so exclude these PIDs individually.
    static constexpr const wchar_t* excluded[]={L"svchost.exe",L"runtimebroker.exe",L"backgroundtaskhost.exe",
        L"applicationframehost.exe",L"systemsettings.exe",L"dllhost.exe",L"explorer.exe"};
    for(auto name:excluded)if(_wcsicmp(processName.c_str(),name)==0)return true;
    return false;
}
struct ProcessIdentity {DWORD pid=0; uint64_t created=0; std::wstring image;};
inline ProcessIdentity identity(DWORD pid,DWORD desktop){
    DWORD processDesktop=0;
    if(pid<=4||!ProcessIdToSessionId(pid,&processDesktop)||processDesktop!=desktop)return {};
    auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);if(!process)return {};
    wchar_t path[32768]{};DWORD length=static_cast<DWORD>(std::size(path));const auto stamp=processStamp(process);
    bool live=stamp&&QueryFullProcessImageNameW(process,0,path,&length)&&WaitForSingleObject(process,0)==WAIT_TIMEOUT;
    CloseHandle(process);return live?ProcessIdentity{pid,stamp,std::wstring(path,length)}:ProcessIdentity{};
}
using Parents=std::map<DWORD,DWORD>;
inline Parents processParents(std::set<DWORD>* blocked=nullptr){
    Parents parents;auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE)return parents;
    PROCESSENTRY32W row{};row.dwSize=sizeof(row);
    if(Process32FirstW(snapshot,&row))do{
        parents.emplace(row.th32ProcessID,row.th32ParentProcessID);
        if(blocked&&callSubtreeHost(row.szExeFile))blocked->insert(row.th32ProcessID);
    }while(Process32NextW(snapshot,&row));
    CloseHandle(snapshot);return parents;
}
// Returning the parent and its child as separate WASAPI process-loopback
// targets would double their shared audio. Treat an entire call-host tree as
// blocked: neither its children nor a proposed capture root above it are safe.
inline bool intersectsAncestry(DWORD pid,std::set<DWORD> const& targets,Parents const& parents){
    for(unsigned depth=0;pid&&depth<128;++depth){
        if(targets.count(pid))return true;
        auto entry=parents.find(pid);if(entry==parents.end()||entry->second==pid)break;
        pid=entry->second;
    }
    return false;
}
inline void independentSources(std::vector<Source>& sources,Parents const& parents,std::set<DWORD> const& blocked){
    std::set<DWORD> usable,ancestors;
    for(auto pid:blocked){
        for(unsigned depth=0;pid&&depth<128;++depth){
            if(!ancestors.insert(pid).second)break;
            auto it=parents.find(pid);if(it==parents.end())break;pid=it->second;
        }
    }
    sources.erase(std::remove_if(sources.begin(),sources.end(),[&](Source const& s){
        if(!parents.count(s.pid)||ancestors.count(s.pid)||intersectsAncestry(s.pid,blocked,parents))return true;
        usable.insert(s.pid);return false;
    }),sources.end());
    sources.erase(std::remove_if(sources.begin(),sources.end(),[&](Source const& s){
        auto it=parents.find(s.pid);
        return it!=parents.end()&&intersectsAncestry(it->second,usable,parents);
    }),sources.end());
}
// Audio utilities in the same application installation can render from a child.
inline ProcessIdentity applicationRoot(ProcessIdentity leaf,DWORD desktop,Parents const& parents){
    for(unsigned depth=0;depth<32;++depth){
        auto i=parents.find(leaf.pid);if(i==parents.end()||i->second==leaf.pid)break;
        auto parent=identity(i->second,desktop);
        if(!parent.pid||parent.created>leaf.created||_wcsicmp(parent.image.c_str(),leaf.image.c_str())!=0)break;
        leaf=std::move(parent);
    }
    return leaf;
}
inline void addSession(IAudioSessionControl* session,DWORD desktop,Parents const& parents,std::set<DWORD>& seen,std::vector<Source>& result){
    AudioSessionState state{};if(FAILED(session->GetState(&state))||state!=AudioSessionStateActive)return;
    ComPtr<IAudioSessionControl2> control;if(FAILED(session->QueryInterface(IID_PPV_ARGS(&control)))||control->IsSystemSoundsSession()!=S_FALSE)return;
    // A multiprocess session identifies only its creator, not its actual renderers.
    DWORD pid=0;if(control->GetProcessId(&pid)!=S_OK||pid==GetCurrentProcessId()||seen.count(pid))return;
    auto process=identity(pid,desktop);if(!process.pid)return;
    size_t slash=process.image.find_last_of(L"\\/");
    auto name=slash==process.image.npos?process.image:process.image.substr(slash+1);
    if(name.empty()||isCallHost(name))return;
    wchar_t system[MAX_PATH]{};
    if(GetSystemDirectoryW(system,MAX_PATH)){
        auto prefix=std::wstring(system)+L"\\";
        if(_wcsnicmp(process.image.c_str(),prefix.c_str(),prefix.size())==0)return;
    }
    process=applicationRoot(std::move(process),desktop,parents);
    if(seen.insert(process.pid).second)result.push_back({process.pid,process.created});
}
inline void excludeEndpointUsers(IMMDevice* phone,std::set<DWORD>& blocked){
    ComPtr<IAudioSessionManager2> manager;
    if(FAILED(phone->Activate(__uuidof(IAudioSessionManager2),CLSCTX_INPROC_SERVER,nullptr,
            reinterpret_cast<void**>(manager.GetAddressOf()))))return;
    ComPtr<IAudioSessionEnumerator> sessions;if(FAILED(manager->GetSessionEnumerator(&sessions)))return;
    int count=0;sessions->GetCount(&count);
    for(int i=0;i<count;++i){
        ComPtr<IAudioSessionControl> session;if(FAILED(sessions->GetSession(i,&session)))continue;
        AudioSessionState state{};if(FAILED(session->GetState(&state))||state!=AudioSessionStateActive)continue;
        ComPtr<IAudioSessionControl2> owner;DWORD pid=0;
        if(SUCCEEDED(session.As(&owner))&&SUCCEEDED(owner->GetProcessId(&pid))&&pid>4)blocked.insert(pid);
    }
}
inline void excludePhoneUsers(IMMDeviceEnumerator* en,std::wstring const& id,std::set<DWORD>& blocked){
    // Discover clients of both directions of the same phone adapter. An
    // otherwise ordinary app can be rendering the caller to the local headset.
    DEVINST node{},adapter{},child{};
    if(!endpointNode(id,node)||CM_Get_Parent(&adapter,node,0)!=CR_SUCCESS||CM_Get_Child(&child,adapter,0)!=CR_SUCCESS)return;
    constexpr wchar_t prefix[]=L"SWD\\MMDEVAPI\\";
    for(;;){
        auto instance=nodeId(child);
        if(_wcsnicmp(instance.c_str(),prefix,std::size(prefix)-1)==0){
            ComPtr<IMMDevice> endpoint;
            if(SUCCEEDED(en->GetDevice(instance.c_str()+std::size(prefix)-1,&endpoint)))excludeEndpointUsers(endpoint.Get(),blocked);
        }
        DEVINST sibling{};if(CM_Get_Sibling(&sibling,child,0)!=CR_SUCCESS)break;child=sibling;
    }
}
inline bool mixInput(std::wstring label){
    std::transform(label.begin(),label.end(),label.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
    for(auto part:{L"stereo mix",L"what u hear",L"what you hear",L"wave out mix",L"loopback",L"monitor of ",L"stream mix"})
        if(label.find(part)!=label.npos)return true;
    return false;
}
}

// Use the Windows Default input, not the Default Communication input, so an
// app that changes the communications role cannot silence the caller.
inline Microphone defaultMic(std::wstring const& phoneOutputId){
    using namespace discovery;
    auto en=enumerator();ComPtr<IMMDevice> mic;
    if(FAILED(en->GetDefaultAudioEndpoint(eCapture,eConsole,&mic)))
        throw std::runtime_error("Set your headset or microphone as the default input in Windows Sound settings.");
    Microphone result{endpointId(mic.Get()),endpointString(mic.Get(),PKEY_Device_FriendlyName)};
    DWORD state=0;ComPtr<IMMEndpoint> flow;EDataFlow side=eAll;
    if(result.id.empty()||FAILED(mic->GetState(&state))||state!=DEVICE_STATE_ACTIVE||
            FAILED(mic.As(&flow))||FAILED(flow->GetDataFlow(&side))||side!=eCapture)
        throw std::runtime_error("The default Windows microphone is unavailable.");
    DEVINST phone{},input{};GUID phoneContainer{};std::wstring adapter;
    bool isPhone=endpointNode(result.id,input)&&phoneHandsFree(input,adapter);
    // PKEY_AudioEndpoint_Association is declared but not exported by uuid.lib.
    static constexpr PROPERTYKEY associationKey{{0x1da5d803,0xd492,0x4edd,{0x8c,0x23,0xe0,0xc0,0xff,0xee,0x7f,0x0e}},2};
    auto association=endpointString(mic.Get(),associationKey);GUID category{};
    bool loopback=!association.empty()&&SUCCEEDED(CLSIDFromString(association.c_str(),&category))&&category==KSNODETYPE_AUDIO_LOOPBACK;
    if(isPhone||loopback||result.id==phoneOutputId||
            (endpointNode(phoneOutputId,phone)&&container(phone,phoneContainer)&&sameContainer(mic.Get(),phoneContainer))||
            mixInput(result.name))
        throw std::runtime_error("Select a headset or microphone as your default Windows input. This input carries playback audio.");
    if(result.name.empty())result.name=L"Windows default microphone";
    return result;
}
inline std::wstring phoneEndpoint(std::wstring const& transportDeviceId,std::wstring const& phoneName,EDataFlow direction){
    using namespace discovery;
    GUID wanted{};bool known=transportContainer(transportDeviceId,wanted);
    if(!known&&phoneName.empty())throw std::runtime_error("Select the connected iPhone before sharing app audio.");
    constexpr GUID audioEndpointClass{0xc166523c,0xfe0c,0x4a94,{0xa5,0x86,0xf1,0xa8,0x0c,0xfb,0xbf,0x3e}};
    DeviceSet nodes{SetupDiGetClassDevsW(&audioEndpointClass,nullptr,nullptr,DIGCF_PRESENT)};
    if(nodes.value==INVALID_HANDLE_VALUE)throw std::runtime_error("Windows could not enumerate the iPhone audio endpoints.");
    auto endpointEnumerator=enumerator();std::wstring match;
    for(DWORD i=0;;++i){
        SP_DEVINFO_DATA entry{};entry.cbSize=sizeof(entry);
        if(!SetupDiEnumDeviceInfo(nodes.value,i,&entry))break;
        GUID cid{};if(!container(entry.DevInst,cid)||(known&&!IsEqualGUID(cid,wanted)))continue;
        std::wstring adapter;if(!phoneHandsFree(entry.DevInst,adapter))continue;
        if(!known&&_wcsicmp(adapter.c_str(),(phoneName+L" Hands-Free HF Audio").c_str())!=0)continue;
        // The phone role can omit these endpoints from EnumAudioEndpoints even while they are active.
        // The PnP instance beneath SWD\MMDEVAPI carries the opaque endpoint ID as its instance component.
        constexpr wchar_t prefix[]=L"SWD\\MMDEVAPI\\";
        auto instance=nodeId(entry.DevInst);if(_wcsnicmp(instance.c_str(),prefix,std::size(prefix)-1)!=0)continue;
        auto candidate=instance.substr(std::size(prefix)-1);
        ComPtr<IMMDevice> endpoint;ComPtr<IMMEndpoint> flow;EDataFlow side=eAll;DWORD state{};
        if(FAILED(endpointEnumerator->GetDevice(candidate.c_str(),&endpoint))||FAILED(endpoint->GetState(&state))||state!=DEVICE_STATE_ACTIVE||
                FAILED(endpoint.As(&flow))||FAILED(flow->GetDataFlow(&side))||side!=direction||!sameContainer(endpoint.Get(),cid))continue;
        LPWSTR id=nullptr;if(FAILED(endpoint->GetId(&id))||!id)continue;
        std::wstring actual(id);CoTaskMemFree(id);
        if(!match.empty()&&match!=actual)throw std::runtime_error("More than one iPhone call-audio output matches this phone.");
        match=std::move(actual);
    }
    if(match.empty())throw std::runtime_error("Windows has not exposed the connected iPhone's hands-free audio endpoint. Turn on Use PC audio during the call and retry.");
    return match;
}
inline std::wstring phoneRenderId(std::wstring const& transport,std::wstring const& name){
    return phoneEndpoint(transport,name,eRender);
}

inline std::wstring localSpeaker(std::wstring const& preferred={}){
    using namespace discovery;
    auto en=enumerator();
    auto usable=[](IMMDevice* device){
        DWORD state=0;DEVINST node{};std::wstring adapter;
        auto id=endpointId(device);
        return SUCCEEDED(device->GetState(&state))&&state==DEVICE_STATE_ACTIVE&&
            endpointNode(id,node)&&!phoneHandsFree(node,adapter);
    };
    ComPtr<IMMDevice> device;
    if(!preferred.empty()&&SUCCEEDED(en->GetDevice(preferred.c_str(),&device))&&usable(device.Get()))return preferred;
    // Follow the Windows Default device only. Apps such as Mumble may move the
    // Default Communication device, which must not redirect call audio.
    device.Reset();
    if(SUCCEEDED(en->GetDefaultAudioEndpoint(eRender,eConsole,&device))&&usable(device.Get()))return endpointId(device.Get());
    throw std::runtime_error("Choose an available headset or speaker in Windows Sound settings.");
}
inline std::vector<Source> sources(std::wstring const& phoneEndpointId){
    using namespace discovery;auto endpointEnumerator=enumerator();ComPtr<IMMDeviceCollection> collection;
    if(FAILED(endpointEnumerator->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE,&collection)))throw std::runtime_error("Windows could not list apps playing audio.");
    UINT count=0;collection->GetCount(&count);DWORD desktop=0;
    if(!ProcessIdToSessionId(GetCurrentProcessId(),&desktop))throw std::runtime_error("Windows could not identify the current desktop session.");
    std::set<DWORD> blocked{GetCurrentProcessId()};
    auto parents=processParents(&blocked);std::set<DWORD> seen;std::vector<Source> result;
    if(!phoneEndpointId.empty())excludePhoneUsers(endpointEnumerator.Get(),phoneEndpointId,blocked);
    for(UINT i=0;i<count;++i){
        ComPtr<IMMDevice> endpoint;if(FAILED(collection->Item(i,&endpoint)))continue;
        LPWSTR id=nullptr;if(FAILED(endpoint->GetId(&id))||!id)continue;
        bool phone=_wcsicmp(id,phoneEndpointId.c_str())==0;
        if(!phone){
            auto instance=std::wstring(L"SWD\\MMDEVAPI\\")+id;DEVINST node{};std::wstring adapter;
            phone=CM_Locate_DevNodeW(&node,instance.data(),CM_LOCATE_DEVNODE_NORMAL)==CR_SUCCESS&&phoneHandsFree(node,adapter);
        }
        CoTaskMemFree(id);if(phone)continue;
        ComPtr<IAudioSessionManager2> manager;
        if(FAILED(endpoint->Activate(__uuidof(IAudioSessionManager2),CLSCTX_INPROC_SERVER,nullptr,reinterpret_cast<void**>(manager.GetAddressOf()))))continue;
        ComPtr<IAudioSessionEnumerator> sessions;if(FAILED(manager->GetSessionEnumerator(&sessions)))continue;
        int n=0;sessions->GetCount(&n);
        for(int j=0;j<n;++j){ComPtr<IAudioSessionControl> session;if(SUCCEEDED(sessions->GetSession(j,&session)))addSession(session.Get(),desktop,parents,seen,result);}
    }
    independentSources(result,parents,blocked);
    return result;
}
}
