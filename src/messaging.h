#pragma once
#include <ws2bth.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <cstdint>
#include <stdexcept>
#include <atomic>
#include <string_view>
#include "phone_services.h"

// Bluetooth MAP/OBEX client. No cloud, Phone Link DLLs or phone-side app.
namespace blueMessages {
using Bytes=std::vector<uint8_t>;
inline void ensureSockets(){static std::once_flag once;std::call_once(once,[]{WSADATA data{};if(WSAStartup(MAKEWORD(2,2),&data)!=0)throw std::runtime_error("Windows Bluetooth sockets could not start.");});}
struct Entry {
    std::wstring handle, from, to, subject, time, folder, senderName, recipientName;
    uint32_t attachmentSize=0;
    std::wstring messageType;
};
struct Page {
    std::vector<Entry> entries;
    uint32_t nextOffset = 0;
    bool hasMore = false;
    bool available = true;
};
class ResponseError : public std::runtime_error {
public:
    uint8_t code;
    ResponseError(uint8_t responseCode, std::string const& message)
        : std::runtime_error(message), code(responseCode) {}
    bool unsupportedFolder() const {
        return code == 0xc0 || code == 0xc1 || code == 0xc3 || code == 0xc4
            || code == 0xc5 || code == 0xc6 || code == 0xd1;
    }
};
inline void append(Bytes& into,Bytes const& data){into.insert(into.end(),data.begin(),data.end());}
inline Bytes header(uint8_t id,Bytes const& data){
    if(data.size()>65532)throw std::runtime_error("Bluetooth header too large.");
    auto n=data.size()+3;Bytes h{id,static_cast<uint8_t>(n>>8),static_cast<uint8_t>(n)};append(h,data);return h;
}
inline Bytes name(std::wstring const& value){Bytes b;for(auto c:value){b.push_back(static_cast<uint8_t>(c>>8));b.push_back(static_cast<uint8_t>(c));}b.push_back(0);b.push_back(0);return header(1,b);}
inline Bytes type(std::string const& value){Bytes b(value.begin(),value.end());b.push_back(0);return header(0x42,b);}
struct Headers {Bytes body;uint32_t connection=0;bool hasConnection=false;std::wstring objectName;};
inline Headers parse(Bytes const& data,size_t start=3){
    Headers result;
    while(start<data.size()){
        uint8_t id=data[start];size_t length=0,offset=start;
        switch(id&0xc0){
        case 0:case 0x40:
            if(data.size()-start<3)throw std::runtime_error("Incomplete Bluetooth message header.");
            length=(static_cast<size_t>(data[start+1])<<8)|data[start+2];offset+=3;
            if(length<3||length>data.size()-start)throw std::runtime_error("Invalid Bluetooth message header length.");break;
        case 0x80:length=2;offset+=1;break;
        default:length=5;offset+=1;break;
        }
        if(length>data.size()-start)throw std::runtime_error("Truncated Bluetooth message response.");
        size_t end=start+length;
        if(id==0x48||id==0x49)result.body.insert(result.body.end(),data.begin()+offset,data.begin()+end);
        if(id==0xcb){result.hasConnection=true;result.connection=0;for(size_t i=offset;i<end;++i)result.connection=(result.connection<<8)|data[i];}
        if(id==1){for(size_t i=offset;i+1<end;i+=2){wchar_t c=static_cast<wchar_t>((data[i]<<8)|data[i+1]);if(c)result.objectName+=c;}}
        start=end;
    }
    return result;
}
inline std::wstring attribute(winrt::Windows::Data::Xml::Dom::IXmlNode const& node,wchar_t const* key){auto v=node.Attributes().GetNamedItem(key);return v?v.InnerText().c_str():L"";}

inline std::string_view trimMimeSpace(std::string_view value) {
    auto first = value.find_first_not_of(" \t");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}
inline bool equalsAscii(std::string_view first, std::string_view second) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : int(c); };
    return first.size() == second.size() && std::equal(first.begin(), first.end(), second.begin(),
        [&](char a, char b) { return lower(a) == lower(b); });
}
inline std::string mimeField(std::string_view headers, std::string_view field) {
    std::string value;
    bool found = false;
    while (!headers.empty()) {
        auto end = headers.find('\n');
        auto line = headers.substr(0, end);
        if (line.empty()) break;
        if (line.front() == ' ' || line.front() == '\t') {
            if (found) { value.push_back(' '); value.append(trimMimeSpace(line)); }
        } else {
            if (found) break;
            auto colon = line.find(':');
            if (colon != line.npos && equalsAscii(line.substr(0, colon), field)) {
                found = true;
                value.assign(trimMimeSpace(line.substr(colon + 1)));
            }
        }
        if (end == headers.npos) break;
        headers.remove_prefix(end + 1);
    }
    return value;
}
inline std::string_view mimeBoundary(std::string_view contentType) {
    auto pos = contentType.find(';');
    while (pos != contentType.npos) {
        contentType.remove_prefix(pos + 1);
        pos = contentType.find(';');
        auto parameter = trimMimeSpace(contentType.substr(0, pos));
        auto equal = parameter.find('=');
        if (equal == parameter.npos || !equalsAscii(trimMimeSpace(parameter.substr(0, equal)), "boundary")) continue;
        auto value = trimMimeSpace(parameter.substr(equal + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value.remove_prefix(1);
            value.remove_suffix(1);
        }
        return value;
    }
    return {};
}
// MAP delivers MMS as MIME. Display its UTF-8 plain-text parts and omit media and attachments.
inline std::string mimePlainText(std::string_view entity, unsigned depth = 0) {
    if (depth > 8) return {};
    auto split = entity.find("\n\n");
    auto headers = entity.substr(0, split);
    auto contentType = mimeField(headers, "Content-Type");
    // Some handsets label bare text as MMS. Keep its paragraphs when there is no MIME envelope.
    if (!depth && contentType.empty() && mimeField(headers, "MIME-Version").empty()
        && mimeField(headers, "From").empty() && mimeField(headers, "Date").empty()
        && mimeField(headers, "Subject").empty() && mimeField(headers, "To").empty()) return std::string(entity);
    if (split == entity.npos) return {};
    auto body = entity.substr(split + 2);
    auto media = trimMimeSpace(std::string_view(contentType).substr(0, contentType.find(';')));
    auto disposition = mimeField(headers, "Content-Disposition");
    if (equalsAscii(trimMimeSpace(std::string_view(disposition).substr(0, disposition.find(';'))), "attachment")) return {};
    if (media.empty() || equalsAscii(media, "text/plain")) {
        auto encoding = mimeField(headers, "Content-Transfer-Encoding");
        if (encoding.empty() || equalsAscii(encoding, "8bit") || equalsAscii(encoding, "7bit")
            || equalsAscii(encoding, "binary")) return std::string(body);
        return {};
    }
    if (!equalsAscii(media.substr(0, 10), "multipart/")) return {};
    auto boundary = mimeBoundary(contentType);
    if (boundary.empty() || boundary.size() > 70) return {};
    auto marker = std::string("--") + std::string(boundary);
    auto endMarker = marker + "--";
    std::string result;
    size_t part = body.npos;
    for (size_t pos = 0; pos < body.size();) {
        auto end = body.find('\n', pos);
        auto line = body.substr(pos, end == body.npos ? body.npos : end - pos);
        auto last = line.find_last_not_of(" \t");
        if (last != line.npos) line = line.substr(0, last + 1);
        if (line == marker || line == endMarker) {
            if (part != body.npos && pos > part) {
                auto text = mimePlainText(body.substr(part, pos - part - 1), depth + 1);
                if (!text.empty()) {
                    if (!result.empty()) result.push_back('\n');
                    result += text;
                }
            }
            if (line == endMarker) break;
            part = end == body.npos ? body.npos : end + 1;
        }
        if (end == body.npos) break;
        pos = end + 1;
    }
    return result;
}
inline std::wstring messageBody(Bytes const& packet) {
    std::string source;
    source.reserve(packet.size());
    for (size_t i = 0; i < packet.size(); ++i) {
        if (packet[i] == '\r' && i + 1 < packet.size() && packet[i + 1] == '\n') continue;
        source.push_back(static_cast<char>(packet[i]));
    }
    std::string_view doc(source);
    constexpr std::string_view begin = "\nBEGIN:MSG\n";
    auto marker = doc.find(begin);
    if (marker == doc.npos) return {};
    auto start = marker + begin.size();
    // Read through the next full terminator line. MAP escapes matching lines inside the message.
    auto end = doc.find("\nEND:MSG", start);
    while (end != doc.npos && end + 8 < doc.size() && doc[end + 8] != '\n') end = doc.find("\nEND:MSG", end + 1);
    if (end == doc.npos || end == start) return {};
    auto content = doc.substr(start, end - start);
    std::string text;
    while (!content.empty()) {
        auto next = content.find('\n');
        auto line = content.substr(0, next);
        auto slashes = line.find_first_not_of('/');
        if (slashes != line.npos && slashes && line.substr(slashes, 7) == "END:MSG") line.remove_prefix(1);
        text.append(line);
        if (next == content.npos) break;
        text.push_back('\n');
        content.remove_prefix(next + 1);
    }
    auto type = mimeField(doc.substr(0, marker), "TYPE");
    if (equalsAscii(type, "MMS") || equalsAscii(type, "EMAIL")) text = mimePlainText(text);
    if (text.empty()) return {};
    std::string windowsText;
    windowsText.reserve(text.size());
    for (char c : text) {
        if (c == '\n') windowsText.push_back('\r');
        windowsText.push_back(c);
    }
    return std::wstring(winrt::to_hstring(windowsText));
}
} // namespace blueMessages
#include "phonebook.h"
#include "message_media.h"
namespace blueMessages {
class Notifications {
    SOCKET server=INVALID_SOCKET;std::thread receiver;std::atomic<bool> stop{false};
    GUID serviceId{0x00001133,0,0x1000,{0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
    SOCKADDR_BTH local{};CSADDR_INFO address{};WSAQUERYSETW query{};bool advertised=false;
    ULONG sdpVersion=BTH_SDP_VERSION;HANDLE recordHandle=nullptr;Bytes recordStorage;BLOB blob{};
    static bool receive(SOCKET s,uint8_t* output,size_t count){while(count){int n=recv(s,reinterpret_cast<char*>(output),static_cast<int>(count),0);if(n<=0)return false;output+=n;count-=n;}return true;}
public:
    std::atomic<unsigned> events{0};
    Notifications(){
        ensureSockets();server=socket(AF_BTH,SOCK_STREAM,BTHPROTO_RFCOMM);if(server==INVALID_SOCKET)throw std::runtime_error("Could not start message notifications.");
        ULONG protectedLink=TRUE;setsockopt(server,SOL_RFCOMM,SO_BTH_AUTHENTICATE,reinterpret_cast<char*>(&protectedLink),sizeof(protectedLink));setsockopt(server,SOL_RFCOMM,SO_BTH_ENCRYPT,reinterpret_cast<char*>(&protectedLink),sizeof(protectedLink));
        local.addressFamily=AF_BTH;local.port=BT_PORT_ANY;
        if(bind(server,reinterpret_cast<sockaddr*>(&local),sizeof(local))!=0){closesocket(server);throw std::runtime_error("Could not bind Bluetooth message notifications.");}
        int length=sizeof(local);getsockname(server,reinterpret_cast<sockaddr*>(&local),&length);listen(server,2);
        address.LocalAddr.lpSockaddr=reinterpret_cast<sockaddr*>(&local);address.LocalAddr.iSockaddrLength=sizeof(local);address.iSocketType=SOCK_STREAM;address.iProtocol=BTHPROTO_RFCOMM;
        query.dwSize=sizeof(query);query.lpszServiceInstanceName=const_cast<wchar_t*>(L"Phone Messages");query.lpServiceClassId=&serviceId;query.dwNameSpace=NS_BTH;query.dwNumberOfCsAddrs=1;query.lpcsaBuffer=&address;
        Bytes attributes={
            9,0,1,0x35,3,0x19,0x11,0x33,
            9,0,4,0x35,17,0x35,3,0x19,1,0,0x35,5,0x19,0,3,8,static_cast<uint8_t>(local.port),0x35,3,0x19,0,8,
            9,0,5,0x35,3,0x19,0x10,2,
            9,0,9,0x35,8,0x35,6,0x19,0x11,0x34,9,1,4,
            9,3,0x17,0x0a,0,8,0,0x0f};
        Bytes record{0x35,static_cast<uint8_t>(attributes.size())};append(record,attributes);
        recordStorage.resize(sizeof(BTH_SET_SERVICE)+record.size());auto registration=reinterpret_cast<BTH_SET_SERVICE*>(recordStorage.data());
        registration->pSdpVersion=&sdpVersion;registration->pRecordHandle=&recordHandle;registration->ulRecordLength=static_cast<ULONG>(record.size());std::copy(record.begin(),record.end(),registration->pRecord);
        blob.cbSize=static_cast<ULONG>(recordStorage.size());blob.pBlobData=recordStorage.data();query.lpBlob=&blob;
        if(WSASetServiceW(&query,RNRSERVICE_REGISTER,0)!=0){int error=WSAGetLastError();closesocket(server);throw std::runtime_error("Could not advertise iPhone message notifications: "+std::to_string(error));}advertised=true;
        receiver=std::thread([this]{
            while(!stop){fd_set ready;FD_ZERO(&ready);FD_SET(server,&ready);timeval timeout{1,0};if(select(0,&ready,nullptr,nullptr,&timeout)<=0)continue;
                SOCKET peer=accept(server,nullptr,nullptr);if(peer==INVALID_SOCKET)continue;DWORD milliseconds=3000;setsockopt(peer,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&milliseconds),sizeof(milliseconds));
                while(!stop){fd_set readable;FD_ZERO(&readable);FD_SET(peer,&readable);timeval idle{1,0};if(select(0,&readable,nullptr,nullptr,&idle)<=0)continue;
                    Bytes packet(3);if(!receive(peer,packet.data(),3))break;size_t size=(static_cast<size_t>(packet[1])<<8)|packet[2];if(size<3||size>65535)break;packet.resize(size);if(!receive(peer,packet.data()+3,size-3))break;
                    Bytes payload;uint8_t code=0xa0;
                    if(packet[0]==0x80){payload={0x10,0,0xff,0xff,0xcb,0,0,0,1};append(payload,header(0x4a,{0xbb,0x58,0x2b,0x41,0x42,0x0c,0x11,0xdb,0xb0,0xde,0x08,0,0x20,0x0c,0x9a,0x66}));}
                    else if(packet[0]==2){code=0x90;}
                    else if(packet[0]==0x82){++events;}
                    else if(packet[0]!=0x81){code=0xc0;}
                    auto responseSize=payload.size()+3;Bytes response{code,static_cast<uint8_t>(responseSize>>8),static_cast<uint8_t>(responseSize)};append(response,payload);
                    size_t sent=0;while(sent<response.size()){int n=::send(peer,reinterpret_cast<char*>(response.data()+sent),static_cast<int>(response.size()-sent),0);if(n<=0)break;sent+=n;}
                    if(packet[0]==0x81||sent<response.size())break;
                }closesocket(peer);
            }
        });
    }
    ~Notifications(){stop=true;if(advertised)WSASetServiceW(&query,RNRSERVICE_DELETE,0);if(server!=INVALID_SOCKET)closesocket(server);if(receiver.joinable())receiver.join();}
};
class Client {
    SOCKET sock=INVALID_SOCKET;uint32_t connectionId=0;bool hasId=false,sessionConnected=false;size_t mtu=1024;
    bool book=false, canUploadMms=false;
    void receiveAll(uint8_t* out,size_t count){while(count){int n=recv(sock,reinterpret_cast<char*>(out),static_cast<int>(count),0);if(n<=0)throw std::runtime_error("The Bluetooth connection closed or timed out. Keep the phone nearby and reconnect.");out+=n;count-=n;}}
    Bytes exchange(uint8_t opcode,Bytes const& payload){
        size_t size=payload.size()+3;if(size>65535)throw std::runtime_error("Bluetooth packet too large.");
        Bytes packet{opcode,static_cast<uint8_t>(size>>8),static_cast<uint8_t>(size)};append(packet,payload);
        size_t offset=0;while(offset<packet.size()){int n=::send(sock,reinterpret_cast<char const*>(packet.data()+offset),static_cast<int>(packet.size()-offset),0);if(n<=0)throw std::runtime_error("Could not write to the phone over Bluetooth.");offset+=n;}
        Bytes response(3);receiveAll(response.data(),3);size_t length=(static_cast<size_t>(response[1])<<8)|response[2];
        if(length<3)throw std::runtime_error("Invalid iPhone message response.");response.resize(length);receiveAll(response.data()+3,length-3);
        if(response[0]!=0xa0&&response[0]!=0x90){
            if(response[0]==0xc3||response[0]==0xc1)throw ResponseError(response[0],book?"The iPhone denied contact access. Enable Sync Contacts in its Bluetooth settings for this PC, then reconnect.":"The iPhone denied message access. Check Show Notifications for this PC and reconnect Bluetooth.");
            char code[12];sprintf_s(code,"0x%02X",response[0]);throw ResponseError(response[0],std::string("iPhone messaging returned ")+code+". Check Bluetooth message permissions and retry.");
        }
        return response;
    }
    Bytes connection()const {if(!hasId)return {};return {0xcb,static_cast<uint8_t>(connectionId>>24),static_cast<uint8_t>(connectionId>>16),static_cast<uint8_t>(connectionId>>8),static_cast<uint8_t>(connectionId)};}
    Bytes get(Bytes const& headers,size_t byteLimit=4*1024*1024){
        Bytes request=connection();append(request,headers);auto response=exchange(0x83,request);Bytes result;
        for(int count=0;;++count){auto h=parse(response);if(h.body.size()>byteLimit-result.size())throw std::runtime_error("The Bluetooth download exceeds the supported size.");append(result,h.body);if(response[0]==0xa0)break;if(count>65535 || (count>4 && h.body.empty()))throw std::runtime_error("iPhone message transfer did not finish.");response=exchange(0x83,connection());}return result;
    }
    void path(std::wstring const& folder){Bytes request{2,0};append(request,connection());append(request,folder.empty()?header(1,{}):name(folder));try{exchange(0x85,request);}catch(std::exception const& e){throw std::runtime_error("Folder "+winrt::to_string(folder)+": "+e.what());}}
public:
    Client()=default;Client(Client const&)=delete;Client& operator=(Client const&)=delete;
    ~Client(){if(sock!=INVALID_SOCKET){if(sessionConnected){try{exchange(0x81,connection());}catch(...){}}closesocket(sock);}}
private:
    void openProfile(std::wstring const& phoneName,bool phonebook){
        book=phonebook;
        ensureSockets();
        BTH_ADDR address=pairedAddress(phoneName);
        unsigned service=book?0x112f:0x1132;
        sock=socket(AF_BTH,SOCK_STREAM,BTHPROTO_RFCOMM);if(sock==INVALID_SOCKET)throw std::runtime_error("Windows could not create a Bluetooth messaging socket.");
        ULONG yes=TRUE;setsockopt(sock,SOL_RFCOMM,SO_BTH_AUTHENTICATE,reinterpret_cast<char*>(&yes),sizeof(yes));setsockopt(sock,SOL_RFCOMM,SO_BTH_ENCRYPT,reinterpret_cast<char*>(&yes),sizeof(yes));
        DWORD timeout=10000;setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));setsockopt(sock,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        SOCKADDR_BTH target{};target.addressFamily=AF_BTH;target.btAddr=address;target.serviceClassId={service,0,0x1000,{0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
        u_long nonblocking=1;ioctlsocket(sock,FIONBIO,&nonblocking);
        int connected=::connect(sock,reinterpret_cast<sockaddr*>(&target),sizeof(target));
        if(connected==SOCKET_ERROR){
            int error=WSAGetLastError();if(error!=WSAEWOULDBLOCK&&error!=WSAEINPROGRESS)throw std::runtime_error("The phone service is unavailable (Bluetooth error "+std::to_string(error)+"). Check Bluetooth sharing permissions for this PC.");
            fd_set writable,failed;FD_ZERO(&writable);FD_ZERO(&failed);FD_SET(sock,&writable);FD_SET(sock,&failed);timeval wait{12,0};
            if(select(0,nullptr,&writable,&failed,&wait)<=0)throw std::runtime_error("Timed out connecting to the iPhone Bluetooth service. Unlock the phone and retry.");
            int socketError=0;int len=sizeof(socketError);getsockopt(sock,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&socketError),&len);
            if(socketError)throw std::runtime_error("The iPhone Bluetooth service refused the connection (Bluetooth error "+std::to_string(socketError)+"). Another messaging app may be using it.");
        }
        nonblocking=0;ioctlsocket(sock,FIONBIO,&nonblocking);
        Bytes payload{0x10,0,0xff,0xff};
        if(book){
            append(payload,header(0x46,{0x79,0x61,0x35,0xf0,0xf0,0xc5,0x11,0xd8,0x09,0x66,0x08,0,0x20,0x0c,0x9a,0x66}));
        }else{
            append(payload,header(0x46,{0xbb,0x58,0x2b,0x40,0x42,0x0c,0x11,0xdb,0xb0,0xde,0x08,0,0x20,0x0c,0x9a,0x66}));
            append(payload,header(0x4c,{0x29,4,0,0,0,0x0f}));
        }
        auto response=exchange(0x80,payload);if(response.size()<7)throw std::runtime_error("Invalid iPhone messaging greeting.");
        mtu=std::max<size_t>(255,(static_cast<size_t>(response[5])<<8)|response[6]);auto h=parse(response,7);hasId=h.hasConnection;connectionId=h.connection;
        sessionConnected=true;
        if(!book){
            path(L"");path(L"telecom");path(L"msg");
            SOCKADDR_BTH actual{};int size=sizeof(actual);
            if(getpeername(sock,reinterpret_cast<sockaddr*>(&actual),&size)==0 && actual.btAddr==address){
                for(auto const& record:serviceRecords(address,service))
                    if(record.channel && record.channel==actual.port)canUploadMms=record.mmsUpload();
            }
        }
    }
private:
    std::vector<Entry> listRange(std::wstring const& folder, uint16_t offset, uint16_t count) {
        Bytes request = type("x-bt/MAP-msg-listing");
        append(request, name(folder));
        append(request, header(0x4c, {
            0x01, 2, static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count),
            0x02, 2, static_cast<uint8_t>(offset >> 8), static_cast<uint8_t>(offset),
            0x10, 4, 0, 0, 0xff, 0xff
        }));
        auto body = get(request);
        std::vector<Entry> result;
        if (body.empty()) return result;
        winrt::Windows::Data::Xml::Dom::XmlDocument doc;
        doc.LoadXml(winrt::to_hstring(std::string(body.begin(), body.end())));
        for (auto const& node : doc.GetElementsByTagName(L"msg")) {
            auto handle = attribute(node, L"handle");
            if (handle.empty()) throw std::runtime_error("The iPhone returned a message without an identifier.");
            result.push_back({std::move(handle), attribute(node, L"sender_addressing"),
                attribute(node, L"recipient_addressing"), attribute(node, L"subject"),
                attribute(node, L"datetime"), folder, attribute(node, L"sender_name"),
                attribute(node, L"recipient_name"),0,attribute(node,L"type")});
            auto size=attribute(node,L"attachment_size");
            if(!size.empty() && size.find_first_not_of(L"0123456789")==size.npos)
                result.back().attachmentSize=static_cast<uint32_t>(std::min<unsigned long long>(UINT32_MAX,_wcstoui64(size.c_str(),nullptr,10)));
        }
        return result;
    }
public:
    void open(std::wstring const& phoneName){openProfile(phoneName,false);}
    bool canSendAttachments() const {return canUploadMms;}
    std::vector<Contact> contacts(std::wstring const& phoneName){
        openProfile(phoneName,true);
        std::vector<Contact> result;Bytes previous;
        constexpr unsigned count=512;
        for(uint32_t offset=0;offset<=UINT16_MAX;){
            Bytes req=type("x-bt/phonebook");append(req,name(L"telecom/pb.vcf"));
            append(req,header(0x4c,{4,2,count>>8,count&255,5,2,static_cast<uint8_t>(offset>>8),static_cast<uint8_t>(offset),
                                    6,8,0,0,0,0,0,0,0,0x87,7,1,1}));
            Bytes bytes;
            try{bytes=get(req);}catch(ResponseError const& e){if(offset && (e.code==0xc0||e.code==0xc4))break;throw;}
            if(bytes.empty() || (!previous.empty() && bytes==previous))break;
            auto page=parsePhonebook(bytes); if(!page.cards)break;
            result.insert(result.end(),page.contacts.begin(),page.contacts.end());
            offset+=page.cards;previous=std::move(bytes);

        }
        return result;
    }
    Page listPage(std::wstring const& folder, uint16_t offset = 0, uint16_t limit = 24) {
        if (limit == 0) throw std::invalid_argument("A message page needs at least one entry.");
        Page page;
        page.nextOffset = offset;
        auto requested = static_cast<uint16_t>(std::min<uint32_t>(UINT16_MAX, uint32_t(limit) + 1));
        try {
            page.entries = listRange(folder, offset, requested);
        } catch (ResponseError const& error) {
            if (offset && (error.code == 0xc0 || error.code == 0xc4)) return page;
            if (folder == L"sent" && error.unsupportedFolder()) {
                page.available = false;
                return page;
            }
            throw;
        }
        page.hasMore = page.entries.size() > limit;
        if (page.hasMore) page.entries.resize(limit);
        page.nextOffset += static_cast<uint32_t>(page.entries.size());
        if (page.nextOffset > UINT16_MAX || page.entries.empty()) {
            page.hasMore = false;
            return page;
        }
        if (!page.hasMore) {
            // Some phones impose their own page size. Check the next offset before reporting the end.
            try {
                auto next = listRange(folder, static_cast<uint16_t>(page.nextOffset), 1);
                if (!next.empty()) page.hasMore = std::none_of(page.entries.begin(), page.entries.end(),
                    [&](Entry const& entry) { return entry.handle == next.front().handle; });
            } catch (ResponseError const& error) {
                // The current page succeeded. A phone may deny the next range instead of returning an empty list.
                if (!error.unsupportedFolder()) throw;
            }
        }
        return page;
    }
    std::vector<Entry> list(std::wstring const& folder = L"inbox") {
        return listRange(folder, 0, 30);
    }
    bool enableNotifications(){
        try{Bytes request=connection();append(request,type("x-bt/MAP-NotificationRegistration"));append(request,header(0x4c,{0x0e,1,1}));auto response=exchange(0x82,request);return response[0]==0xa0;}catch(...){return false;}
    }
    std::wstring read(std::wstring const& handle){
        Bytes request=type("x-bt/message");append(request,name(handle));append(request,header(0x4c,{0x0a,1,0,0x14,1,1}));auto body=get(request);
        return messageBody(body);
    }
    std::vector<Attachment> readAttachments(std::wstring const& handle){
        Bytes request=type("x-bt/message");append(request,name(handle));
        append(request,header(0x4c,{0x0a,1,1,0x14,1,1}));
        return attachmentsFromMessage(get(request,12*1024*1024));
    }
    std::wstring sendAttachment(std::wstring const& recipient,std::wstring const& caption,Attachment const& file){
        if(!canSendAttachments())throw std::runtime_error("This phone does not advertise attachment sending over Bluetooth.");
        return push(outgoingMms(recipient,caption,file));
    }
    std::wstring send(std::wstring const& recipient,std::wstring const& message){
        auto text=winrt::to_string(message),phone=winrt::to_string(recipient);
        if(text.empty()||text.size()>16000||phone.empty()||phone.find_first_not_of("+0123456789")!=std::string::npos)throw std::runtime_error("Enter a valid phone number and a message under 16,000 UTF-8 bytes.");
        if(text.find("END:MSG")!=std::string::npos)throw std::runtime_error("The message contains a reserved Bluetooth marker.");
        std::string content="BEGIN:MSG\r\n"+text+"\r\nEND:MSG\r\n";
        std::string bmessage="BEGIN:BMSG\r\nVERSION:1.0\r\nSTATUS:UNREAD\r\nTYPE:SMS_GSM\r\nFOLDER:telecom/msg/outbox\r\nBEGIN:BENV\r\nBEGIN:VCARD\r\nVERSION:2.1\r\nN:\r\nTEL:"+phone+"\r\nEND:VCARD\r\nBEGIN:BBODY\r\nCHARSET:UTF-8\r\nLENGTH:"+std::to_string(content.size())+"\r\n"+content+"END:BBODY\r\nEND:BENV\r\nEND:BMSG\r\n";
        return push(bmessage);
    }
private:
    std::wstring push(std::string const& bmessage){
        Bytes meta=type("x-bt/message");append(meta,name(L"outbox"));append(meta,header(0x4c,{0x0b,1,0,0x0c,1,1,0x14,1,1}));size_t offset=0;
        while(offset<bmessage.size()){
            Bytes request=connection();if(offset==0)append(request,meta);
            if(request.size()+6>=mtu)throw std::runtime_error("iPhone packet size is too small for sending.");
            size_t n=std::min(bmessage.size()-offset,mtu-request.size()-6);bool last=offset+n==bmessage.size();
            Bytes body(bmessage.begin()+offset,bmessage.begin()+offset+n);append(request,header(last?0x49:0x48,body));auto response=exchange(last?0x82:0x02,request);offset+=n;
            if(!last && response[0]!=0x90)throw std::runtime_error("The iPhone ended the upload before receiving the whole message.");
            if(last){if(response[0]!=0xa0)throw std::runtime_error("The iPhone did not confirm accepting the message.");return parse(response).objectName;}
        }
        throw std::runtime_error("The iPhone did not accept the message.");
    }
};
inline std::vector<Contact> readContacts(std::wstring const& phoneName){Client book;return book.contacts(phoneName);}
inline bool selfTest(){
    auto h=parse({0xa0,0,11,0xcb,0,0,0,7,0x49,0,3});if(!h.hasConnection||h.connection!=7)return false;
    try{parse({0xa0,0,6,0x49,0,2});return false;}catch(std::runtime_error const&){}
    std::string sms="BEGIN:BMSG\r\nTYPE:SMS_GSM\r\nBEGIN:MSG\r\nOne\r\n//END:MSG\r\nThree\r\nEND:MSG\r\nEND:BMSG\r\n";
    if(messageBody(Bytes(sms.begin(),sms.end()))!=L"One\r\n/END:MSG\r\nThree")return false;
    std::string mms="BEGIN:BMSG\nTYPE:MMS\nBEGIN:MSG\nContent-Type: multipart/mixed;\n boundary=\"Parts\"\n\n--Parts\nContent-Type: image/jpeg\n\npicture\n--Parts\nContent-Type: text/plain; charset=utf-8\n\nA caption\n--Parts--\nEND:MSG\nEND:BMSG\n";
    if(messageBody(Bytes(mms.begin(),mms.end()))!=L"A caption")return false;
    Attachment file{L"test.png",L"image/png",{0,1,13,10,255,37}};
    auto uploaded=outgoingMms(L"+12025550123",L"A caption",file);
    auto parts=attachmentsFromMessage(Bytes(uploaded.begin(),uploaded.end()));
    if(parts.size()!=1||parts.front().name!=file.name||parts.front().data!=file.data)return false;
    if(messageBody(Bytes(uploaded.begin(),uploaded.end()))!=L"A caption")return false;
    auto card=std::string("BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Synthetic\\, Con\r\n tact\r\nitem1.TEL;TYPE=CELL:tel:+12025550123\r\nTEL:2025550199\r\nEND:VCARD\r\n");
    auto book=parsePhonebook(Bytes(card.begin(),card.end()));
    if(book.cards!=1||book.contacts.size()!=2||book.contacts.front().name!=L"Synthetic, Contact"||book.contacts.front().number!=L"+12025550123")return false;
    if(safeAttachmentName(L"..\\..\\NUL.txt")!=L"_NUL.txt")return false;
    if(!ServiceRecord{2,8,8}.mmsUpload()||ServiceRecord{2,2,8}.mmsUpload()||ServiceRecord{2,8,0}.mmsUpload())return false;
    return name(L"A")==Bytes({1,0,7,0,65,0,0});
}
}
