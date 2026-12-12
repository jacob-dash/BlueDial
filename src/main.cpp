#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <bluetoothapis.h>
#include <shellapi.h>
#include <appmodel.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.ApplicationModel.Calls.h>
#include <algorithm>
#include <functional>
#include <fstream>
#include <filesystem>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <vector>
#include <memory>
#include <sstream>
#include <cwctype>
#include <map>
#include "messaging.h"
#include "conversations.h"
#include "dock.h"
#include "compact_view.h"

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::Calls;
using namespace winrt::Windows::Devices::Enumeration;
namespace skin {
    constexpr COLORREF bg=RGB(27,26,24), panel=RGB(34,33,30), field=RGB(42,41,38);
    constexpr COLORREF ink=RGB(236,232,225), muted=RGB(184,178,168), accent=RGB(217,119,87), stroke=RGB(58,56,52);
    constexpr COLORREF selected=RGB(65,46,37), softAccent=RGB(244,171,145), online=RGB(127,191,143);
}
void navigateTo(int tabId);
void layoutTexts(int width,int height);
void paintTexts(HDC dc,int width,int height);
constexpr UINT UI_TASK = WM_APP + 1;
constexpr UINT ACTIVATE_EXISTING = WM_APP + 2;
constexpr UINT AUTO_CONNECT = WM_APP + 3;
enum { Discover=101, Pair, Refresh, ConnectPhone, DisconnectPhone, Dial, Poll, Answer, EndCall, Audio, Sound, Setup, Details, Backspace, CallsTab, TextsTab, ReloadTexts, SendText, OlderTexts, NewText, RenameChat, SaveName, CancelName, KeepHistory, KeyStart=300 };
enum { ContactsTab=450, SettingsTab, MuteCall, ImportBackup, UnlinkBackup, BackupHelp, RetryCallAudio };
int currentPage=0;
bool interRegularLoaded=false,interSemiboldLoaded=false;
HWND window, statusText, devicesBox, numberBox, logBox, connectionText, callText, callInputTitle, callInputText;
HWND recipientBox,messageList,messageView,composeBox;
bool showingTexts=false,textBusy=false;
void updateTextControls();
void openMessageProfile(std::wstring const& device);
void phoneOffline();
void requestPhoneServices(std::wstring const& name,std::wstring const& id);
std::shared_ptr<blueMessages::Client> textClient;
std::shared_ptr<blueMessages::Notifications> textNotifications;
std::wstring textClientPhone;
HFONT font, titleFont, smallFont, numberFont;
HFONT headingFont, iconFont, letterFont;
bool layoutReady=false;
HBRUSH background, fieldBackground;
HBRUSH panelBackground;
bool busy=false, closing=false, polling=false, reconnect=true, detailsVisible=false;
HANDLE instanceMutex=nullptr;
// Consecutive Hands-Free connection refusals; slows automatic retries so a
// phone that is not accepting calls is not hammered every few seconds.
int connectFailures=0, retryTicks=0;
std::wstring preferredDevice, connectedName, lastCallSummary;
std::filesystem::path preferencesPath;
struct Device { std::wstring name, id; };
std::vector<Device> devices;
PhoneLine activeLine{nullptr};
PhoneLineTransportDevice activeTransport{nullptr};
std::vector<PhoneCall> calls;
HANDLE radio=nullptr;
bool restoreDiscovery=false, restoreIncoming=false;
std::filesystem::path logPath;

void ui(std::function<void()> task) {
    auto p = new std::function<void()>(std::move(task));
    if (!PostMessageW(window,UI_TASK,0,reinterpret_cast<LPARAM>(p))) delete p;
}
void log(std::wstring message) {
    SYSTEMTIME t{}; GetLocalTime(&t);
    wchar_t prefix[32]; swprintf_s(prefix,L"[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
    message = prefix + message + L"\r\n";
    SendMessageW(logBox,EM_SETSEL,static_cast<WPARAM>(-1),-1);
    SendMessageW(logBox,EM_REPLACESEL,FALSE,reinterpret_cast<LPARAM>(message.c_str()));
    SendMessageW(logBox,EM_SCROLLCARET,0,0);
    std::ofstream out(logPath,std::ios::app); out << to_string(message);
}
void status(std::wstring text) { SetWindowTextW(statusText,text.c_str()); log(text); }
void setTextIfChanged(HWND control,std::wstring const& text) {
    int size=GetWindowTextLengthW(control);std::wstring old(static_cast<size_t>(size)+1,L'\0');
    GetWindowTextW(control,old.data(),size+1);old.resize(size);
    if(old!=text)SetWindowTextW(control,text.c_str());
}
void enableControl(int id,bool enabled) {
    auto child=GetDlgItem(window,id);if((IsWindowEnabled(child)!=FALSE)!=enabled)EnableWindow(child,enabled);
}
std::wstring errorText(hresult_error const& e) {
    wchar_t code[24]; swprintf_s(code,L"0x%08X",static_cast<unsigned>(e.code().value));
    return std::wstring(code)+L": "+e.message().c_str();
}
bool updateCallSwitches();
void updatePcAudio(bool talking);
void updateControls() {
    int selected=static_cast<int>(SendMessageW(devicesBox,CB_GETCURSEL,0,0));
    enableControl(Refresh,!busy);
    enableControl(ConnectPhone,!busy && !activeTransport && selected>=0 && selected<static_cast<int>(devices.size()));
    enableControl(DisconnectPhone,!busy && !!activeTransport);
    enableControl(Dial,!busy && !!activeLine);
    enableControl(Poll,!busy && !!activeLine);
    bool incoming=updateCallSwitches();
    enableControl(Answer,!busy&&incoming);
    enableControl(EndCall,!busy&&!calls.empty());
    updateTextControls();
    setTextIfChanged(connectionText,activeLine?connectedName:(busy?L"Connecting your iPhone...":(reconnect?L"Waiting for your iPhone":L"Disconnected")));
    static int oldState=-1;int newState=activeLine?2:(reconnect?1:0);
    if(oldState!=newState){
        oldState=newState;RECT client{};GetClientRect(window,&client);
        InvalidateRect(window,&client,FALSE);
    }
}
void work(std::function<void()> task) {
    busy=true; updateControls();
    std::thread([task=std::move(task)] {
        try { init_apartment(apartment_type::multi_threaded); task(); }
        catch(hresult_error const& e) { auto msg=errorText(e); ui([msg]{ status(L"Windows API error: "+msg); }); }
        catch(std::exception const& e) { auto msg=to_hstring(e.what()); ui([msg]{status(msg.c_str());}); }
        ui([] {busy=false; updateControls();});
    }).detach();
}
template<typename Operation> auto waitFor(Operation operation) {
    if(operation.wait_for(std::chrono::seconds(25))==winrt::Windows::Foundation::AsyncStatus::Started) {
        operation.Cancel();
        throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT),L"Windows did not finish the Bluetooth operation within 25 seconds. Retry after checking the phone.");
    }
    return operation.get();
}
#include "call_audio.h"
#include "share_audio.h"

