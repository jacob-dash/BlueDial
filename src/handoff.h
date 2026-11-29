#pragma once
#include "pointer.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <thread>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <vector>
#include <array>
#include <algorithm>
#include <charconv>
#include <string_view>
#include <cctype>
#include "vendor/qrcode/qrcodegen.hpp"
#pragma comment(lib,"iphlpapi.lib")
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"ws2_32.lib")
#pragma comment(lib,"dwmapi.lib")

namespace blueHandoff {
namespace detail {
using Clock=std::chrono::steady_clock;
constexpr size_t MaxFile=64ULL*1024*1024;
constexpr auto Lifetime=std::chrono::minutes(5);
struct Socket {
    SOCKET handle=INVALID_SOCKET;
    Socket()=default;explicit Socket(SOCKET value):handle(value){}
    Socket(Socket const&)=delete;Socket& operator=(Socket const&)=delete;
    ~Socket(){if(handle!=INVALID_SOCKET)closesocket(handle);}
};
struct Lan {uint32_t ip=0,mask=0;};
inline bool privateIp(uint32_t ip){
    return (ip>>24)==10||(ip>>20)==0xac1||(ip>>16)==0xc0a8;
}
inline Lan findLan(){
    ULONG size=15*1024;std::vector<unsigned char> buf;
    ULONG result=ERROR_BUFFER_OVERFLOW;
    for(int attempt=0;attempt<3&&result==ERROR_BUFFER_OVERFLOW;++attempt){
        buf.resize(size);
        result=GetAdaptersAddresses(AF_INET,GAA_FLAG_INCLUDE_GATEWAYS|GAA_FLAG_SKIP_DNS_SERVER|GAA_FLAG_SKIP_MULTICAST|GAA_FLAG_SKIP_ANYCAST,
            nullptr,reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()),&size);
    }
    if(result!=NO_ERROR)throw std::runtime_error("Windows could not find a local network for the iPhone transfer.");
    Lan best;uint64_t bestCost=UINT64_MAX;
    for(auto a=reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());a;a=a->Next){
        if(a->OperStatus!=IfOperStatusUp||(a->IfType!=IF_TYPE_IEEE80211&&a->IfType!=IF_TYPE_ETHERNET_CSMACD))continue;
        MIB_IF_ROW2 r{};r.InterfaceLuid=a->Luid;
        if(GetIfEntry2(&r)!=NO_ERROR||!r.InterfaceAndOperStatusFlags.HardwareInterface)continue;
        for(auto addr=a->FirstUnicastAddress;addr;addr=addr->Next){
            if(!addr->Address.lpSockaddr||addr->Address.lpSockaddr->sa_family!=AF_INET||addr->DadState!=IpDadStatePreferred)continue;
            auto bits=addr->OnLinkPrefixLength;uint32_t ip=ntohl(reinterpret_cast<sockaddr_in*>(addr->Address.lpSockaddr)->sin_addr.s_addr);
            if(!privateIp(ip)||bits==0||bits>30)continue;
            auto cost=static_cast<uint64_t>(a->Ipv4Metric)+(a->FirstGatewayAddress?0:1000000ULL)+(a->IfType==IF_TYPE_IEEE80211?0:1000ULL);
            if(cost<bestCost){best={ip,0xffffffffU<<(32-bits)};bestCost=cost;}
        }
    }
    if(!best.ip)throw std::runtime_error("Connect the PC to a private Wi-Fi or Ethernet network, then connect the iPhone to the same network.");
    return best;
}
inline std::string token(){
    std::array<unsigned char,16> random{};
    if(BCryptGenRandom(nullptr,random.data(),static_cast<ULONG>(random.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0)
        throw std::runtime_error("Windows could not create a private transfer link.");
    constexpr char digits[]="0123456789abcdef";std::string result;
    for(auto c:random){result+=digits[c>>4];result+=digits[c&15];}return result;
}
inline std::string utf8(std::wstring const& value){
    if(value.empty())return {};
    int size=WideCharToMultiByte(CP_UTF8,0,value.c_str(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    std::string result(size,'\0');WideCharToMultiByte(CP_UTF8,0,value.c_str(),static_cast<int>(value.size()),result.data(),size,nullptr,nullptr);return result;
}
inline std::string html(std::string const& value){
    std::string out;
    for(char c:value){
        switch(c){case '&':out+="&amp;";break;case '<':out+="&lt;";break;case '>':out+="&gt;";break;
        case '"':out+="&quot;";break;case '\'':out+="&#39;";break;
        default:if(static_cast<unsigned char>(c)>=32||c=='\n'||c=='\t')out+=c;}
    }
    return out;
}
inline std::string encoded(std::string const& value){
    constexpr char hex[]="0123456789ABCDEF";std::string out;
    for(unsigned char c:value){
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.')out+=static_cast<char>(c);
        else{out+='%';out+=hex[c>>4];out+=hex[c&15];}
    }return out;
}
inline std::string mimeFor(std::wstring extension){
    for(auto& c:extension)c=static_cast<wchar_t>(towlower(c));
    static const std::pair<wchar_t const*,char const*> types[]={
        {L".jpg","image/jpeg"},{L".jpeg","image/jpeg"},{L".png","image/png"},{L".gif","image/gif"},{L".heic","image/heic"},
        {L".webp","image/webp"},{L".pdf","application/pdf"},{L".txt","text/plain"},{L".m4a","audio/mp4"},
        {L".mp3","audio/mpeg"},{L".mp4","video/mp4"},{L".mov","video/quicktime"}
    };
    for(auto const& [ext,type]:types)if(ext==extension)return type;
    return "application/octet-stream";
}
struct Payload {
    std::wstring name;
    std::string mime,page,secret;
    std::vector<char> bytes;
};
inline std::string landing(std::string const& target,std::string const& filename,std::wstring const& recipient,std::wstring const& caption){
    std::string page=R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer"><title>Phone attachment</title><style>
:root{color-scheme:dark;font:17px/1.5 system-ui,sans-serif;background:#1b1a18;color:#ece8e1}body{margin:0 auto;padding:clamp(20px,6vw,48px);max-width:34rem}
h1{font-size:1.7rem;letter-spacing:-.04em;line-height:1.2;margin:1.5rem 0 .5rem}header{color:#e99e82;font-weight:650}main{background:#242320;border:1px solid #3a3834;border-radius:1rem;padding:1.15rem;margin-top:1.2rem}
p{overflow-wrap:anywhere}small,label{color:#c0b8aa}label{display:block;font-size:.84rem;margin-top:.8rem}
input,textarea{box-sizing:border-box;width:100%;padding:.6rem .7rem;margin-top:.2rem;background:#1b1a18;color:inherit;border:1px solid #514c43;border-radius:.5rem;font:inherit}
.action,button{display:block;text-align:center;font:600 1rem system-ui;border:0;border-radius:.6rem;color:#201912;background:#e59b7e;padding:.85rem 1rem;text-decoration:none;margin:.7rem 0}
button[hidden]{display:none}button{width:100%}.file{font-weight:600}li{margin:.4rem 0}
</style></head><body><header>Phone</header><h1>Send an attachment</h1><main><p class="file" id="filename">)HTML"+html(filename)+"</p>";
    if(!recipient.empty())page+="<label for='to'>Recipient</label><input id='to' readonly value=\""+html(utf8(recipient))+"\">";
    if(!caption.empty())page+="<label for='caption'>Message to copy</label><textarea id='caption' rows='3' readonly>"+html(utf8(caption))+"</textarea>";
    page+="<button hidden id='share'>Share file</button><a class='action' id='download' href='"+target+"/file' download>Download file</a></main>";
    page+=R"HTML(<ol><li>Download the file, then open Safari's downloads or the Downloads folder in Files.</li><li>Open the file and tap <b>Share</b>, then <b>Messages</b>.</li><li>Choose the recipient, add your text, and tap Send on your iPhone.</li></ol><p id="status" role="status"></p>
<script>const button=document.getElementById('share'),link=document.getElementById('download');
if(window.isSecureContext&&navigator.canShare&&navigator.share){let file;const init=async()=>{try{const r=await fetch(link.href,{cache:'no-store'});if(!r.ok)return;const b=await r.blob();file=new File([b],document.getElementById('filename').textContent,{type:b.type});if(navigator.canShare({files:[file]}))button.hidden=false}catch{}};
init();button.onclick=async()=>{try{await navigator.share({files:[file]})}catch(e){if(e.name!=='AbortError')document.getElementById('status').textContent='Use Download file to continue.'}}}</script></body></html>)HTML";
    return page;
}
inline Payload payload(std::filesystem::path const& file,std::wstring const& recipient,std::wstring const& caption){
    if(!std::filesystem::is_regular_file(file))throw std::runtime_error("Choose a file to transfer.");
    std::ifstream input(file,std::ios::binary|std::ios::ate);
    auto length=input.tellg();
    if(length<0||length>static_cast<std::streamoff>(MaxFile))throw std::runtime_error("Choose an accessible attachment up to 64 MB.");
    Payload p;p.name=file.filename().wstring();p.mime=mimeFor(file.extension().wstring());p.secret=token();
    p.bytes.resize(static_cast<size_t>(length));input.seekg(0);
    if(length>0&&!input.read(p.bytes.data(),length))throw std::runtime_error("Could not read the chosen file.");
    p.page=landing("/"+p.secret,utf8(p.name),recipient,caption);return p;
}
struct Route {int status=404;bool file=false,head=false;size_t offset=0,amount=0;};
inline std::string_view strip(std::string_view value){
    auto first=value.find_first_not_of(" \t");
    return first==value.npos?std::string_view{}:value.substr(first,value.find_last_not_of(" \t")-first+1);
}
inline bool number(std::string_view value,size_t& result){
    if(value.empty())return false;
    auto parsed=std::from_chars(value.data(),value.data()+value.size(),result);
    return parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size();
}
inline Route fileRange(std::string_view value,size_t total){
    constexpr Route unsatisfied{416,true,false};
    // Multiple ranges are optional in HTTP. Send the whole representation for those requests.
    if(value.substr(0,6)!="bytes="||value.find(',')!=value.npos)return {200,true,false};
    value.remove_prefix(6);auto dash=value.find('-');
    if(dash==value.npos||!total)return unsatisfied;
    size_t start=0,end=total-1;
    if(!dash){
        size_t suffix=0;if(!number(value.substr(1),suffix)||!suffix)return unsatisfied;
        start=total-std::min(total,suffix);
    }else{
        if(!number(value.substr(0,dash),start)||start>=total)return unsatisfied;
        auto last=value.substr(dash+1);
        if(!last.empty()&&(!number(last,end)||end<start))return unsatisfied;
        end=std::min(end,total-1);
    }
    return {206,true,false,start,end-start+1};
}
inline Route route(std::string_view request,std::string const& secret,size_t total=0){
    auto first=request.find("\r\n");if(first==request.npos)return {};
    auto line=request.substr(0,first);auto a=line.find(' '),b=a==line.npos?a:line.find(' ',a+1);
    if(a==line.npos||b==line.npos)return {};
    auto method=line.substr(0,a);if(method!="GET"&&method!="HEAD")return {405,false,false};
    auto version=line.substr(b+1);if(version!="HTTP/1.1"&&version!="HTTP/1.0")return {};
    auto path=line.substr(a+1,b-a-1);auto root="/"+secret;
    if(path==root||path==root+"/")return {200,false,method=="HEAD"};
    if(path!=root+"/file")return {};
    if(method=="HEAD")return {200,true,true};
    size_t next=first+2;
    while(next<request.size()){
        auto end=request.find("\r\n",next);if(end==request.npos||end==next)break;
        auto header=request.substr(next,end-next);next=end+2;auto colon=header.find(':');
        if(colon!=5)continue;
        std::string key(header.substr(0,5));for(char& c:key)c=static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if(key=="range")return fileRange(strip(header.substr(colon+1)),total);
    }
    return {200,true,false};
}
inline std::string headers(Route req,Payload const& p){
    std::string status;
    switch(req.status){case 200:status="200 OK";break;case 206:status="206 Partial Content";break;
    case 405:status="405 Method Not Allowed";break;case 416:status="416 Range Not Satisfiable";break;default:status="404 Not Found";}
    auto length=req.status==206?req.amount:(req.status==200?(req.file?p.bytes.size():p.page.size()):0);
    auto h="HTTP/1.1 "+status+"\r\nConnection: close\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nContent-Length: "+std::to_string(length)+"\r\n";
    if(req.status==405)h+="Allow: GET, HEAD\r\n";
    if(req.file)h+="Accept-Ranges: bytes\r\n";
    if(req.status==206)h+="Content-Range: bytes "+std::to_string(req.offset)+"-"+std::to_string(req.offset+req.amount-1)+"/"+std::to_string(p.bytes.size())+"\r\n";
    if(req.status==416)h+="Content-Range: bytes */"+std::to_string(p.bytes.size())+"\r\n";
    if((req.status==200||req.status==206)&&req.file){
        std::string fallback;
        for(auto c:p.name)fallback+=((c>=L'A'&&c<=L'Z')||(c>=L'a'&&c<=L'z')||(c>=L'0'&&c<=L'9')||c==L'.'||c==L'-'||c==L' ')?static_cast<char>(c):'_';
        h+="Content-Type: "+p.mime+"\r\nContent-Disposition: attachment; filename=\""+fallback+"\"; filename*=UTF-8''"+encoded(utf8(p.name))+"\r\n";
    }
    else h+="Content-Type: text/html; charset=utf-8\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n";
    return h+"\r\n";
}
inline bool peerAllowed(Lan const& lan,uint32_t peer){return privateIp(peer)&&((peer&lan.mask)==(lan.ip&lan.mask));}
inline bool nonblocking(SOCKET fd){u_long value=1;return ioctlsocket(fd,FIONBIO,&value)==0;}
inline int ready(SOCKET fd,bool write){
    fd_set set;FD_ZERO(&set);FD_SET(fd,&set);timeval wait{0,120000};
    return select(0,write?nullptr:&set,write?&set:nullptr,nullptr,&wait);
}
class Transfer final {
    Payload data_;
    Lan lan_;
    Socket listener_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    void serve(SOCKET fd){
        if(!nonblocking(fd))return;
        std::string request;char block[1024];auto timeout=Clock::now()+std::chrono::seconds(3);
        while(!stop_&&Clock::now()<timeout&&Clock::now()<until){
            if(ready(fd,false)<=0)continue;
            int n=recv(fd,block,sizeof(block),0);if(n<=0)return;
            request.append(block,n);if(request.size()>8192)return;
            if(request.find("\r\n\r\n")!=request.npos)break;
        }
        if(request.find("\r\n\r\n")==request.npos)return;
        auto r=route(request,data_.secret,data_.bytes.size());auto header=headers(r,data_);
        auto write=[&](char const* bytes,size_t size){
            auto progress=Clock::now();
            while(size&&!stop_&&Clock::now()<until&&Clock::now()-progress<std::chrono::seconds(5)){
                int available=ready(fd,true);if(available<0)return false;if(available==0)continue;
                int n=send(fd,bytes,static_cast<int>(std::min<size_t>(65536,size)),0);
                if(n==SOCKET_ERROR&&WSAGetLastError()==WSAEWOULDBLOCK)continue;
                if(n<=0)return false;bytes+=n;size-=n;progress=Clock::now();
            }
            return size==0;
        };
        if(!write(header.data(),header.size())||r.head)return;
        if(r.status==206){write(data_.bytes.data()+r.offset,r.amount);return;}
        if(r.status==200){if(r.file)write(data_.bytes.data(),data_.bytes.size());else write(data_.page.data(),data_.page.size());}
    }
public:
    std::string url;
    Clock::time_point until;
    explicit Transfer(Payload p):Transfer(std::move(p),findLan(),Lifetime){}
#ifdef BLUEDIAL_HANDOFF_LOOPBACK_TEST
    // Exercise the production request and lifecycle paths without advertising a LAN service.
    static std::unique_ptr<Transfer> loopbackTest(Payload p,Clock::duration duration){
        return std::unique_ptr<Transfer>(new Transfer(std::move(p),{0x7f000001,0xffffffff},duration));
    }
#endif
private:
    Transfer(Payload p,Lan lan,Clock::duration duration):data_(std::move(p)),lan_(lan),until(Clock::now()+duration){
        static const bool winsock=[](){WSADATA d{};return WSAStartup(MAKEWORD(2,2),&d)==0;}();
        if(!winsock)throw std::runtime_error("Windows networking is unavailable.");
        listener_.handle=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);SOCKET fd=listener_.handle;
        BOOL on=TRUE;
        if(fd==INVALID_SOCKET||setsockopt(fd,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<char*>(&on),sizeof(on))!=0)
            throw std::runtime_error("Could not start the local attachment transfer.");
        sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(lan_.ip);
        if(bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))||listen(fd,4)||!nonblocking(fd))
            throw std::runtime_error("Windows could not listen on the selected local network.");
        int len=sizeof(addr);char ip[INET_ADDRSTRLEN]{};
        if(getsockname(fd,reinterpret_cast<sockaddr*>(&addr),&len)||!InetNtopA(AF_INET,&addr.sin_addr,ip,sizeof(ip)))
            throw std::runtime_error("Could not determine the private transfer address.");
        url=std::string("http://")+ip+":"+std::to_string(ntohs(addr.sin_port))+"/"+data_.secret;
        thread_=std::thread([this,fd]{
            while(!stop_&&Clock::now()<until){
                if(ready(fd,false)<=0)continue;
                sockaddr_in peer{};int n=sizeof(peer);Socket channel(accept(fd,reinterpret_cast<sockaddr*>(&peer),&n));
                bool allowed=peerAllowed(lan_,ntohl(peer.sin_addr.s_addr));
#ifdef BLUEDIAL_HANDOFF_LOOPBACK_TEST
                if(lan_.ip==0x7f000001&&ntohl(peer.sin_addr.s_addr)==lan_.ip)allowed=true;
#endif
                if(channel.handle!=INVALID_SOCKET&&allowed){
                    try{serve(channel.handle);}catch(std::exception const&){}
                }
            }
            // The listener closes on the worker thread as soon as the window is closed or the link expires.
            closesocket(fd);listener_.handle=INVALID_SOCKET;
        });
    }
public:
    ~Transfer(){stop_=true;if(thread_.joinable())thread_.join();}
};
struct Dialog {
    HWND window=nullptr,owner=nullptr,link=nullptr,button=nullptr,footer=nullptr;
    std::unique_ptr<Transfer> transfer;
    std::optional<qrcodegen::QrCode> qr;
    std::wstring name;
    HFONT regular=nullptr,title=nullptr,captionFont=nullptr;
    HBRUSH bg=nullptr,field=nullptr;
    double scale=1;
    int px(int v) const{return static_cast<int>(v*scale+0.5);}
    ~Dialog(){
        for(auto f:{regular,title,captionFont})if(f)DeleteObject(f);
        if(bg)DeleteObject(bg);if(field)DeleteObject(field);
    }
};
inline std::unique_ptr<Dialog> active;
inline LRESULT CALLBACK inputKeys(HWND control,UINT message,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
    if(message==WM_KEYDOWN){
        HWND parent=GetParent(control);
        if(wp==VK_ESCAPE||(wp==VK_RETURN&&GetDlgCtrlID(control)==2)){PostMessageW(parent,WM_CLOSE,0,0);return 0;}
        if(wp==VK_TAB){int next=GetDlgCtrlID(control)==2?1:2;
            auto other=GetDlgItem(parent,next);if(IsWindowEnabled(other))SetFocus(other);return 0;}
    }
    return DefSubclassProc(control,message,wp,lp);
}
inline void tick(Dialog& d){
    if(!d.transfer)return;
    auto remaining=std::chrono::duration_cast<std::chrono::seconds>(d.transfer->until-Clock::now()).count();
    if(remaining<=0){
        d.transfer.reset();d.qr.reset();KillTimer(d.window,1);
        SetWindowTextW(d.footer,L"This link has expired.");SetWindowTextW(d.link,L"");EnableWindow(d.link,FALSE);
        SetWindowTextW(d.button,L"Close");InvalidateRect(d.window,nullptr,FALSE);return;
    }
    wchar_t timer[80];
    swprintf_s(timer,L"Link expires in %lld:%02lld",remaining/60,remaining%60);SetWindowTextW(d.footer,timer);
}
inline LRESULT CALLBACK dialogProc(HWND wnd,UINT message,WPARAM wp,LPARAM lp){
    if(message==WM_NCCREATE){
        auto ptr=static_cast<Dialog*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(ptr));ptr->window=wnd;
    }
    auto d=reinterpret_cast<Dialog*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
    if(!d)return DefWindowProcW(wnd,message,wp,lp);
    constexpr COLORREF ink=RGB(236,232,225),muted=RGB(184,178,168),bg=RGB(27,26,24),field=RGB(42,41,38),accent=RGB(217,119,87);
    switch(message){
    case WM_CREATE:{
        d->bg=CreateSolidBrush(bg);d->field=CreateSolidBrush(field);
        auto makeLabelFont=[&](int size,int weight){return CreateFontW(-d->px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Inter");};
        d->regular=makeLabelFont(16,FW_NORMAL);d->title=makeLabelFont(26,FW_SEMIBOLD);d->captionFont=makeLabelFont(13,FW_NORMAL);
        auto child=[&](LPCWSTR cls,LPCWSTR text,DWORD style,int id,int x,int y,int width,int height,HFONT face){
            HWND result=CreateWindowExW(0,cls,text,WS_VISIBLE|WS_CHILD|style,d->px(x),d->px(y),d->px(width),d->px(height),
                wnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
            SendMessageW(result,WM_SETFONT,reinterpret_cast<WPARAM>(face),TRUE);return result;
        };
        child(L"STATIC",L"Finish on iPhone",SS_LEFT,0,24,17,422,39,d->title);
        child(L"STATIC",d->name.c_str(),SS_PATHELLIPSIS,0,24,62,422,28,d->regular);
        child(L"STATIC",L"Scan with the Camera on your iPhone. Connect both devices to the same local network.",SS_LEFT,0,24,92,422,46,d->regular);
        child(L"STATIC",L"Or enter this address in Safari",SS_LEFT,0,24,373,422,24,d->captionFont);
        std::wstring url(d->transfer->url.begin(),d->transfer->url.end());
        d->link=child(L"EDIT",url.c_str(),ES_READONLY|ES_AUTOHSCROLL|WS_TABSTOP,1,24,400,422,27,d->regular);
        d->footer=child(L"STATIC",L"",SS_LEFT,0,24,457,245,26,d->captionFont);
        d->button=child(L"BUTTON",L"Stop sharing",BS_OWNERDRAW|WS_TABSTOP,2,306,444,140,41,d->regular);
        phonePointer::bind(d->button);
        for(auto control:{d->button,d->link})SetWindowSubclass(control,inputKeys,1,0);
        BOOL dark=TRUE;DwmSetWindowAttribute(wnd,20,&dark,sizeof(dark));DwmSetWindowAttribute(wnd,35,&bg,sizeof(bg));
        tick(*d);SetTimer(wnd,1,1000,nullptr);return 0;
    }
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{
        PAINTSTRUCT p{};auto dc=BeginPaint(wnd,&p);FillRect(dc,&p.rcPaint,d->bg);
        if(d->qr){
            int count=d->qr->getSize(),units=count+8;
            int size=std::max(1,d->px(220)/units);
            int x=(d->px(470)-units*size)/2,y=d->px(140)+(d->px(220)-units*size)/2;
            RECT square{x,y,x+units*size,y+units*size};FillRect(dc,&square,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
            for(int j=0;j<count;++j)for(int i=0;i<count;){
                if(!d->qr->getModule(i,j)){++i;continue;}
                int begin=i;while(i<count&&d->qr->getModule(i,j))++i;
                RECT band{x+(4+begin)*size,y+(4+j)*size,x+(4+i)*size,y+(5+j)*size};FillRect(dc,&band,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
        }else{
            RECT box{0,d->px(140),d->px(470),d->px(360)};SelectObject(dc,d->regular);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,muted);
            DrawTextW(dc,L"Transfer closed",-1,&box,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        }
        EndPaint(wnd,&p);return 0;
    }
    case WM_CTLCOLORSTATIC:case WM_CTLCOLOREDIT:{
        auto dc=reinterpret_cast<HDC>(wp);HWND control=reinterpret_cast<HWND>(lp);bool editable=control==d->link;
        SetTextColor(dc,control==d->footer?muted:ink);SetBkColor(dc,editable?field:bg);
        return reinterpret_cast<LRESULT>(editable?d->field:d->bg);
    }
    case WM_DRAWITEM:{
        auto item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if(item->CtlID!=2)break;
        FillRect(item->hDC,&item->rcItem,d->bg);auto color=(item->itemState&ODS_SELECTED)?RGB(190,98,66):
            (phonePointer::hot(item->hwndItem)?RGB(231,138,105):accent);
        SelectObject(item->hDC,GetStockObject(NULL_PEN));SelectObject(item->hDC,GetStockObject(DC_BRUSH));SetDCBrushColor(item->hDC,color);
        RoundRect(item->hDC,0,0,item->rcItem.right,item->rcItem.bottom,d->px(15),d->px(15));
        SetBkMode(item->hDC,TRANSPARENT);SetTextColor(item->hDC,RGB(31,22,17));SelectObject(item->hDC,d->regular);
        wchar_t label[48]{};GetWindowTextW(d->button,label,48);DrawTextW(item->hDC,label,-1,&item->rcItem,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        if(item->itemState&ODS_FOCUS){auto rc=item->rcItem;InflateRect(&rc,-4,-4);DrawFocusRect(item->hDC,&rc);}return TRUE;
    }
    case WM_TIMER:if(wp==1)tick(*d);return 0;
    case WM_COMMAND:if(LOWORD(wp)==2&&HIWORD(wp)==BN_CLICKED){DestroyWindow(wnd);return 0;}break;
    case WM_KEYDOWN:if(wp==VK_ESCAPE){DestroyWindow(wnd);return 0;}break;
    case WM_CLOSE:DestroyWindow(wnd);return 0;
    case WM_NCDESTROY:{
        HWND owner=d->owner;SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
        if(IsWindow(owner)){EnableWindow(owner,TRUE);SetActiveWindow(owner);}
        if(active.get()==d)active.reset();
        break;
    }
    }
    return DefWindowProcW(wnd,message,wp,lp);
}
} // namespace detail
inline void show(HWND owner,std::filesystem::path const& file,std::wstring recipient,std::wstring caption){
    using namespace detail;
    if(active&&IsWindow(active->window)){SetForegroundWindow(active->window);return;}
    auto d=std::make_unique<Dialog>();d->owner=owner;d->name=file.filename().wstring();
    d->transfer=std::make_unique<Transfer>(payload(file,recipient,caption));
    d->qr=qrcodegen::QrCode::encodeText(d->transfer->url.c_str(),qrcodegen::QrCode::Ecc::MEDIUM);
    const HINSTANCE app=GetModuleHandleW(nullptr);WNDCLASSW wc{};wc.hInstance=app;wc.lpfnWndProc=dialogProc;
    wc.lpszClassName=L"BlueDialAttachmentHandoff";wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw std::runtime_error("Could not create the attachment window.");
    MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&monitor);
    auto work=monitor.rcWork;d->scale=std::max(.5,std::min({GetDpiForWindow(owner)/96.0,
        (work.right-work.left-24)/470.0,(work.bottom-work.top-64)/506.0}));
    DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_CLIPCHILDREN;
    RECT area{0,0,d->px(470),d->px(506)};AdjustWindowRectEx(&area,style,FALSE,WS_EX_DLGMODALFRAME);
    int w=area.right-area.left,h=area.bottom-area.top;RECT parent{};GetWindowRect(owner,&parent);
    int x=std::clamp<long>((parent.left+parent.right-w)/2,work.left,std::max(work.left,work.right-w));
    int y=std::clamp<long>((parent.top+parent.bottom-h)/2,work.top,std::max(work.top,work.bottom-h));
    HWND wnd=CreateWindowExW(WS_EX_DLGMODALFRAME,wc.lpszClassName,L"Phone attachment",style,x,y,w,h,owner,nullptr,app,d.get());
    if(!wnd)throw std::runtime_error("Could not display the attachment transfer.");
    active=std::move(d);EnableWindow(owner,FALSE);ShowWindow(wnd,SW_SHOWNORMAL);SetForegroundWindow(wnd);SetFocus(active->button);
}
} // namespace blueHandoff
