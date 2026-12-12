#pragma once
// CRM handoff: the CRM (crm.spherein.space) drops a dial request into
// %LOCALAPPDATA%\BlueDial\crm\requests\dial-<call_id>.json; Phone pre-fills the
// number field and waits. It never dials by itself: a person presses Call.
// When that call ends (or another number is dialed, or the request expires
// unused) Phone writes results\<call_id>.json and deletes the request.
// crm\bluedial.alive holds the current time in ms, rewritten every 10 s.
//
// Request: {"call_id":7,"number":"+12125550123","name":"..","company":"..","created_ms":..,"expires_ms":..}
// Result:  {"call_id":7,"number":"+12125550123","dialed":true,"connected":true,"started_ms":..,
//           "connected_ms":..|null,"ended_ms":..,"duration_s":42}   (started_ms is null when not dialed)
//
// Expects from main.cpp: window, numberBox, statusText, calls, activeLine, busy,
// log(), normalizeNumber(), navigateTo(), CallsTab, blueDock::activate().
#include <winrt/Windows.Data.Json.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace crmHandoff {
constexpr UINT_PTR timer=7;
inline std::filesystem::path folder;

struct Request {
    long long callId=0,createdMs=0,expiresMs=0;
    std::wstring number,name,company;
};

inline long long nowMs(){
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Display text: no control characters, at most 80 characters.
inline std::wstring cleanText(std::wstring_view text){
    std::wstring out;
    for(wchar_t c:text){if(out.size()>=80)break;out+=(c<32||c==127)?L' ':c;}
    while(!out.empty()&&out.back()==L' ')out.pop_back();
    return out;
}

// Parses one request file's text. fileId is the <call_id> from the file name (0 = not checked).
// Returns nothing for anything malformed or already expired at nowMs.
inline std::optional<Request> parseRequest(std::wstring const& text,long long fileId,long long now){
    using namespace winrt::Windows::Data::Json;
    JsonObject o{nullptr};
    if(!JsonObject::TryParse(text,o)||!o)return std::nullopt;
    auto integer=[&](wchar_t const* key,long long& out){
        if(!o.HasKey(key))return false;
        auto v=o.Lookup(key);
        if(v.ValueType()!=JsonValueType::Number)return false;
        double d=v.GetNumber();
        if(!(d>=0&&d<=9007199254740991.0)||d!=static_cast<double>(static_cast<long long>(d)))return false;
        out=static_cast<long long>(d);return true;
    };
    auto string=[&](wchar_t const* key,std::wstring& out,bool required){
        if(!o.HasKey(key))return !required;
        auto v=o.Lookup(key);
        if(v.ValueType()==JsonValueType::Null)return !required;
        if(v.ValueType()!=JsonValueType::String)return false;
        out=v.GetString().c_str();return true;
    };
    Request r;
    if(!integer(L"call_id",r.callId)||r.callId<=0)return std::nullopt;
    if(fileId&&fileId!=r.callId)return std::nullopt;
    if(!string(L"number",r.number,true))return std::nullopt;
    if(!string(L"name",r.name,false)||!string(L"company",r.company,false))return std::nullopt;
    if(!integer(L"expires_ms",r.expiresMs)||r.expiresMs<=now)return std::nullopt;
    if(!integer(L"created_ms",r.createdMs))r.createdMs=0;
    // Only E.164 with digits after the plus is accepted; the dialer's own rules then apply.
    if(r.number.size()<2||r.number[0]!=L'+'||normalizeNumber(r.number)!=r.number)return std::nullopt;
    r.name=cleanText(r.name);r.company=cleanText(r.company);
    return r;
}

// Same subscriber number, ignoring formatting and a leading +1 / 1 on 11 digits.
inline std::wstring numberKey(std::wstring const& number){
    std::wstring d;for(wchar_t c:number)if(c>=L'0'&&c<=L'9')d+=c;
    if(d.size()==11&&d[0]==L'1')d.erase(0,1);
    return d;
}

inline bool selfTest(){
    const long long now=1700000000000;
    auto ok=parseRequest(LR"({"call_id":7,"number":"+12125550123","name":"Ann\nLee","company":"Acme","created_ms":1699999990000,"expires_ms":1700000600000})",7,now);
    bool good=ok&&ok->callId==7&&ok->number==L"+12125550123"&&ok->name==L"Ann Lee"&&ok->company==L"Acme"&&ok->expiresMs==1700000600000;
    bool noName=parseRequest(LR"({"call_id":8,"number":"+12125550123","expires_ms":1700000600000})",8,now).has_value();
    bool rejected=!parseRequest(LR"({"call_id":7,"number":"+12125550123","expires_ms":1699999999000})",7,now)   // expired
        &&!parseRequest(LR"({"call_id":7,"number":"212;555","expires_ms":1700000600000})",7,now)                 // bad number
        &&!parseRequest(LR"({"call_id":7,"number":"2125550123","expires_ms":1700000600000})",7,now)              // not E.164
        &&!parseRequest(LR"({"call_id":9,"number":"+12125550123","expires_ms":1700000600000})",7,now)            // name/id mismatch
        &&!parseRequest(LR"({"call_id":"7","number":"+12125550123","expires_ms":1700000600000})",7,now)          // id not a number
        &&!parseRequest(LR"({"call_id":7.5,"number":"+12125550123","expires_ms":1700000600000})",0,now)          // id not whole
        &&!parseRequest(LR"({"call_id":7,"number":"+12125550123"})",7,now)                                         // no expiry
        &&!parseRequest(L"not json",7,now)&&!parseRequest(L"[1,2]",7,now);
    bool same=numberKey(L"+1 (212) 555-0123")==numberKey(L"+12125550123")&&numberKey(L"2125550123")==numberKey(L"+12125550123")&&numberKey(L"+12125550124")!=numberKey(L"+12125550123");
    return good&&noName&&rejected&&same;
}

// ---- live state (UI thread only) ----
struct Active {
    Request request;
    std::filesystem::path file;
    bool dialed=false,dialPending=false;
    long long startedMs=0,connectedMs=0;
    winrt::Windows::ApplicationModel::Calls::PhoneCall call{nullptr};
    std::wstring callId;
    int missingTicks=0;
};
inline std::optional<Active> active;
inline long long lastAliveMs=0;

inline bool writeAtomically(std::filesystem::path const& target,std::string const& body){
    auto tmp=target;tmp+=L".tmp";
    {std::ofstream out(tmp,std::ios::binary|std::ios::trunc);if(!out)return false;out<<body;if(!out.good())return false;}
    if(MoveFileExW(tmp.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return true;
    std::error_code ec;std::filesystem::remove(tmp,ec);return false;
}

inline std::optional<std::wstring> readSmallFile(std::filesystem::path const& file){
    std::error_code ec;auto size=std::filesystem::file_size(file,ec);
    if(ec||size>16384)return std::nullopt;
    std::ifstream in(file,std::ios::binary);if(!in)return std::nullopt;
    std::string bytes((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
    if(bytes.size()>=3&&static_cast<unsigned char>(bytes[0])==0xEF&&static_cast<unsigned char>(bytes[1])==0xBB&&static_cast<unsigned char>(bytes[2])==0xBF)bytes.erase(0,3);
    if(bytes.empty())return std::wstring();
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),static_cast<int>(bytes.size()),nullptr,0);
    if(n<=0)return std::nullopt;
    std::wstring text(static_cast<size_t>(n),L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),static_cast<int>(bytes.size()),text.data(),n);
    return text;
}

// Packaged, Phone cannot create new folders under %LOCALAPPDATA% (MSIX write redirection:
// nothing appears on disk), so the CRM creates crm\requests and crm\results itself and Phone
// only writes into them. This covers an unpackaged run (--self-test, a plain exe start).
inline void prepareFolders(){
    CreateDirectoryW(folder.c_str(),nullptr);
    CreateDirectoryW((folder/L"requests").c_str(),nullptr);
    CreateDirectoryW((folder/L"results").c_str(),nullptr);
}

inline void finish(){
    if(!active)return;
    auto& a=*active;
    const long long ended=nowMs();
    const bool connected=a.connectedMs>0;
    const long long duration=connected&&ended>a.connectedMs?(ended-a.connectedMs)/1000:0;
    std::string json="{\"call_id\":"+std::to_string(a.request.callId)
        +",\"number\":\""+winrt::to_string(a.request.number)+"\""   // validated: '+' and digits only
        +",\"dialed\":"+(a.dialed?"true":"false")
        +",\"connected\":"+(connected?"true":"false")
        +",\"started_ms\":"+(a.dialed?std::to_string(a.startedMs):"null")
        +",\"connected_ms\":"+(connected?std::to_string(a.connectedMs):"null")
        +",\"ended_ms\":"+std::to_string(ended)
        +",\"duration_s\":"+std::to_string(duration)+"}\n";
    prepareFolders();
    bool written=writeAtomically(folder/L"results"/(std::to_wstring(a.request.callId)+L".json"),json);
    std::error_code ec;std::filesystem::remove(a.file,ec);
    log(written?L"CRM call result saved.":L"CRM call result could not be saved.");
    active.reset();
}

// Takes the oldest unexpired request; deletes expired and malformed ones.
inline void pickRequest(long long now){
    std::error_code ec;
    std::filesystem::directory_iterator it(folder/L"requests",ec),end;
    std::optional<Request> best;std::filesystem::path bestFile;
    for(;!ec&&it!=end;it.increment(ec)){
        auto const& path=it->path();
        auto stem=path.stem().wstring();
        if(path.extension()!=L".json"||stem.rfind(L"dial-",0)!=0)continue;   // .tmp files are still being written
        long long fileId=0;bool digits=stem.size()>5&&stem.size()<=20;
        for(size_t i=5;digits&&i<stem.size();++i){if(stem[i]<L'0'||stem[i]>L'9')digits=false;else fileId=fileId*10+(stem[i]-L'0');}
        std::optional<Request> r;
        if(digits)if(auto text=readSmallFile(path))r=parseRequest(*text,fileId,now);
        if(!r){std::error_code rm;std::filesystem::remove(path,rm);continue;}
        if(!best||r->createdMs<best->createdMs||(r->createdMs==best->createdMs&&r->callId<best->callId)){best=r;bestFile=path;}
    }
    if(!best)return;
    active=Active{};active->request=*best;active->file=bestFile;
    navigateTo(CallsTab);
    SetWindowTextW(numberBox,best->number.c_str());
    std::wstring line=L"CRM: "+(best->name.empty()?std::wstring(L"call request"):best->name);
    if(!best->company.empty())line+=L" at "+best->company;
    line+=L". Press Call when ready.";
    SetWindowTextW(statusText,line.c_str());
    log(L"CRM call request received.");
    blueDock::activate(window,blueDock::Launch::Standalone);
}

// Called by dial() with the normalized number the person is about to call.
inline void onDial(std::wstring const& number){
    if(!active)return;
    if(active->dialed){
        // Still tracking the earlier call; a dial while it was pending or lost ends that record.
        if(active->dialPending||!active->call)finish();
        return;
    }
    if(numberKey(number)!=numberKey(active->request.number)){active->dialed=false;finish();return;}
    active->dialed=true;active->dialPending=true;active->startedMs=nowMs();
}
// Called when the iPhone accepted the dial.
inline void onDialStarted(winrt::Windows::ApplicationModel::Calls::PhoneCall const& call){
    if(!active||!active->dialPending)return;
    active->dialPending=false;active->call=call;
    if(call){try{active->callId=call.CallId().c_str();}catch(...){}}
}

inline void tick(){
    const long long now=nowMs();
    if(now-lastAliveMs>=10000){
        prepareFolders();
        if(writeAtomically(folder/L"bluedial.alive",std::to_string(now)+"\n"))lastAliveMs=now;
    }
    if(!active){
        if(!busy&&calls.empty())pickRequest(now);
        return;
    }
    auto& a=*active;
    if(!a.dialed){
        std::error_code ec;
        if(!std::filesystem::exists(a.file,ec)){
            // Withdrawn by the CRM: no result, and the pre-filled number is cleared.
            wchar_t text[100]{};GetWindowTextW(numberBox,text,100);
            if(numberKey(text)==numberKey(a.request.number))SetWindowTextW(numberBox,L"");
            SetWindowTextW(statusText,L"CRM call request withdrawn.");
            log(L"CRM call request withdrawn.");active.reset();return;
        }
        if(now>=a.request.expiresMs){
            // Clear the stale number too: the CRM's checks (do-not-call, calling hours) were for then.
            wchar_t text[100]{};GetWindowTextW(numberBox,text,100);
            if(numberKey(text)==numberKey(a.request.number))SetWindowTextW(numberBox,L"");
            SetWindowTextW(statusText,L"CRM call request expired.");finish();
        }
        return;
    }
    if(a.dialPending){
        // The dial worker has finished without onDialStarted: the iPhone did not start the call.
        if(!busy)finish();
        return;
    }
    using winrt::Windows::ApplicationModel::Calls::PhoneCallStatus;
    auto talking=[](PhoneCallStatus s){return s==PhoneCallStatus::Talking||s==PhoneCallStatus::Held;};
    bool listed=false;
    for(auto const& c:calls){
        try{
            if(!a.callId.empty()&&std::wstring(c.CallId().c_str())!=a.callId)continue;
            listed=true;if(talking(c.Status())&&!a.connectedMs)a.connectedMs=now;break;
        }catch(...){}
    }
    if(a.call){
        try{
            auto s=a.call.Status();
            if(talking(s)&&!a.connectedMs)a.connectedMs=now;
            if(s==PhoneCallStatus::Ended||s==PhoneCallStatus::Lost){finish();return;}
        }catch(...){}
    }
    if(!activeLine){finish();return;}
    // The call list is refreshed every 2 s and drops ended calls; three ticks without it = ended.
    if(listed)a.missingTicks=0;
    else if(++a.missingTicks>=3)finish();
}
}