bool hasIdentity() {
    UINT32 n=0; return GetCurrentPackageFullName(&n,nullptr)==ERROR_INSUFFICIENT_BUFFER;
}
void restoreBluetooth() {
    if (!radio) return;
    if(restoreDiscovery) BluetoothEnableDiscovery(radio,FALSE);
    if(restoreIncoming) BluetoothEnableIncomingConnections(radio,FALSE);
    restoreDiscovery=restoreIncoming=false;
}
void discover() {
    if(!radio) {status(L"No enabled Bluetooth radio. Turn Bluetooth on in Windows Settings, then restart Phone.");return;}
    bool incoming=BluetoothIsConnectable(radio)!=FALSE;
    bool visible=BluetoothIsDiscoverable(radio)!=FALSE;
    if(!incoming && !BluetoothEnableIncomingConnections(radio,TRUE)) {status(L"Windows could not allow Bluetooth connections. Open Bluetooth Settings.");return;}
    if(!incoming) restoreIncoming=true;
    if(!visible && !BluetoothEnableDiscovery(radio,TRUE)) {restoreBluetooth();status(L"Windows could not make the PC discoverable. Use Pair iPhone to open Windows pairing.");return;}
    if(!visible) restoreDiscovery=true;
    SetTimer(window,1,120000,nullptr);
    wchar_t name[256]; DWORD len=256; GetComputerNameW(name,&len);
    status(L"PC discoverable for 2 minutes as "+std::wstring(name)+L". On iPhone: Settings > Bluetooth. Approve the matching code on both devices.");
}
void scan(bool =false) {
    status(L"Looking for Bluetooth phone-call devices...");
    work([] {
        auto list=waitFor(DeviceInformation::FindAllAsync(PhoneLineTransportDevice::GetDeviceSelector(PhoneLineTransport::Bluetooth)));
        std::vector<Device> found;
        for(auto const& d:list) found.push_back({d.Name().c_str(),d.Id().c_str()});
        ui([found] {
            devices=found; SendMessageW(devicesBox,CB_RESETCONTENT,0,0);
            for(auto const& d:devices) SendMessageW(devicesBox,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(d.name.c_str()));
            int selected=-1;
            for(int i=0;i<static_cast<int>(devices.size());++i) if(devices[i].id==preferredDevice)selected=i;
            if(selected<0 && devices.size()==1)selected=0;
            if(selected<0 && preferredDevice.empty()) {
                for(int i=0;i<static_cast<int>(devices.size());++i) if(devices[i].name.find(L"iPhone")!=std::wstring::npos) {if(selected>=0){selected=-1;break;}selected=i;}
            }
            if(selected>=0) {
                SendMessageW(devicesBox,CB_SETCURSEL,selected,0);
                if(!activeLine){status(L"Found "+devices[selected].name+L". Connecting automatically...");if(reconnect)PostMessageW(window,AUTO_CONNECT,0,0);}
            }
            else if(!devices.empty())status(L"Choose your phone, then Connect. It will reconnect automatically next time.");
            else status(L"Waiting for your iPhone. Keep Bluetooth on, or use Pair a phone for first-time setup.");
            updateControls();
        });
    });
}
PhoneLine findLine(std::wstring id) {
    struct State {std::mutex mutex;std::condition_variable cv;bool done=false;std::vector<guid> ids;};
    auto state=std::make_shared<State>();
    auto store=waitFor(PhoneCallManager::RequestStoreAsync());
    if(!store) return nullptr;
    auto watcher=store.RequestLineWatcher();
    auto added=watcher.LineAdded([state](auto const&,PhoneLineWatcherEventArgs const& args){
        std::lock_guard guard(state->mutex);state->ids.push_back(args.LineId());
    });
    auto completed=watcher.EnumerationCompleted([state](auto const&,auto const&){
        {std::lock_guard guard(state->mutex);state->done=true;} state->cv.notify_all();
    });
    watcher.Start();
    std::vector<guid> ids;
    {std::unique_lock lock(state->mutex);state->cv.wait_for(lock,std::chrono::seconds(8),[&]{return state->done;});ids=state->ids;}
    watcher.Stop();watcher.LineAdded(added);watcher.EnumerationCompleted(completed);
    for(auto lineId:ids) {
        auto line=waitFor(PhoneLine::FromIdAsync(lineId));
        if(line && line.Transport()==PhoneLineTransport::Bluetooth && line.TransportDeviceId()==id && line.CanDial()) return line;
    }
    return nullptr;
}
void connectPhone() {
    auto index=static_cast<int>(SendMessageW(devicesBox,CB_GETCURSEL,0,0));
    if(index<0 || index>=static_cast<int>(devices.size())) return;
    if(!hasIdentity()) {status(L"Calling requires the Windows app registration. Close this window and run Start Phone.cmd. See README if Developer Mode is required.");return;}
    auto d=devices[index]; activeLine=nullptr;calls.clear();
    reconnect=true;
    status(L"Requesting Windows calling access for "+d.name+L"...");
    work([d] {
        auto transport=PhoneLineTransportDevice::FromId(d.id);
        if(!transport) throw hresult_error(E_FAIL,L"Windows did not return a phone transport.");
        auto access=waitFor(transport.RequestAccessAsync());
        if(access!=DeviceAccessStatus::Allowed) {ui([]{status(L"Windows denied phone transport access. Check app permissions and app registration.");});return;}
        transport.RegisterApp();
        if(!transport.IsRegistered()) {
            ui([]{status(L"Windows did not register the calling endpoint. Close Phone and run Start Phone.cmd to ensure the current call-activation manifest is installed.");});return;
        }
        ui([transport]{activeTransport=transport;});
        bool connected=waitFor(transport.ConnectAsync());
        if(!connected) {
            // A stale registration can survive app re-registration; refresh it once.
            transport.UnregisterApp();transport.RegisterApp();
            connected=transport.IsRegistered() && waitFor(transport.ConnectAsync());
        }
        if(!connected) {
            ui([d]{
                ++connectFailures;
                if(connectFailures<3) status(L"The iPhone did not accept the call connection. Retrying...");
                else status(L"Windows sees "+d.name+L", but it is not accepting the calling (Hands-Free) connection. On the iPhone, open Settings > Bluetooth and tap this PC, or turn the iPhone's Bluetooth off and on. Retrying every minute.");
                // Texts and contacts use their own Bluetooth profiles; reach them even without calls.
                requestPhoneServices(d.name,d.id);
            });
            return;
        }
        ui([]{connectFailures=0;});
        auto line=findLine(d.id);
        ui([line,d] {
            activeLine=line;
            if(line) {
                connectedName=d.name;preferredDevice=d.id;
                std::ofstream(preferencesPath)<<to_string(d.id);
                status(L"Connected to "+d.name+L". Calls use your existing phone number.");
                requestPhoneServices(d.name,d.id);
            }
            else status(L"Transport connected, but Windows exposed no dialable line for this phone. Calling is unavailable; Bluetooth connection is not proof of call support.");
        });
    });
}
std::wstring normalizeNumber(std::wstring text) {
    std::wstring result;
    for(wchar_t c:text) {
        if(c>=L'0' && c<=L'9') result+=c;
        else if(c==L'+' && result.empty()) result+=c;
        else if(c!=L' ' && c!=L'(' && c!=L')' && c!=L'-' && c!=L'.') return L"";
    }
    auto digits=std::count_if(result.begin(),result.end(),[](wchar_t c){return c>=L'0'&&c<=L'9';});
    return digits>=3 && digits<=15?result:L"";
}
void pollCalls(bool manual=true) {
    if(!activeLine || polling) return;
    auto line=activeLine;
    auto revision=callPollRevision;
    polling=true;
    std::thread([line,manual,revision] {
      try {
        init_apartment(apartment_type::multi_threaded);
        auto result=waitFor(line.GetAllActivePhoneCallsAsync());
        std::vector<PhoneCall> found;
        if(result && result.OperationStatus()==PhoneLineOperationStatus::ConnectionLost) {
            ui([line,revision]{polling=false;if(line!=activeLine||revision!=callPollRevision)return;activeLine=nullptr;activeTransport=nullptr;calls.clear();phoneOffline();SetWindowTextW(callText,L"Ready for a call");status(L"iPhone connection lost. Reconnecting automatically...");updateControls();});return;
        }
        if(!result || result.OperationStatus()!=PhoneLineOperationStatus::Succeeded) {ui([]{polling=false;});return;}
        for(auto const& c:result.AllActivePhoneCalls()) if(c.Status()!=PhoneCallStatus::Ended && c.Status()!=PhoneCallStatus::Lost) found.push_back(c);
        ui([found,manual,line,revision] {
            polling=false;
            if(line!=activeLine||revision!=callPollRevision)return;
            calls=found;
            std::wstring summary;
            if(calls.empty()) summary=L"Ready for a call";
            else {
                for(auto const& c:calls) {
                    if(!summary.empty())summary+=L" / ";
                    switch(c.Status()) {case PhoneCallStatus::Incoming:summary+=L"Incoming call";break;case PhoneCallStatus::Dialing:summary+=L"Calling...";break;case PhoneCallStatus::Talking:summary+=L"Call in progress";break;case PhoneCallStatus::Held:summary+=L"On hold";break;default:summary+=L"Updating call...";}
                }
            }
            setTextIfChanged(callText,summary);
            if(manual || summary!=lastCallSummary){
                if(summary==L"Ready for a call"&&!lastCallSummary.empty()&&summary!=lastCallSummary)SetWindowTextW(statusText,L"Call ended. Ready whenever you are.");
                log(summary);lastCallSummary=summary;
            }
            // A move accepted by Windows can settle after the initial route-change event.
            if(callAudio.call&&!callAudio.pending&&!calls.empty())readAudioProperty(Audio);
            updateControls();
        });
      }catch(hresult_error const& e){auto message=errorText(e);ui([message,manual]{polling=false;if(manual)status(L"Could not update call: "+message);});}
    }).detach();
}
std::wstring inputText(HWND field) {
    int size=GetWindowTextLengthW(field);std::wstring text(static_cast<size_t>(size)+1,L'\0');
    GetWindowTextW(field,text.data(),size+1);text.resize(size);return text;
}
blueMessages::Client& messageClient(std::wstring const& phone) {
    // All access is serialized by textBusy; the connection stays open between reads.
    if(!textNotifications)textNotifications=std::make_shared<blueMessages::Notifications>();
    if(!textClient||textClientPhone!=phone){
        textClient.reset();auto client=std::make_shared<blueMessages::Client>();client->open(phone);client->enableNotifications();textClient=client;textClientPhone=phone;
    }
    return *textClient;
}
HWND control(LPCWSTR,LPCWSTR,DWORD,int,int,int,int,int);
void rounded(HDC,int,int,int,int,int,COLORREF);
#include "texts.h"

// iOS only offers "Show Notifications" (MAP) and "Sync Contacts" (PBAP) for a paired
// PC after that PC first asks for them, and shows its permission prompt at that moment.
// Ask once per phone per session, independently of the Hands-Free calling link.
void requestPhoneServices(std::wstring const& name,std::wstring const& id) {
    static std::wstring requested;
    connectedName=name;
    if(preferredDevice!=id){preferredDevice=id;std::ofstream(preferencesPath)<<to_string(id);}
    openMessageProfile(id);
    if(requested==id) return;
    requested=id;
    fetchListing(false,false);
    if(contacts::attempted!=library::profileEpoch) syncPhonebook();
    updateTextControls();
}
#include "crm_handoff.h"

