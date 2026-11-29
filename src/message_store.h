#pragma once
#include <wincrypt.h>
#include <iomanip>
#include <set>
#pragma comment(lib, "crypt32.lib")

namespace messageStore {
using blueMessages::Entry;
using Strings = std::map<std::wstring, std::wstring>;
struct History {
    std::map<std::wstring, Entry> messages;
    Strings bodies;
};

inline std::wstring trim(std::wstring value) {
    auto start=value.find_first_not_of(L" \t\r\n");
    return start==value.npos ? L"" : value.substr(start,value.find_last_not_of(L" \t\r\n")-start+1);
}
inline std::wstring peer(Entry const& e) { return trim(e.folder==L"sent" ? e.to : e.from); }
inline std::wstring key(Entry const& e) {
    auto address=peer(e);
    if(address.empty()) return L"unknown/"+e.handle;
    auto number=normalizeNumber(address);
    if(!number.empty()){
        if(number.size()==10 && number.front()!=L'+')number=L"+1"+number;
        if(number.size()==11 && number.front()==L'1')number=L"+"+number;
        return L"tel/"+number;
    }
    std::transform(address.begin(),address.end(),address.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
    return L"address/"+address;
}
inline std::wstring profile(std::wstring const& device) {
    unsigned long long hash=14695981039346656037ULL;
    for(wchar_t ch:device){hash^=ch;hash*=1099511628211ULL;}
    std::wostringstream out;out<<std::hex<<hash;return out.str();
}

// Length-prefixed UTF-8 keeps multiline bodies, emoji and arbitrary contact labels intact.
struct Writer {
    std::vector<BYTE> bytes;
    void word(uint32_t value){for(int s=0;s<32;s+=8)bytes.push_back(static_cast<BYTE>(value>>s));}
    void string(std::wstring const& value) {
        auto encoded=winrt::to_string(value);
        word(static_cast<uint32_t>(encoded.size()));bytes.insert(bytes.end(),encoded.begin(),encoded.end());
    }
};
struct Reader {
    std::vector<BYTE> const& bytes;size_t offset=0;
    void need(size_t count) const {if(count>bytes.size()-offset)throw std::runtime_error("Saved message data is incomplete.");}
    uint32_t word(){need(4);uint32_t value=0;for(int s=0;s<32;s+=8)value|=static_cast<uint32_t>(bytes[offset++])<<s;return value;}
    std::wstring string(){auto len=word();need(len);auto start=offset;offset+=len;return winrt::to_hstring(std::string_view(reinterpret_cast<char const*>(bytes.data()+start),len)).c_str();}
};
inline std::vector<BYTE> protect(std::vector<BYTE> const& bytes,bool encrypt) {
    DATA_BLOB input{static_cast<DWORD>(bytes.size()),const_cast<BYTE*>(bytes.data())},output{};
    BOOL ok=encrypt ? CryptProtectData(&input,L"BlueDial",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)
                    : CryptUnprotectData(&input,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output);
    if(!ok)throw std::runtime_error("Windows could not open or secure your saved Phone data.");
    std::vector<BYTE> result(output.pbData,output.pbData+output.cbData);
    SecureZeroMemory(output.pbData,output.cbData);LocalFree(output.pbData);return result;
}
inline void save(std::filesystem::path const& path,Writer const& writer) {
    if(writer.bytes.size()>64*1024*1024)throw std::runtime_error("Saved message history has reached its 64 MB limit.");
    auto encrypted=protect(writer.bytes,true);auto temp=path;temp+=L".tmp";
    std::ofstream out(temp,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<char const*>(encrypted.data()),encrypted.size());out.close();
    if(!out || !MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Windows could not save the Phone data file.");
}
inline std::vector<BYTE> load(std::filesystem::path const& path) {
    std::ifstream in(path,std::ios::binary|std::ios::ate);auto size=in.tellg();
    if(size<=0 || size>65*1024*1024)throw std::runtime_error("The saved Phone file could not be read.");
    std::vector<BYTE> encrypted(static_cast<size_t>(size));in.seekg(0);
    if(!in.read(reinterpret_cast<char*>(encrypted.data()),size))throw std::runtime_error("The saved Phone file is incomplete.");
    return protect(encrypted,false);
}
inline void saveNames(std::filesystem::path const& path,Strings const& names) {
    Writer w;w.word(1);w.word(static_cast<uint32_t>(names.size()));
    for(auto const& [key,name]:names){w.string(key);w.string(name);}save(path,w);
}
inline Strings loadNames(std::filesystem::path const& path) {
    auto bytes=load(path);Reader r{bytes};Strings result;
    if(r.word()!=1)throw std::runtime_error("Unknown contact name file version.");
    for(auto count=r.word();count;--count){auto key=r.string();result.emplace(key,r.string());}
    return result;
}
inline void saveHistory(std::filesystem::path const& path,History const& history) {
    auto live=std::count_if(history.messages.begin(),history.messages.end(),[](auto const& row){return row.first.compare(0,7,L"backup/")!=0;});
    Writer w;w.word(2);w.word(static_cast<uint32_t>(live));
    for(auto const& [handle,e]:history.messages){
        if(handle.compare(0,7,L"backup/")==0)continue;
        for(auto field:{&e.handle,&e.from,&e.to,&e.subject,&e.time,&e.folder,&e.senderName,&e.recipientName})w.string(*field);
        w.word(e.attachmentSize);w.string(e.messageType);
        auto body=history.bodies.find(handle);w.word(body!=history.bodies.end());if(body!=history.bodies.end())w.string(body->second);
    }
    save(path,w);
}
inline History loadHistory(std::filesystem::path const& path) {
    auto bytes=load(path);Reader r{bytes};History result;
    auto version=r.word();if(version!=1&&version!=2)throw std::runtime_error("Unknown saved history version.");
    for(auto count=r.word();count;--count){
        Entry e;for(auto field:{&e.handle,&e.from,&e.to,&e.subject,&e.time,&e.folder,&e.senderName,&e.recipientName})*field=r.string();
        if(version>=2){e.attachmentSize=r.word();e.messageType=r.string();}
        if(r.word())result.bodies[e.handle]=r.string();result.messages.emplace(e.handle,e);
    }
    return result;
}

inline bool selfTest() {
    namespace fs=std::filesystem;
    Entry received{L"sample-01",L"(212) 555-0148",L"",L"Short preview",L"20260701T121000",L"inbox",L"Phone contact",L""};
    Entry sent{L"sample-02",L"",L"+12125550148",L"Reply",L"20260701T121100",L"sent",L"",L"Phone contact"};
    auto contact=key(received);
    if(contact!=L"tel/+12125550148" || key(sent)!=contact) return false;
    auto first=profile(L"synthetic-device-A"),second=profile(L"synthetic-device-B");
    if(first==second || first!=profile(L"synthetic-device-A")) return false;

    std::error_code err;
    auto temp=fs::temp_directory_path(err);
    if(err) return false;
    auto dir=temp/(L"BlueDial-selftest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    fs::path namesA=dir/(L"names-"+first+L".dat"), namesB=dir/(L"names-"+second+L".dat");
    fs::path historyA=dir/(L"history-"+first+L".dat"), historyB=dir/(L"history-"+second+L".dat");
    if(!fs::create_directory(dir,err)) return false;
    bool passed=false;
    try {
        Strings aliasesA{{contact,L"Example \u2605"}},aliasesB{{contact,L"Second label"}};
        saveNames(namesA,aliasesA);
        saveNames(namesB,aliasesB);
        History a,b;
        a.messages.emplace(received.handle,received);
        a.messages.emplace(sent.handle,sent);
        a.bodies[received.handle]=L"Synthetic multiline message\r\nSecond line \U0001F642\nFinal line.";
        b.messages.emplace(received.handle,received);
        b.bodies[received.handle]=L"Different phone, same sample handle.";
        saveHistory(historyA,a);
        saveHistory(historyB,b);
        auto restored=loadHistory(historyA),other=loadHistory(historyB);
        auto const& entry=restored.messages.at(received.handle);
        passed=loadNames(namesA)==aliasesA && loadNames(namesB)==aliasesB &&
            restored.bodies==a.bodies && other.bodies==b.bodies &&
            restored.messages.size()==2 && other.messages.size()==1 &&
            entry.handle==received.handle && entry.from==received.from && entry.to==received.to &&
            entry.subject==received.subject && entry.time==received.time && entry.folder==received.folder &&
            entry.senderName==received.senderName && entry.recipientName==received.recipientName &&
            key(restored.messages.at(sent.handle))==contact;
    } catch(...) { passed=false; }
    for(auto const& path:{namesA,namesB,historyA,historyB}) {
        fs::remove(path,err);
        if(err) passed=false;
        auto pending=path; pending+=L".tmp";
        fs::remove(pending,err);
        if(err) passed=false;
    }
    return fs::remove(dir,err) && !err && passed;
}
inline std::wstring mapTimeNow(){
    SYSTEMTIME t{};GetLocalTime(&t);wchar_t value[32];swprintf_s(value,L"%04u%02u%02uT%02u%02u%02u",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);return value;
}
inline std::wstring timeLabel(std::wstring const& value) {
    if(value.size()<15 || value[8]!=L'T')return {};
    auto field=[&](size_t offset,size_t len){return static_cast<WORD>(_wtoi(value.substr(offset,len).c_str()));};
    SYSTEMTIME t{};t.wYear=field(0,4);t.wMonth=field(4,2);t.wDay=field(6,2);t.wHour=field(9,2);t.wMinute=field(11,2);t.wSecond=field(13,2);
    if(value.size()>15 && value[15]==L'Z'){SYSTEMTIME local{};if(SystemTimeToTzSpecificLocalTime(nullptr,&t,&local))t=local;}
    wchar_t date[90]{},time[80]{};SYSTEMTIME now{};GetLocalTime(&now);
    if(!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT,0,&t,t.wYear==now.wYear?L"MMM d":L"MMM d, yyyy",date,90,nullptr)
       || !GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,TIME_NOSECONDS,&t,nullptr,time,80))return {};
    return std::wstring(date)+L"  "+time;
}
}