void dial() {
    if(!activeLine) return;
    wchar_t text[100];GetWindowTextW(numberBox,text,100);
    auto number=normalizeNumber(text);
    if(number.empty()) {status(L"Enter a phone number with 3-15 digits; +, spaces, parentheses and hyphens are accepted.");return;}
    crmHandoff::onDial(number);
    // Initiate from the foreground; use current call control instead of the old system dial dialog.
    try {
        ++callPollRevision;
        auto key=library::addressKey(number);
        auto alias=texts::aliases.find(key);
        auto name=alias==texts::aliases.end()?library::nameFor(key):alias->second;
        auto operation=activeLine.DialWithResultAsync(number,name.empty()?number:name);
        status(L"Placing call through the iPhone...");
        work([operation] {
            auto result=waitFor(operation);
            if(!result || result.DialCallStatus()!=PhoneCallOperationStatus::Succeeded) {
                auto code=result?static_cast<int>(result.DialCallStatus()):-1;
                ui([code]{status(L"The iPhone did not start the call. Windows call result: "+std::to_wstring(code));});return;
            }
            auto call=result.DialedCall();
            ui([call]{calls.clear();if(call)calls.push_back(call);crmHandoff::onDialStarted(call);status(L"Call started through the iPhone.");});
        });
    }
    catch(hresult_error const& e) {status(L"Dial failed: "+errorText(e));}
}

HWND control(LPCWSTR cls,LPCWSTR text,DWORD style,int x,int y,int w,int h,int id=0) {
    bool button=_wcsicmp(cls,L"Button")==0;
    if(button)style|=BS_OWNERDRAW;
    HWND c=CreateWindowExW(0,cls,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,window,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
    SendMessageW(c,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    if(!button)SetWindowTheme(c,L"DarkMode_Explorer",nullptr);
    if(button||_wcsicmp(cls,L"ComboBox")==0)phonePointer::bind(c);
    else if(_wcsicmp(cls,L"ListBox")==0)phonePointer::bind(c,true);
    return c;
}
void rounded(HDC dc,int x,int y,int w,int h,int radius,COLORREF color) {
    Gdiplus::Graphics graphics(dc);graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;float r=static_cast<float>(radius*2);
    path.AddArc(static_cast<float>(x),static_cast<float>(y),r,r,180,90);
    path.AddArc(static_cast<float>(x+w)-r,static_cast<float>(y),r,r,270,90);
    path.AddArc(static_cast<float>(x+w)-r,static_cast<float>(y+h)-r,r,r,0,90);
    path.AddArc(static_cast<float>(x),static_cast<float>(y+h)-r,r,r,90,90);path.CloseFigure();
    Gdiplus::SolidBrush brush(Gdiplus::Color(255,GetRValue(color),GetGValue(color),GetBValue(color)));graphics.FillPath(&brush,&path);
}
void drawText(HDC dc,LPCWSTR text,int x,int y,int w,int h,HFONT textFont,COLORREF color) {
    SelectObject(dc,textFont);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);RECT rect{x,y,x+w,y+h};DrawTextW(dc,text,-1,&rect,DT_LEFT|DT_TOP|DT_WORDBREAK);
}
void drawLineText(HDC dc,LPCWSTR value,RECT box,HFONT face,COLORREF color,UINT alignment=DT_LEFT) {
    SelectObject(dc,face);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
    DrawTextW(dc,value,-1,&box,alignment|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
}
void borderedBox(HDC dc,int x,int y,int w,int h,int radius,COLORREF fill,COLORREF edge) {
    rounded(dc,x,y,w,h,radius,edge);rounded(dc,x+1,y+1,w-2,h-2,radius-1,fill);
}
struct CallLayout {
    int x,y,w,h,split,center,numX,numY,numWidth,numHeight,keysX,keysY,key,gap,callY,callH,actionsX,actionsW,actionY;
    CallLayout(int width,int height){
        w=std::min(width-40,820);h=std::min(height-136,554);
        x=(width-w)/2;y=80+std::min(22,(height-136-h)/3);
        split=x+w*52/100;center=(x+split)/2;
        numWidth=std::min(split-x-36,314);numX=center-numWidth/2;numHeight=h<460?44:52;
        numY=y+(h<460?47:63);gap=h<460?7:9;callH=h<460?38:44;
        int firstKey=numY+numHeight+(h<460?10:16);
        int bottom=y+h-(h<460?12:22);
        key=std::clamp((bottom-firstKey-callH-4*gap)/4,34,66);
        keysX=center-(3*key+2*gap)/2;
        keysY=firstKey+std::max(0,(bottom-firstKey-4*key-4*gap-callH)/2);
        callY=keysY+4*(key+gap);
        actionsX=split+28;actionsW=x+w-actionsX-28;actionY=y+(h<460?115:140);
    }
};
struct SettingsLayout {
    int x,y,w,h,left,top,leftW,right,rightW,pad=20,rowH=34;
    SettingsLayout(int width,int height){
        w=std::min(width-40,968);h=std::min(height-136,520);
        x=(width-w)/2;y=80+(height-136-h)/5;
        left=x;top=y+47;leftW=(w-16)/2;right=left+leftW+16;rightW=w-leftW-16;
        if(leftW<365)pad=14;
    }
};
constexpr int tabsLeft=24;
void layoutShell(HWND hwnd,int width,int height) {
    if(!layoutReady||width<=0||height<=0)return;
    compact.size(width,height);width=compact.width;height=compact.height;
    const CallLayout d(width,height);const SettingsLayout s(width,height);
    auto move=[](HWND child,int x,int y,int w,int h){
        SetWindowPos(child,nullptr,x-compact.x,y-compact.y,w,h,SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOCOPYBITS);
    };
    auto place=[&](int id,int x,int y,int w,int h){move(GetDlgItem(hwnd,id),x,y,w,h);};
    place(CallsTab,tabsLeft,16,93,35);place(TextsTab,tabsLeft+98,16,98,35);place(ContactsTab,tabsLeft+201,16,127,35);
    place(SettingsTab,width-55,16,35,35);move(statusText,24,height-42,width-48,34);
    move(numberBox,d.numX+12,d.numY+(d.numHeight-33)/2,d.numWidth-58,33);
    place(Backspace,d.numX+d.numWidth-40,d.numY+(d.numHeight-32)/2,32,32);
    for(int i=0;i<12;++i)place(KeyStart+i,d.keysX+(i%3)*(d.key+d.gap),d.keysY+(i/3)*(d.key+d.gap),d.key,d.key);
    place(Dial,d.keysX,d.callY,3*d.key+2*d.gap,d.callH);
    move(callText,d.actionsX,d.y+61,d.actionsW,35);
    const int half=(d.actionsW-8)/2;
    place(Answer,d.actionsX,d.actionY,half,38);place(EndCall,d.actionsX+half+8,d.actionY,d.actionsW-half-8,38);
    place(MuteCall,d.actionsX,d.actionY+52,d.actionsW,52);
    place(Audio,d.actionsX,d.actionY+110,d.actionsW,52);
    place(RetryCallAudio,d.actionsX,d.actionY+172,d.actionsW,34);
    const int phoneBottom=d.y+d.h-24;
    move(callInputTitle,d.actionsX,phoneBottom-49,d.actionsW,21);
    move(callInputText,d.actionsX,phoneBottom-25,d.actionsW,24);
    int inner=s.leftW-2*s.pad,sx=s.left+s.pad,rx=s.right+s.pad,rw=s.rightW-2*s.pad;
    move(connectionText,sx,s.top+56,inner,24);
    move(devicesBox,sx,s.top+101,inner,170);
    auto row=[&](int first,int second,int y){
        int leftW=(inner-8)/2;
        place(first,sx,y,leftW,s.rowH);place(second,sx+leftW+8,y,inner-leftW-8,s.rowH);
    };
    row(ConnectPhone,DisconnectPhone,s.top+146);row(Pair,Discover,s.top+190);row(Refresh,Poll,s.top+234);
    int settingsHalf=(rw-8)/2;
    place(ImportBackup,rx,s.top+112,rw,s.rowH);
    place(BackupHelp,rx,s.top+153,settingsHalf,s.rowH);place(UnlinkBackup,rx+settingsHalf+8,s.top+153,rw-settingsHalf-8,s.rowH);
    place(Sound,rx,s.top+254,settingsHalf,s.rowH);place(Setup,rx+settingsHalf+8,s.top+254,rw-settingsHalf-8,s.rowH);
    place(Details,rx,s.top+297,rw,s.rowH);
    move(logBox,rx,s.top+55,rw,s.h-148);
    if(detailsVisible)place(Details,rx,s.top+s.h-93,rw,s.rowH);
    layoutTexts(width,height);layoutContacts(width,height);
    InvalidateRect(hwnd,nullptr,FALSE);
}
void navigateTo(int tabId){
    if(currentPage==tabId)return;
    currentPage=tabId;
    bool isCalls=tabId==CallsTab,settings=tabId==SettingsTab;
    showTextControls(tabId==TextsTab);showContacts(tabId==ContactsTab);
    for(int id:std::initializer_list<int>{201,Backspace,Dial,Answer,EndCall,Audio,MuteCall})
        ShowWindow(GetDlgItem(window,id),isCalls?SW_SHOW:SW_HIDE);
    ShowWindow(GetDlgItem(window,RetryCallAudio),isCalls&&callSharing::state.phase==callSharing::Phase::Failed?SW_SHOW:SW_HIDE);
    for(int id=KeyStart;id<KeyStart+12;++id)ShowWindow(GetDlgItem(window,id),isCalls?SW_SHOW:SW_HIDE);
    ShowWindow(callText,isCalls?SW_SHOW:SW_HIDE);
    ShowWindow(callInputTitle,isCalls?SW_SHOW:SW_HIDE);
    ShowWindow(callInputText,isCalls?SW_SHOW:SW_HIDE);
    for(int id:std::initializer_list<int>{200,ConnectPhone,DisconnectPhone,Refresh,Poll,Pair,Discover,Details})
        ShowWindow(GetDlgItem(window,id),settings?SW_SHOW:SW_HIDE);
    for(int id:std::initializer_list<int>{Sound,Setup,ImportBackup,BackupHelp,UnlinkBackup})
        ShowWindow(GetDlgItem(window,id),settings&&!detailsVisible?SW_SHOW:SW_HIDE);
    ShowWindow(logBox,settings&&detailsVisible?SW_SHOW:SW_HIDE);
    ShowWindow(connectionText,settings?SW_SHOW:SW_HIDE);
    for(int id:std::initializer_list<int>{CallsTab,TextsTab,ContactsTab,SettingsTab})InvalidateRect(GetDlgItem(window,id),nullptr,FALSE);
    InvalidateRect(window,nullptr,FALSE);
}
void paintShell(HDC dc,int width,int height) {
    using namespace skin;
    auto line=[&](int x,int y,int w,int h){RECT r{x,y,x+w,y+h};SetDCBrushColor(dc,stroke);FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));};
    borderedBox(dc,tabsLeft-4,12,336,43,11,panel,stroke);
    const COLORREF stateColor=activeLine?online:muted;
    int chipX=width-181;
    rounded(dc,chipX,30,7,7,3,stateColor);
    drawLineText(dc,activeLine?L"Connected":(reconnect?L"Connecting":L"Disconnected"),{chipX+14,16,width-62,50},smallFont,muted);
    line(20,66,width-40,1);line(20,height-49,width-40,1);
    if(currentPage==TextsTab){paintTexts(dc,width,height);return;}
    if(currentPage==ContactsTab){paintContacts(dc,width,height);return;}
    if(currentPage==SettingsTab){
        const SettingsLayout s(width,height);const int h=s.h-47;
        drawLineText(dc,L"Settings",{s.x,s.y,s.x+s.w,s.y+38},titleFont,ink);
        borderedBox(dc,s.left,s.top,s.leftW,h,12,panel,stroke);
        borderedBox(dc,s.right,s.top,s.rightW,h,12,panel,stroke);
        int lx=s.left+s.pad,rx=s.right+s.pad,rr=s.x+s.w-s.pad;
        drawLineText(dc,L"Bluetooth",{lx,s.top+11,s.right-16,s.top+45},headingFont,ink);
        drawLineText(dc,L"Paired phone",{lx,s.top+79,s.right-16,s.top+101},smallFont,muted);
        if(detailsVisible){drawLineText(dc,L"Connection details",{rx,s.top+11,rr,s.top+45},headingFont,ink);return;}
        drawLineText(dc,L"History and contacts",{rx,s.top+11,rr,s.top+45},headingFont,ink);
        drawText(dc,L"Choose an unencrypted Apple Devices backup on this PC. Messages stored in iCloud may be missing from the backup.",rx,s.top+46,rr-rx,60,smallFont,muted);
        line(rx,s.top+207,rr-rx,1);
        drawLineText(dc,L"Windows",{rx,s.top+212,rr,s.top+247},headingFont,ink);
        return;
    }
    const CallLayout d(width,height);
    borderedBox(dc,d.x,d.y,d.w,d.h,14,panel,stroke);
    line(d.split,d.y+20,1,d.h-40);
    drawLineText(dc,L"Dial pad",{d.numX,d.y+9,d.split-14,d.numY-4},headingFont,ink);
    borderedBox(dc,d.numX,d.numY,d.numWidth,d.numHeight,10,field,stroke);
    drawLineText(dc,L"Call status",{d.actionsX,d.y+19,d.x+d.w-18,d.y+52},smallFont,muted);
    line(d.actionsX,d.actionY-15,d.actionsW,1);
    int bottom=d.y+d.h-24;
    line(d.actionsX,bottom-57,d.actionsW,1);
}
LRESULT CALLBACK numberFieldProc(HWND field,UINT message,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if(message==WM_GETDLGCODE && lp && reinterpret_cast<MSG const*>(lp)->wParam==VK_RETURN)
        return DefSubclassProc(field,message,wp,lp)|DLGC_WANTMESSAGE;
    if(message==WM_KEYDOWN && wp==VK_RETURN) {
        auto parent=GetParent(field);
        auto callButton=GetDlgItem(parent,Dial);
        bool firstPress=(lp&(1LL<<30))==0;
        if(firstPress && GetFocus()==field && IsWindowEnabled(callButton))
            SendMessageW(parent,WM_COMMAND,MAKEWPARAM(Dial,BN_CLICKED),reinterpret_cast<LPARAM>(callButton));
        return 0;
    }
    if(message==WM_CHAR && wp==L'\r')return 0;
    return DefSubclassProc(field,message,wp,lp);
}
// Draw the same surface for normal painting, immediate native button redraws,
// keyboard focus, and print requests. Windows still owns click and Space.
void paintCallAction(HWND button,HDC target){
    RECT r{};GetClientRect(button,&r);
    const int w=r.right,h=r.bottom;
    if(w<2||h<2)return;
    HDC buffer=CreateCompatibleDC(target);
    HBITMAP bitmap=buffer?CreateCompatibleBitmap(target,w,h):nullptr;
    HGDIOBJ oldBitmap=bitmap?SelectObject(buffer,bitmap):nullptr;
    HDC dc=bitmap?buffer:target;

    const bool mic=GetDlgCtrlID(button)==MuteCall;
    const bool enabled=IsWindowEnabled(button)!=FALSE;
    const LRESULT state=SendMessageW(button,BM_GETCHECK,0,0);
    const bool on=state==BST_CHECKED,unknown=state==BST_INDETERMINATE;
    const bool focus=GetFocus()==button&&!(SendMessageW(button,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS);
    const bool pressed=enabled&&(SendMessageW(button,BM_GETSTATE,0,0)&BST_PUSHED);
    const bool hover=enabled&&phonePointer::hot(button);
    const bool idle=!enabled&&!callAudio.call;
    HIGHCONTRASTW contrast{};contrast.cbSize=sizeof(contrast);
    const bool highContrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0)&&
        (contrast.dwFlags&HCF_HIGHCONTRASTON);
    const COLORREF text=highContrast?GetSysColor(enabled?COLOR_BTNTEXT:COLOR_GRAYTEXT):(enabled?skin::ink:skin::muted);
    const COLORREF fill=highContrast?GetSysColor(COLOR_BTNFACE):
        (pressed?RGB(55,51,46):(hover?RGB(52,49,44):(enabled?RGB(45,43,39):RGB(38,37,34))));
    const COLORREF edge=highContrast?GetSysColor(focus?COLOR_HIGHLIGHT:COLOR_BTNTEXT):
        (focus?skin::softAccent:(hover?RGB(91,84,74):(enabled?RGB(68,63,56):skin::stroke)));
    const COLORREF active=on&&mic?skin::softAccent:skin::online;
    const COLORREF signal=highContrast?text:(idle||unknown||(!mic&&!on)?skin::muted:active);
    const COLORREF pill=highContrast?fill:
        (idle||unknown||(!mic&&!on)?RGB(57,55,49):(mic&&on?RGB(73,49,39):RGB(44,59,47)));
    const int cy=h/2;
    FillRect(dc,&r,panelBackground);
    borderedBox(dc,0,0,w,h,10,fill,edge);
    if(focus)borderedBox(dc,2,2,w-4,h-4,8,fill,edge);

    const COLORREF tile=highContrast?fill:(idle?fill:(mic&&on?RGB(67,48,39):RGB(57,54,48)));
    rounded(dc,11,cy-15,30,30,9,tile);
    const COLORREF glyph=highContrast?text:(mic&&on?skin::softAccent:text);
    drawLineText(dc,mic?L"\uE720":L"\uE7F4",{11,cy-15,41,cy+15},iconFont,glyph,DT_CENTER);
    if(mic&&on){
        Gdiplus::Graphics graphics(dc);graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen cut(Gdiplus::Color(255,GetRValue(tile),GetGValue(tile),GetBValue(tile)),3.5f);
        Gdiplus::Pen mark(Gdiplus::Color(255,GetRValue(glyph),GetGValue(glyph),GetBValue(glyph)),1.6f);
        graphics.DrawLine(&cut,19,cy-7,33,cy+7);graphics.DrawLine(&mark,19,cy-7,33,cy+7);
    }
    LPCWSTR status=idle?L"Idle":(unknown?L"Unknown":(mic?(on?L"Muted":L"Live"):(on?L"This PC":L"iPhone")));
    SelectObject(dc,smallFont);SIZE measured{};GetTextExtentPoint32W(dc,status,lstrlenW(status),&measured);
    int pillX=w-12-measured.cx-27;
    rounded(dc,pillX,cy-11,measured.cx+27,22,11,pill);
    rounded(dc,pillX+8,cy-3,6,6,3,signal);
    drawLineText(dc,status,{pillX+18,cy-11,w-17,cy+11},smallFont,signal);
    wchar_t label[64]{};GetWindowTextW(button,label,64);
    drawLineText(dc,label,{50,0,pillX-9,h},font,text);
    if(bitmap){
        BitBlt(target,0,0,w,h,dc,0,0,SRCCOPY);
        SelectObject(buffer,oldBitmap);DeleteObject(bitmap);
    }
    if(buffer)DeleteDC(buffer);
}

LRESULT CALLBACK callSwitchProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR checked){
    switch(msg){
    case BM_GETCHECK:return static_cast<LRESULT>(checked);
    case BM_SETCHECK:{
        if(wp==checked)return 0;
        SetWindowSubclass(hwnd,callSwitchProc,id,wp);
        const bool on=wp==BST_CHECKED;
        LPCWSTR action=GetDlgCtrlID(hwnd)==MuteCall?(on?L"Unmute microphone":L"Mute microphone"):
            (on?L"Use iPhone audio":L"Use PC audio");
        SetWindowTextW(hwnd,action);
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,hwnd,OBJID_CLIENT,CHILDID_SELF);
        InvalidateRect(hwnd,nullptr,FALSE);
        return 0;
    }
    case WM_ERASEBKGND:return 1;
    case WM_PRINTCLIENT:paintCallAction(hwnd,reinterpret_cast<HDC>(wp));return 0;
    }
    return DefSubclassProc(hwnd,msg,wp,lp);
}
HWND createCallSwitch(HWND parent,int id,LPCWSTR label){
    auto child=CreateWindowExW(0,L"BUTTON",label,WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,1,1,parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),nullptr,nullptr);
    SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
    SetWindowSubclass(child,callSwitchProc,2,BST_UNCHECKED);
    phonePointer::bind(child);
    return child;
}
void toggleDetails() {
    detailsVisible=!detailsVisible;
    ShowWindow(logBox,detailsVisible?SW_SHOW:SW_HIDE);
    for(int id:std::initializer_list<int>{Sound,Setup,ImportBackup,BackupHelp,UnlinkBackup})ShowWindow(GetDlgItem(window,id),detailsVisible?SW_HIDE:SW_SHOW);
    SetWindowTextW(GetDlgItem(window,Details),detailsVisible?L"Close details":L"Connection details");
    RECT client{};GetClientRect(window,&client);layoutShell(window,client.right,client.bottom);
}
LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: {
        window=hwnd;
        auto makeFont=[](int size,int weight,LPCWSTR family=nullptr){
            if(!family)family=weight>=FW_SEMIBOLD&&interSemiboldLoaded?L"Inter SemiBold":(interRegularLoaded?L"Inter":L"Segoe UI");
            return CreateFontW(-size,0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,family);
        };
        font=makeFont(15,FW_NORMAL);titleFont=makeFont(27,FW_SEMIBOLD);smallFont=makeFont(13,FW_NORMAL);numberFont=makeFont(26,FW_NORMAL);
        headingFont=makeFont(20,FW_SEMIBOLD);iconFont=makeFont(17,FW_NORMAL,L"Segoe Fluent Icons");letterFont=makeFont(10,FW_SEMIBOLD);
        BOOL dark=TRUE;DwmSetWindowAttribute(hwnd,20,&dark,sizeof(dark));int corner=2;DwmSetWindowAttribute(hwnd,33,&corner,sizeof(corner));
        DwmSetWindowAttribute(hwnd,35,&skin::bg,sizeof(skin::bg));
        auto button=[](int id,LPCWSTR label){return control(L"BUTTON",label,WS_TABSTOP,0,0,1,1,id);};
        button(CallsTab,L"Calls");button(TextsTab,L"Texts");button(ContactsTab,L"Contacts");
        HWND gear=button(SettingsTab,L"Settings");
        auto tooltip=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP,0,0,0,0,hwnd,nullptr,nullptr,nullptr);
        if(tooltip){
            static wchar_t hint[]=L"Settings";
            TOOLINFOW info{sizeof(info)};info.uFlags=TTF_IDISHWND|TTF_SUBCLASS;info.hwnd=hwnd;info.uId=reinterpret_cast<UINT_PTR>(gear);info.lpszText=hint;
            SendMessageW(tooltip,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&info));
        }
        connectionText=control(L"STATIC",L"Finding your iPhone...",SS_ENDELLIPSIS,0,0,1,1);
        devicesBox=control(L"COMBOBOX",L"",CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP,0,0,1,1,200);
        button(ConnectPhone,L"Connect");button(Pair,L"Pair phone");button(Refresh,L"Reconnect");
        button(DisconnectPhone,L"Disconnect");button(Sound,L"Sound settings");button(Setup,L"Windows setup");
        button(Details,L"Connection details");button(Discover,L"Discoverable");
        button(ImportBackup,L"Import iPhone backup\u2026");button(BackupHelp,L"Backup help");button(UnlinkBackup,L"Unlink backup");enableControl(UnlinkBackup,false);
        numberBox=control(L"EDIT",L"",ES_AUTOHSCROLL|WS_TABSTOP,0,0,1,1,201);
        SetWindowSubclass(numberBox,numberFieldProc,1,0);
        SendMessageW(numberBox,WM_SETFONT,reinterpret_cast<WPARAM>(numberFont),TRUE);
        SendMessageW(numberBox,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Phone number"));
        SendMessageW(numberBox,EM_SETLIMITTEXT,80,0);
        button(Backspace,L"Backspace");
        const wchar_t* keys[]={L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"8",L"9",L"*",L"0",L"#"};
        for(int i=0;i<12;++i)button(KeyStart+i,keys[i]);
        button(Dial,L"Call");button(Answer,L"Answer");button(EndCall,L"End call");button(Poll,L"Update call");
        createCallSwitch(hwnd,MuteCall,L"Mute microphone");
        createCallSwitch(hwnd,Audio,L"Use PC audio");
        button(RetryCallAudio,L"Retry PC audio");
        callInputTitle=control(L"STATIC",L"Phone line",SS_ENDELLIPSIS|SS_CENTERIMAGE|SS_NOPREFIX,0,0,1,1);
        SendMessageW(callInputTitle,WM_SETFONT,reinterpret_cast<WPARAM>(smallFont),TRUE);
        callInputText=control(L"STATIC",L"No phone connected",SS_ENDELLIPSIS|SS_CENTERIMAGE|SS_NOPREFIX,0,0,1,1);
        callText=control(L"STATIC",L"Ready for a call",SS_ENDELLIPSIS,0,0,1,1);SendMessageW(callText,WM_SETFONT,reinterpret_cast<WPARAM>(headingFont),TRUE);
        statusText=control(L"STATIC",L"Starting...",0,0,0,1,1);SendMessageW(statusText,WM_SETFONT,reinterpret_cast<WPARAM>(smallFont),TRUE);
        logBox=control(L"EDIT",L"",ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL,0,0,1,1,202);ShowWindow(logBox,SW_HIDE);
        createTextControls();createContacts();
        compact.create(hwnd);layoutReady=true;navigateTo(CallsTab);
        RECT content{};GetClientRect(hwnd,&content);layoutShell(hwnd,content.right,content.bottom);
        BLUETOOTH_FIND_RADIO_PARAMS p{sizeof(p)};auto find=BluetoothFindFirstRadio(&p,&radio);if(find)BluetoothFindRadioClose(find);
        status(hasIdentity()?L"Finding your iPhone automatically...":L"Open Start Phone.cmd to finish Windows setup.");
        updateControls();SetTimer(hwnd,2,12000,nullptr);SetTimer(hwnd,3,2000,nullptr);SetTimer(hwnd,4,20000,nullptr);
        crmHandoff::prepareFolders();SetTimer(hwnd,crmHandoff::timer,1000,nullptr);
        PostMessageW(hwnd,WM_COMMAND,Refresh,0);return 0;
    }
    case WM_GETMINMAXINFO: {
        DWORD style=static_cast<DWORD>(GetWindowLongPtrW(hwnd,GWL_STYLE));
        if((style&WS_POPUP)&&GetWindow(hwnd,GW_OWNER))return DefWindowProcW(hwnd,msg,wp,lp);
        RECT minRect{0,0,CompactView::minWidth,CompactView::minHeight};AdjustWindowRectEx(&minRect,style,FALSE,0);
        auto bounds=reinterpret_cast<MINMAXINFO*>(lp);bounds->ptMinTrackSize={minRect.right-minRect.left,minRect.bottom-minRect.top};return 0;
    }
    case WM_SIZE:
        if(wp!=SIZE_MINIMIZED)layoutShell(hwnd,LOWORD(lp),HIWORD(lp));
        return 0;
    case WM_HSCROLL:case WM_VSCROLL:
    case WM_MOUSEWHEEL:case WM_MOUSEHWHEEL:{
        const bool wheel=msg==WM_MOUSEWHEEL||msg==WM_MOUSEHWHEEL;
        const bool across=msg==WM_HSCROLL||msg==WM_MOUSEHWHEEL||(wheel&&(GET_KEYSTATE_WPARAM(wp)&MK_SHIFT));
        if(!wheel&&reinterpret_cast<HWND>(lp)!=(across?compact.horizontal:compact.vertical))break;
        if(across?compact.width==compact.pageWidth:compact.height==compact.pageHeight)break;
        int oldX=compact.x,oldY=compact.y;
        if(wheel)compact.scroll(across,SB_ENDSCROLL,GET_WHEEL_DELTA_WPARAM(wp)*(msg==WM_MOUSEHWHEEL?64:-64)/WHEEL_DELTA);
        else compact.scroll(across,LOWORD(wp));
        if(oldX!=compact.x||oldY!=compact.y){RECT r{};GetClientRect(hwnd,&r);layoutShell(hwnd,r.right,r.bottom);}
        return 0;
    }
    case WM_ERASEBKGND:return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;HDC paint=BeginPaint(hwnd,&ps);RECT client;GetClientRect(hwnd,&client);
        RECT canvas{0,0,std::max<long>(client.right,compact.width),std::max<long>(client.bottom,compact.height)};
        HDC dc=CreateCompatibleDC(paint);HBITMAP bitmap=CreateCompatibleBitmap(paint,canvas.right,canvas.bottom);HGDIOBJ previous=SelectObject(dc,bitmap);
        FillRect(dc,&canvas,background);
        paintShell(dc,canvas.right,canvas.bottom);
        FillRect(paint,&client,background);
        BitBlt(paint,0,0,compact.pageWidth,compact.pageHeight,dc,compact.x,compact.y,SRCCOPY);SelectObject(dc,previous);DeleteObject(bitmap);DeleteDC(dc);
        EndPaint(hwnd,&ps);return 0;
    }
    case WM_DRAWITEM: {
        auto item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);bool enabled=(item->itemState&ODS_DISABLED)==0;
        if(item->CtlID==MuteCall||item->CtlID==Audio){paintCallAction(item->hwndItem,item->hDC);return TRUE;}
        if(item->CtlID==205){drawConversationRow(*item);return TRUE;}
        if(drawContactItem(*item))return TRUE;
        using namespace skin;
        const auto id=item->CtlID;
        const bool isKey=id>=KeyStart&&id<KeyStart+12;
        const bool isTab=id==CallsTab||id==TextsTab||id==ContactsTab||id==SettingsTab;
        const bool selectedTab=static_cast<int>(id)==currentPage;
        const bool primary=id==Dial||id==SendText;
        const bool hot=phonePointer::hot(item->hwndItem);
        auto dc=item->hDC;RECT rect=item->rcItem;
        const int w=rect.right-rect.left,h=rect.bottom-rect.top;
        if(w<4||h<4)return TRUE;
        COLORREF fill=field,edge=stroke,text=ink;
        if(isTab){fill=selectedTab?selected:(id==SettingsTab?bg:panel);edge=selectedTab?RGB(98,65,52):fill;text=selectedTab?softAccent:muted;}
        if(isKey){fill=RGB(47,45,41);edge=RGB(68,65,58);}
        if(id==Backspace){fill=field;edge=field;text=muted;}
        if(primary){fill=accent;edge=fill;text=RGB(39,23,17);}
        if(id==EndCall){fill=RGB(65,42,39);edge=RGB(91,58,52);text=RGB(249,169,155);}
        if(id==Answer){fill=RGB(42,53,40);edge=RGB(68,82,61);text=RGB(176,214,161);}
        if(!enabled){fill=RGB(39,38,35);edge=RGB(51,49,45);text=RGB(142,136,127);}
        else if(item->itemState&ODS_SELECTED)fill=RGB(GetRValue(fill)*88/100,GetGValue(fill)*88/100,GetBValue(fill)*88/100);
        else if(hot)fill=RGB(std::min(255,GetRValue(fill)+10),std::min(255,GetGValue(fill)+10),std::min(255,GetBValue(fill)+10));
        if((item->itemState&ODS_FOCUS)&&!(item->itemState&ODS_NOFOCUSRECT))edge=accent;
        FillRect(dc,&rect,id==SettingsTab?background:(id==Backspace?fieldBackground:panelBackground));
        int radius=isKey?h/2:std::min(h/2,8);
        borderedBox(dc,0,0,w,h,radius,fill,edge);
        wchar_t label[128];GetWindowTextW(item->hwndItem,label,128);
        if(isKey){
            const wchar_t* letters[]={L"",L"A B C",L"D E F",L"G H I",L"J K L",L"M N O",L"P Q R S",L"T U V",L"W X Y Z",L"",L"",L""};
            const auto caption=letters[id-KeyStart];
            if(*caption&&h>=42){
                RECT num{0,(h-42)/2,w,(h-42)/2+30};drawLineText(dc,label,num,numberFont,text,DT_CENTER);
                RECT sub{0,num.bottom,w,num.bottom+12};drawLineText(dc,caption,sub,letterFont,muted,DT_CENTER);
            }else drawLineText(dc,label,rect,numberFont,text,DT_CENTER);
        }else if(id==Backspace||id==SettingsTab){
            drawLineText(dc,id==SettingsTab?L"\uE713":L"\uE750",rect,iconFont,text,DT_CENTER);
        }else{
            LPCWSTR glyph=nullptr;
            if(id==CallsTab||id==Dial)glyph=L"\uE717";
            if(id==TextsTab)glyph=L"\uE8F2";
            if(id==ContactsTab)glyph=L"\uE77B";
            if(id==SendText)glyph=L"\uE724";
            if(glyph){
                SelectObject(dc,font);SIZE measure{};GetTextExtentPoint32W(dc,label,lstrlenW(label),&measure);
                if(measure.cx+30<=w){
                    const int x=(w-static_cast<int>(measure.cx)-26)/2;
                    drawLineText(dc,glyph,{x,0,x+18,h},iconFont,text,DT_CENTER);
                    drawLineText(dc,label,{x+26,0,w-4,h},font,text);return TRUE;
                }
            }
            InflateRect(&rect,-4,0);drawLineText(dc,label,rect,font,text,DT_CENTER);
        }
        return TRUE;
    }
    case UI_TASK: {std::unique_ptr<std::function<void()>> task(reinterpret_cast<std::function<void()>*>(lp));if(!closing)(*task)();return 0;}
    case ACTIVATE_EXISTING:blueDock::activate(hwnd,static_cast<blueDock::Launch>(wp));if(!busy&&activeLine)pollCalls(false);return 0;
    case AUTO_CONNECT:if(busy){SetTimer(hwnd,5,300,nullptr);}else if(reconnect&&!activeLine)connectPhone();return 0;
    case WM_TIMER:
        if(wp==blueDock::attachTimer){blueDock::checkAttachment(hwnd);return 0;}
        if(wp==crmHandoff::timer){crmHandoff::tick();return 0;}
        if(wp==1){KillTimer(hwnd,1);restoreBluetooth();log(L"Discovery window ended; original Bluetooth visibility restored.");}
        if(wp==2&&!busy&&!activeLine&&reconnect&&(connectFailures<3||++retryTicks%5==0))scan(true);
        if(wp==3&&!busy&&activeLine){
            if(calls.empty())callPlayback::rememberSpeaker();
            pollCalls(false);
        }
        if(wp==3&&showingTexts&&!textBusy&&textNotifications&&textNotifications->events.exchange(0)>0)reloadTexts(false);
        if(wp==4&&showingTexts&&!textBusy&&!connectedName.empty())reloadTexts(false);
        if(wp==5&&!busy){KillTimer(hwnd,5);if(reconnect&&!activeLine)connectPhone();}
        return 0;
    case WM_COMMAND:
        if(handleContactCommand(LOWORD(wp),HIWORD(wp)))return 0;
        if(LOWORD(wp)==200&&HIWORD(wp)==CBN_SELCHANGE){updateControls();return 0;}
        if(LOWORD(wp)==205&&HIWORD(wp)==LBN_SELCHANGE){selectTextRow();return 0;}
        if((LOWORD(wp)==204||LOWORD(wp)==207)&&HIWORD(wp)==EN_CHANGE){updateTextControls();return 0;}
        try {
            switch(LOWORD(wp)) {
            case Discover:discover();break;
            case Pair:ShellExecuteW(hwnd,L"open",L"ms-settings:bluetooth",nullptr,nullptr,SW_SHOWNORMAL);break;
            case Sound:ShellExecuteW(hwnd,L"open",L"ms-settings:sound",nullptr,nullptr,SW_SHOWNORMAL);break;
            case Setup:ShellExecuteW(hwnd,L"open",L"ms-settings:developers",nullptr,nullptr,SW_SHOWNORMAL);break;
            case Details:toggleDetails();break;
            case CallsTab:case TextsTab:case SettingsTab:case ContactsTab:navigateTo(LOWORD(wp));break;
            case ImportBackup:importPhoneBackup();break;
            case UnlinkBackup:forgetPhoneBackup();break;
            case BackupHelp:ShellExecuteW(hwnd,L"open",L"https://support.apple.com/en-us/108967",nullptr,nullptr,SW_SHOWNORMAL);break;
            case RetryCallAudio:if(HIWORD(wp)==BN_CLICKED)retryPcAudio();break;
            case MuteCall:case Audio:if(HIWORD(wp)==BN_CLICKED)toggleCallSwitch(LOWORD(wp));break;
            case ReloadTexts:reloadTexts();break;
            case SendText:sendTextMessage();break;
            case OlderTexts:loadOlderTexts();break;
            case NewText:startNewText();break;
            case RenameChat:editContactName(true);break;
            case CancelName:editContactName(false);break;
            case SaveName:saveContactName();break;
            case KeepHistory:toggleHistory();break;
            case Backspace:SendMessageW(numberBox,EM_SETSEL,static_cast<WPARAM>(-1),-1);SendMessageW(numberBox,WM_CHAR,VK_BACK,0);break;
            case Refresh:if(!busy){reconnect=true;connectFailures=0;scan();}break;
            case ConnectPhone:if(!busy){connectFailures=0;connectPhone();}break;
            case DisconnectPhone:if(!busy && activeTransport){++callPollRevision;reconnect=false;phoneOffline();auto transport=activeTransport;activeLine=nullptr;calls.clear();work([transport]{transport.UnregisterApp();ui([]{activeTransport=nullptr;status(L"Disconnected. Select Connect when you want to reconnect.");});});}break;
            case Dial:if(!busy)dial();break;
            case Poll:if(!busy)pollCalls();break;
            case Answer:if(!busy){auto it=std::find_if(calls.begin(),calls.end(),[](auto const& c){return c.Status()==PhoneCallStatus::Incoming;});if(it!=calls.end()){auto c=*it;work([c]{c.AcceptIncoming();ui([]{status(L"Answering call...");});});}else status(L"There is no incoming call.");}break;
            case EndCall:if(!busy&&!calls.empty()){
                ++callPollRevision;auto c=calls.front();auto id=c.CallId();
                if(callAudio.call&&id==callAudio.id){callSharing::stop();callSharing::state.ending=true;}
                work([c]{
                    auto result=c.End();
                    ui([result,c]{
                        if(result!=PhoneCallOperationStatus::Succeeded){
                            status(L"Windows could not end the call. The call is still being monitored.");return;
                        }
                        calls.erase(std::remove(calls.begin(),calls.end(),c),calls.end());
                        if(calls.empty())SetWindowTextW(callText,L"Ready for a call");
                        status(calls.empty()?L"Call ended. Ready whenever you are.":L"Call ended.");
                    });
                });
            }break;
            default:if(LOWORD(wp)>=KeyStart&&LOWORD(wp)<KeyStart+12){const wchar_t* keys[]={L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"8",L"9",L"*",L"0",L"#"};SetFocus(numberBox);SendMessageW(numberBox,EM_SETSEL,static_cast<WPARAM>(-1),-1);SendMessageW(numberBox,EM_REPLACESEL,TRUE,reinterpret_cast<LPARAM>(keys[LOWORD(wp)-KeyStart]));}break;
            }
        }catch(hresult_error const& e){status(L"Windows API error: "+errorText(e));}
        return 0;
    case WM_CTLCOLORSTATIC: {
        HWND field=reinterpret_cast<HWND>(lp);auto dc=reinterpret_cast<HDC>(wp);
        SetTextColor(dc,field==callText||field==callInputText?skin::ink:skin::muted);
        if(field==statusText){SetBkColor(dc,skin::bg);return reinterpret_cast<LRESULT>(background);}
        SetBkColor(dc,skin::panel);return reinterpret_cast<LRESULT>(panelBackground);
    }
    case WM_CTLCOLOREDIT: SetTextColor(reinterpret_cast<HDC>(wp),skin::ink);SetBkColor(reinterpret_cast<HDC>(wp),skin::field);return reinterpret_cast<LRESULT>(fieldBackground);
    case WM_CTLCOLORLISTBOX:SetTextColor(reinterpret_cast<HDC>(wp),skin::ink);SetBkColor(reinterpret_cast<HDC>(wp),skin::panel);return reinterpret_cast<LRESULT>(panelBackground);
    case WM_CLOSE:
        if(library::importBusy){MessageBoxW(hwnd,L"Phone is reading the backup. Close the app after the import finishes.",L"Phone",MB_OK);return 0;}
        if(busy||textBusy||(contacts::syncing&&contacts::syncEpoch==library::profileEpoch)){MessageBoxW(hwnd,L"A Bluetooth operation is still running. Wait for its result before closing.",L"Phone",MB_OK);return 0;}
        DestroyWindow(hwnd);return 0;
    case WM_DESTROY:if(crmHandoff::active&&crmHandoff::active->dialed)crmHandoff::finish();closing=true;callSharing::stop();restoreBluetooth();if(radio)CloseHandle(radio);PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR args,int show) {
    init_apartment(apartment_type::single_threaded);
    wchar_t local[MAX_PATH];GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);
    auto data=std::filesystem::path(local)/L"BlueDial";std::filesystem::create_directories(data);logPath=data/L"session.log";
    preferencesPath=data/L"preferred-phone.txt";crmHandoff::folder=data/L"crm";
    {std::ifstream in(preferencesPath);std::string saved;std::getline(in,saved);if(!saved.empty())preferredDevice=to_hstring(saved).c_str();}
    if(std::wstring(args).find(L"--probe-messages")!=std::wstring::npos) {
        std::ofstream out(data/L"messaging-probe.txt");
        bool complete=false;
        std::thread worker([&]{init_apartment(apartment_type::multi_threaded);try{
            BLUETOOTH_DEVICE_SEARCH_PARAMS search{};search.dwSize=sizeof(search);search.fReturnAuthenticated=TRUE;search.fReturnRemembered=TRUE;
            BLUETOOTH_DEVICE_INFO info{};info.dwSize=sizeof(info);auto finder=BluetoothFindFirstDevice(&search,&info);std::wstring phone;
            if(finder){do{if(std::wstring(info.szName).find(L"iPhone")!=std::wstring::npos){phone=info.szName;break;}}while(BluetoothFindNextDevice(finder,&info));BluetoothFindDeviceClose(finder);}
            blueMessages::Notifications notifications;out<<"Message notification service: advertised\n";
            blueMessages::Client client;
            client.open(phone);
            out<<"MAP connection: accepted\n";
            out<<"Message notifications: "<<(client.enableNotifications()?"accepted":"polling fallback")<<"\n";
            auto reportBody=[&](char const* label,blueMessages::Entry const& entry){
                auto body=client.read(entry.handle);
                if(body==L"This message has no readable text." || body.empty()){
                    out<<label<<": no readable text\n";
                    return;
                }
                out<<label<<": "<<body.size()<<" UTF-16 code units (content omitted)\n";
            };
            auto first=client.listPage(L"inbox",0,6);
            out<<"Inbox first page: "<<first.entries.size()<<" entries, older page "<<(first.hasMore?"available":"unavailable")<<"\n";
            if(!first.entries.empty())reportBody("First message read",first.entries.front());
            if(first.hasMore){
                auto older=client.listPage(L"inbox",static_cast<uint16_t>(first.nextOffset),6);
                std::set<std::wstring> seen;
                for(auto const& entry:first.entries)seen.insert(entry.handle);
                size_t distinct=0;
                for(auto const& entry:older.entries)if(seen.insert(entry.handle).second){
                    if(++distinct==1)reportBody("Older message read",entry);
                }
                out<<"Inbox second page: "<<older.entries.size()<<" entries, "<<distinct<<" new, more "<<(older.hasMore?"yes":"no")<<"\n";
            }
            auto sent=client.listPage(L"sent",0,6);
            out<<"Sent folder: "<<(sent.available?"available":"unavailable")<<", first page "<<sent.entries.size()<<" entries, more "<<(sent.hasMore?"yes":"no")<<"\n";
            complete=true;
        }catch(std::exception const& e){out<<"Error: "<<e.what()<<std::endl;}catch(hresult_error const& e){out<<"Error: "<<to_string(errorText(e))<<std::endl;}});worker.join();return complete?0:1;
    }
    if(std::wstring(args).find(L"--probe-connection")!=std::wstring::npos) {
        std::ofstream out(data/L"connection-probe.txt");
        out<<"Phone connection probe (no dialing or answering)\nPackage identity: "<<(hasIdentity()?"yes":"no")<<std::endl;
        std::thread worker([&] {
            init_apartment(apartment_type::multi_threaded);
            try {
                auto list=waitFor(DeviceInformation::FindAllAsync(PhoneLineTransportDevice::GetDeviceSelector(PhoneLineTransport::Bluetooth)));
                out<<"Phone transports: "<<list.Size()<<std::endl;
                for(auto const& d:list) {
                    out<<"Device: "<<to_string(d.Name())<<std::endl;
                    auto transport=PhoneLineTransportDevice::FromId(d.Id());
                    auto access=waitFor(transport.RequestAccessAsync());
                    out<<"Access: "<<static_cast<int>(access)<<" (Allowed=1)"<<std::endl;
                    if(access!=DeviceAccessStatus::Allowed) continue;
                    bool before=transport.IsRegistered();
                    out<<"Registered before: "<<before<<std::endl;
                    transport.RegisterApp();
                    out<<"Registered after: "<<transport.IsRegistered()<<std::endl;
                    bool connected=waitFor(transport.ConnectAsync());
                    out<<"ConnectAsync: "<<connected<<std::endl;
                    if(!connected) {
                        transport.UnregisterApp();
                        out<<"Unregistered for reset: "<<!transport.IsRegistered()<<std::endl;
                        std::this_thread::sleep_for(std::chrono::seconds(2));
                        transport.RegisterApp();
                        out<<"Registered again: "<<transport.IsRegistered()<<std::endl;
                        connected=waitFor(transport.ConnectAsync());
                        out<<"ConnectAsync after reset: "<<connected<<std::endl;
                    }
                    out<<"Audio routing status: "<<static_cast<int>(transport.AudioRoutingStatus())<<" (CanRouteToLocalDevice=1)"<<std::endl;
                    // Check independently of the registration flag, to distinguish a
                    // stale flag from a real inability to connect or expose a line.
                    auto line=findLine(d.Id().c_str());
                    out<<"Matching dialable line: "<<static_cast<bool>(line)<<std::endl;
                    if(!before && transport.IsRegistered() && !line) {
                        transport.UnregisterApp();out<<"Removed unsuccessful probe registration"<<std::endl;
                    }
                }
            } catch(hresult_error const& e) {out<<"Error: "<<to_string(errorText(e))<<std::endl;}
            catch(std::exception const& e){out<<"Error: "<<e.what()<<std::endl;}
        });worker.join();out<<"Probe complete"<<std::endl;return 0;
    }
    // Headless diagnostics do not change radio settings, pair devices, register transports or place calls.
    if(std::wstring(args).find(L"--diagnose")!=std::wstring::npos) {
        std::ofstream out(data/L"diagnostics.txt");out<<"Package identity: "<<(hasIdentity()?"yes":"no")<<"\n";
        try {
            std::thread worker([&] {init_apartment(apartment_type::multi_threaded);
                try {auto selector=PhoneLineTransportDevice::GetDeviceSelector(PhoneLineTransport::Bluetooth);auto list=DeviceInformation::FindAllAsync(selector).get();out<<"Bluetooth phone transports: "<<list.Size()<<"\n";}
                catch(hresult_error const& e){out<<to_string(errorText(e))<<"\n";}
            });worker.join();
        }catch(hresult_error const& e){out<<to_string(errorText(e))<<"\n";return 1;}return 0;
    }
    if(std::wstring(args).find(L"--self-test")!=std::wstring::npos) {
        bool ok=normalizeNumber(L"+1 (212) 555-0123")==L"+12125550123" && normalizeNumber(L"+abc").empty() && normalizeNumber(L"12").empty() && normalizeNumber(L"123;456").empty() && normalizeNumber(L"1234567890123456").empty() && blueMessages::selfTest();
        bool storageOK=messageStore::selfTest();
        bool crmOK=crmHandoff::selfTest();
        // Exercise the same final mix used for calls, without opening an audio device.
        std::array<int16_t,2> voice{2400,-2400},output{};
        std::array<int32_t,2> desktop{};
        auto mix=[&]{return appAudio::streamDetail::mixPcm(reinterpret_cast<BYTE*>(output.data()),
            reinterpret_cast<BYTE const*>(voice.data()),desktop.data(),1);};
        bool micOnly=mix()==std::make_pair(false,true)&&output==voice;
        desktop={800,800};
        bool mixed=mix()==std::make_pair(true,true)&&output[0]==2800&&output[1]==-2000;
        std::ofstream report(data/L"self-test.txt");
        report<<(ok?"PASS":"FAIL")<<" number normalization and Bluetooth framing\n";
        report<<(storageOK?"PASS":"FAIL")<<" contact keys, per-device aliases and DPAPI message history\n";
        report<<(micOnly&&mixed?"PASS":"FAIL")<<" microphone alone and microphone mixed with desktop sound\n";
        report<<(crmOK?"PASS":"FAIL")<<" CRM dial request parsing\n";
        return ok&&storageOK&&micOnly&&mixed&&crmOK?0:1;
    }
    // Call activation launches the EXE again. Redirect it to the live window
    // before any discovery, device registration, or controls are created.
    auto launch=blueDock::launchReason();
    instanceMutex=CreateMutexW(nullptr,FALSE,L"Local\\BlueDial.MainWindow.v2");
    if(instanceMutex && GetLastError()==ERROR_ALREADY_EXISTS) {
        HWND existing=nullptr;
        for(int attempt=0;attempt<40&&!existing;++attempt){existing=FindWindowW(L"BlueDialWindow",nullptr);if(!existing)Sleep(50);}
        if(existing){DWORD owner=0;GetWindowThreadProcessId(existing,&owner);AllowSetForegroundWindow(owner);PostMessageW(existing,ACTIVATE_EXISTING,static_cast<WPARAM>(launch),0);}
        CloseHandle(instanceMutex);return existing?0:1;
    }
    SetProcessDPIAware();
    Gdiplus::GdiplusStartupInput gdiplusInput;ULONG_PTR graphicsToken=0;Gdiplus::GdiplusStartup(&graphicsToken,&gdiplusInput,nullptr);
    background=CreateSolidBrush(skin::bg);fieldBackground=CreateSolidBrush(skin::field);panelBackground=CreateSolidBrush(skin::panel);
    wchar_t executable[MAX_PATH]{};GetModuleFileNameW(instance,executable,MAX_PATH);
    auto fontsFolder=std::filesystem::path(executable).parent_path()/L"Assets"/L"Fonts";
    auto regularFile=fontsFolder/L"Inter-Regular.ttf",semiboldFile=fontsFolder/L"Inter-SemiBold.ttf";
    interRegularLoaded=AddFontResourceExW(regularFile.c_str(),FR_PRIVATE,nullptr)>0;
    interSemiboldLoaded=AddFontResourceExW(semiboldFile.c_str(),FR_PRIVATE,nullptr)>0;
    HICON icon=nullptr;
    {Gdiplus::Bitmap logo((std::filesystem::path(executable).parent_path()/L"Assets"/L"SmallLogo.png").c_str());if(logo.GetLastStatus()==Gdiplus::Ok)logo.GetHICON(&icon);}
    WNDCLASSW wc{};wc.lpfnWndProc=proc;wc.hInstance=instance;wc.hIcon=icon;wc.hCursor=LoadCursor(nullptr,IDC_ARROW);wc.hbrBackground=background;wc.lpszClassName=L"BlueDialWindow";RegisterClassW(&wc);
    DWORD windowStyle=WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN;
    POINT cursor{};GetCursorPos(&cursor);MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromPoint(cursor,MONITOR_DEFAULTTOPRIMARY),&monitor);
    const RECT workArea=monitor.rcWork;
    RECT dimensions{0,0,1160,790};AdjustWindowRect(&dimensions,windowStyle,FALSE);
    const int w=std::min(dimensions.right-dimensions.left,workArea.right-workArea.left);
    const int h=std::min(dimensions.bottom-dimensions.top,workArea.bottom-workArea.top);
    const int x=workArea.left+(workArea.right-workArea.left-w)/2,y=workArea.top+(workArea.bottom-workArea.top-h)/2;
    auto hwnd=CreateWindowW(wc.lpszClassName,L"Phone",windowStyle,x,y,w,h,nullptr,nullptr,instance,nullptr);
    if(!hwnd)return 1;
    if(launch==blueDock::Launch::Dock)blueDock::startHidden(hwnd);
    else {ShowWindow(hwnd,show);UpdateWindow(hwnd);}
    MSG msg;while(GetMessageW(&msg,nullptr,0,0)>0){
        if(!IsDialogMessageW(hwnd,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}
        if(compact.revealNewFocus(hwnd)){RECT r{};GetClientRect(hwnd,&r);layoutShell(hwnd,r.right,r.bottom);}
    }
    bindCallAudio(nullptr);textClient.reset();textNotifications.reset();
    DeleteObject(font);DeleteObject(titleFont);DeleteObject(smallFont);DeleteObject(numberFont);DeleteObject(headingFont);DeleteObject(iconFont);DeleteObject(letterFont);
    DeleteObject(background);DeleteObject(fieldBackground);DeleteObject(panelBackground);if(icon)DestroyIcon(icon);
    if(interRegularLoaded)RemoveFontResourceExW(regularFile.c_str(),FR_PRIVATE,nullptr);
    if(interSemiboldLoaded)RemoveFontResourceExW(semiboldFile.c_str(),FR_PRIVATE,nullptr);
    Gdiplus::GdiplusShutdown(graphicsToken);if(instanceMutex)CloseHandle(instanceMutex);return 0;
}
