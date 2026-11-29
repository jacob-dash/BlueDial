#pragma once
#include "message_store.h"
#include "conversations.h"
#include <optional>
#include "library.h"
void maybeRestoreBackup();
void showMessageFiles(std::wstring const& id);
void updateContactDirectory();
void onDirectoryConnected();
void attachToDraft();
void startHandoff(std::filesystem::path const& path,std::wstring const& recipient,std::wstring const& caption);
void sendTextMessage();

namespace texts {
using blueMessages::Entry;
using messageStore::Strings;
struct Folder {
    uint32_t offset=0;
    bool loaded=false, more=true, available=true;
    std::wstring lastFirst, headFirst;
};
struct Conversation {
    std::wstring key,title,address,latest;
    std::vector<std::wstring> handles;
    blueChat::Row row;
};
messageStore::History history;
Strings aliases,drafts;
std::set<std::wstring> failedReads, listedHandles;
std::vector<Conversation> chats;
Folder inbox,sent;
HWND nameEdit=nullptr;
std::wstring profileId,selected,newAddress;
std::filesystem::path historyFile,namesFile;
bool newConversation=false,renaming=false,keep=false,needsRefresh=false,historyDirty=false,storageError=false;
bool sending=false;
unsigned generation=0;
struct PendingSend {unsigned generation;std::wstring key,number,body;std::filesystem::path file;};
std::optional<PendingSend> pendingSend;
bool online(){return !connectedName.empty()&&!profileId.empty();}
Conversation const* current(){
    for(auto const& chat:chats)if(chat.key==selected)return &chat;
    return nullptr;
}
std::wstring recipient(){auto chat=current();return newConversation?inputText(recipientBox):(chat?chat->address:L"");}
std::wstring draftKey(){return newConversation?L"":selected;}
std::filesystem::path activeFile(){
    auto it=library::draftFiles.find(draftKey());
    return it==library::draftFiles.end()?std::filesystem::path{}:it->second;
}
void redrawHeader(){
    if(!showingTexts)return;
    RECT r{};GetClientRect(window,&r);r.top=80-compact.y;r.bottom=164-compact.y;InvalidateRect(window,&r,FALSE);
}
void saveHistory(){
    if(!keep||!historyDirty||storageError)return;
    try{messageStore::saveHistory(historyFile,history);historyDirty=false;}
    catch(std::exception const& e){storageError=true;status(to_hstring(e.what()).c_str());}
}
bool sameMessage(Entry const& a,Entry const& b){
    return a.folder==b.folder && a.from==b.from && a.to==b.to && a.time==b.time && a.subject==b.subject
        && a.senderName==b.senderName && a.recipientName==b.recipientName && a.attachmentSize==b.attachmentSize && a.messageType==b.messageType;
}
bool merge(Entry e){
    if(e.handle.empty())return false;
    auto found=history.messages.find(e.handle);
    if(found!=history.messages.end() && sameMessage(found->second,e))return false;
    if(found!=history.messages.end() && (messageStore::key(found->second)!=messageStore::key(e) ||
       found->second.folder!=e.folder || found->second.time!=e.time || found->second.subject!=e.subject)){
        history.bodies.erase(e.handle);
        failedReads.erase(e.handle);
    }
    history.messages[e.handle]=std::move(e);historyDirty=true;return true;
}
void drawTranscript(){
    auto chat=current();std::vector<blueChat::Bubble> bubbles;
    if(chat&&!newConversation){
        size_t first=chat->handles.size()>library::visibleCount?chat->handles.size()-library::visibleCount:0;
        for(size_t i=first;i<chat->handles.size();++i){
            auto const& id=chat->handles[i];
            auto const& e=history.messages.at(id);bool outgoing=e.folder==L"sent";
            auto body=history.bodies.find(id);bool full=body!=history.bodies.end();
            auto content=full?body->second:e.subject;
            auto sender=library::groupSenders.find(id);
            std::wstring caption=outgoing?L"You":(sender==library::groupSenders.end()?chat->title:sender->second);
            auto time=messageStore::timeLabel(e.time);if(!time.empty())caption+=L"  \u00b7  "+time;
            if(!full){
                bool unavailable=failedReads.count(id)!=0||!listedHandles.count(id)||!online();
                if(!content.empty())caption+=unavailable?L"  \u00b7  Preview only":L"  \u00b7  Preview";
                if(content.empty())content=unavailable?L"Message content unavailable.":L"Reading message\u2026";
            }
            std::wstring fileLabel;
            if(auto files=library::importedFiles.find(id);files!=library::importedFiles.end()&&!files->second.empty())
                fileLabel=files->second.size()==1?L"File  \u00b7  "+files->second.front().name:std::to_wstring(files->second.size())+L" attachments";
            else if(e.attachmentSize||library::sessionFiles.count(id))fileLabel=L"View attachments";
            if(content.empty())content=fileLabel.empty()?L"No text in this message.":L"Attachment";
            bubbles.push_back({id,content,caption,outgoing,fileLabel});
        }
    }
    blueChat::setTranscript(messageView,newConversation?L"":selected,bubbles,
        newConversation?L"Your new conversation will appear here.":(online()?L"Choose a conversation to read its messages.":L"Connect your iPhone to see your conversations."));
}
void showEdits(){
    if(!nameEdit)return;
    ShowWindow(recipientBox,showingTexts&&newConversation?SW_SHOW:SW_HIDE);
    for(int id:std::initializer_list<int>{208,SaveName,CancelName})ShowWindow(GetDlgItem(window,id),showingTexts&&renaming?SW_SHOW:SW_HIDE);
    ShowWindow(GetDlgItem(window,RenameChat),showingTexts&&!newConversation&&!renaming&&current()?SW_SHOW:SW_HIDE);
    ShowWindow(GetDlgItem(window,library::olderInChat),showingTexts&&!renaming&&!newConversation&&current()&&current()->handles.size()>library::visibleCount?SW_SHOW:SW_HIDE);
    redrawHeader();
}
void rebuild(){
    std::map<std::wstring,Conversation> groups;
    // A backup and a live MAP listing can describe the same message under different IDs.
    // Match full bodies, peer, direction and timestamp. Preserve repeats within each source.
    using Signature=std::tuple<std::wstring,std::wstring,std::wstring,std::wstring>;
    std::map<Signature,int> backupMatches;
    if(!library::backupPath.empty()){
        std::set<Signature> live;
        for(auto const& [id,e]:history.messages)if(!library::imported(id)&&history.bodies.count(id))
            live.emplace(messageStore::key(e),e.folder,e.time,history.bodies.at(id));
        for(auto const& [id,e]:history.messages)if(library::imported(id)&&history.bodies.count(id)){
            Signature sig{messageStore::key(e),e.folder,e.time,history.bodies.at(id)};
            if(live.count(sig))++backupMatches[sig];
        }
    }
    for(auto const& [handle,e]:history.messages){
        auto key=messageStore::key(e);
        if(!backupMatches.empty()&&!library::imported(handle)&&history.bodies.count(handle)){
            auto it=backupMatches.find({key,e.folder,e.time,history.bodies.at(handle)});
            if(it!=backupMatches.end()&&it->second>0){--it->second;continue;}
        }
        auto& chat=groups[key];chat.key=key;
        chat.handles.push_back(handle);
    }
    std::vector<Conversation> updated;
    for(auto& [key,chat]:groups){
        std::sort(chat.handles.begin(),chat.handles.end(),[](auto const& a,auto const& b){
            auto const& ta=history.messages.at(a).time;auto const& tb=history.messages.at(b).time;return ta==tb?a<b:ta<tb;
        });
        auto const& last=history.messages.at(chat.handles.back());
        chat.latest=last.time;chat.address=messageStore::peer(last);
        auto alias=aliases.find(key);
        if(alias!=aliases.end())chat.title=alias->second;
        if(chat.title.empty())chat.title=library::nameFor(key);
        for(auto i=chat.handles.rbegin();chat.title.empty()&&i!=chat.handles.rend();++i){
            auto const& msg=history.messages.at(*i);chat.title=msg.folder==L"sent"?msg.recipientName:msg.senderName;
        }
        if(chat.title.empty())chat.title=chat.address.empty()?L"Unknown sender":chat.address;
        auto full=history.bodies.find(last.handle);auto preview=last.subject;
        if(full!=history.bodies.end())preview=full->second.substr(0,180);
        for(auto& c:preview)if(c==L'\r'||c==L'\n'||c==L'\t')c=L' ';
        chat.row={chat.title,(last.folder==L"sent"?L"You: ":L"")+preview};
        updated.push_back(std::move(chat));
    }
    std::sort(updated.begin(),updated.end(),[](auto const& a,auto const& b){return a.latest==b.latest?a.key<b.key:a.latest>b.latest;});
    bool changed=updated.size()!=chats.size();
    for(size_t i=0;!changed && i<updated.size();++i)changed=updated[i].key!=chats[i].key || updated[i].row.name!=chats[i].row.name || updated[i].row.preview!=chats[i].row.preview;
    chats=std::move(updated);
    if(!newConversation&&!current())selected=chats.empty()?L"":chats.front().key;
    int index=-1;for(size_t i=0;i<chats.size();++i)if(chats[i].key==selected&&!newConversation)index=static_cast<int>(i);
    if(changed){
        int top=static_cast<int>(SendMessageW(messageList,LB_GETTOPINDEX,0,0));
        SendMessageW(messageList,WM_SETREDRAW,FALSE,0);SendMessageW(messageList,LB_RESETCONTENT,0,0);
        for(auto const& chat:chats)SendMessageW(messageList,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(chat.title.c_str()));
        SendMessageW(messageList,LB_SETCURSEL,index,0);if(top>0)SendMessageW(messageList,LB_SETTOPINDEX,top,0);
        SendMessageW(messageList,WM_SETREDRAW,TRUE,0);InvalidateRect(messageList,nullptr,FALSE);
    }else if(SendMessageW(messageList,LB_GETCURSEL,0,0)!=index)SendMessageW(messageList,LB_SETCURSEL,index,0);
    drawTranscript();showEdits();updateTextControls();updateContactDirectory();
}
}

void pumpTexts();
void reloadTexts(bool manual=true);
void textWork(std::function<void()> action){
    if(textBusy)return;
    auto gen=texts::generation;textBusy=true;updateTextControls();
    std::thread([action=std::move(action),gen]{
        try{init_apartment(apartment_type::multi_threaded);action();}
        catch(std::exception const& e){
            textClient.reset();auto error=to_hstring(e.what());
            ui([error,gen]{if(gen==texts::generation)status(L"Texts: "+std::wstring(error.c_str()));});
        }catch(hresult_error const& e){
            textClient.reset();auto error=errorText(e);
            ui([error,gen]{if(gen==texts::generation)status(L"Texts: "+error);});
        }
        ui([]{
            textBusy=false;updateTextControls();
            if(texts::pendingSend){
                auto p=std::move(*texts::pendingSend);texts::pendingSend.reset();
                if(showingTexts&&p.generation==texts::generation&&p.key==texts::draftKey()&&p.number==normalizeNumber(texts::recipient())
                   &&p.body==inputText(composeBox)&&p.file==texts::activeFile())sendTextMessage();
            }
            pumpTexts();
        });
    }).detach();
}
void updateTextControls(){
    using namespace texts;if(!nameEdit||!messageView)return;
    bool ready=online(),canLoad=inbox.loaded&&(inbox.more||sent.more);
    enableControl(ReloadTexts,ready&&!textBusy);
    enableControl(OlderTexts,ready&&!textBusy&&canLoad);
    setTextIfChanged(GetDlgItem(window,OlderTexts),inbox.loaded&&!canLoad?L"History loaded":L"Load earlier");
    auto path=activeFile();
    bool handoff=!path.empty()&&(!ready||!library::canPushFiles||library::largeFiles.count(path)||normalizeNumber(recipient()).empty());
    bool destination=!normalizeNumber(recipient()).empty();
    enableControl(SendText,handoff||(ready&&!textBusy&&destination&&(GetWindowTextLengthW(composeBox)>0||!path.empty())));
    enableControl(library::attach,newConversation||current());
    setTextIfChanged(GetDlgItem(window,SendText),handoff?L"On iPhone":L"Send");
    setTextIfChanged(GetDlgItem(window,library::attach),path.empty()?L"Attach":L"Remove");
    enableControl(KeepHistory,!profileId.empty());
    setTextIfChanged(GetDlgItem(window,KeepHistory),keep?L"History saved on PC":L"Keep history on PC");
}
void openMessageProfile(std::wstring const& device){
    using namespace texts;
    if(profileId!=device){
        ++generation;profileId=device;history={};aliases.clear();drafts.clear();failedReads.clear();listedHandles.clear();newAddress.clear();
        selected.clear();newConversation=false;renaming=false;historyDirty=false;storageError=false;inbox={};sent={};
        auto prefix=messageStore::profile(device);
        library::reset(preferencesPath.parent_path(),prefix);
        historyFile=preferencesPath.parent_path()/(L"history-"+prefix+L".dat");
        namesFile=preferencesPath.parent_path()/(L"names-"+prefix+L".dat");
        keep=std::filesystem::exists(historyFile);
        try{if(keep)history=messageStore::loadHistory(historyFile);}
        catch(std::exception const& e){storageError=true;status(to_hstring(e.what()).c_str());}
        try{if(std::filesystem::exists(namesFile))aliases=messageStore::loadNames(namesFile);}
        catch(std::exception const& e){status(to_hstring(e.what()).c_str());}
        if(composeBox){SetWindowTextW(composeBox,L"");SetWindowTextW(recipientBox,L"");rebuild();}
    }
    if(showingTexts){maybeRestoreBackup();needsRefresh=true;pumpTexts();}
    if(!connectedName.empty())onDirectoryConnected();
}
void phoneOffline(){
    ++texts::generation;connectedName.clear();texts::needsRefresh=false;library::canPushFiles=false;
    if(!textBusy){textClient.reset();textClientPhone.clear();}
    if(showingTexts)texts::drawTranscript();updateTextControls();
}
bool applyPage(texts::Folder& cursor,blueMessages::Page const& page,bool earlier){
    bool changed=false;for(auto const& e:page.entries){texts::listedHandles.insert(e.handle);changed=texts::merge(e)||changed;}
    auto first=page.entries.empty()?L"":page.entries.front().handle;
    bool newHead=!earlier && cursor.headFirst!=first;
    if(!earlier)cursor.headFirst=first;
    if(!cursor.loaded||earlier||!page.available){
        bool ignoredOffset=earlier&&!first.empty()&&first==cursor.lastFirst;
        cursor.offset=page.nextOffset;cursor.more=page.available&&page.hasMore&&!ignoredOffset;
        cursor.lastFirst=first;cursor.loaded=true;cursor.available=page.available;
    }else if(!cursor.more&&page.hasMore&&newHead){
        // A previously exhausted folder can grow after the user receives new messages.
        cursor.more=true;cursor.offset=page.nextOffset;cursor.lastFirst=first;
    }
    return changed;
}
void fetchListing(bool earlier,bool manual){
    using namespace texts;if(!online()||textBusy)return;
    auto phone=connectedName;auto gen=generation;auto incoming=inbox,outgoing=sent;
    auto progress=earlier?L"Reading earlier messages from your iPhone\u2026":L"Reading conversations from your iPhone\u2026";
    if(manual)status(progress);
    textWork([phone,gen,incoming,outgoing,earlier,manual,progress]{
        auto& client=messageClient(phone);
        std::optional<blueMessages::Page> in,out;
        if(!earlier||incoming.more)in=client.listPage(L"inbox",static_cast<uint16_t>(earlier?incoming.offset:0),earlier?24:8);
        if((!earlier&&outgoing.available)||(earlier&&outgoing.more))out=client.listPage(L"sent",static_cast<uint16_t>(earlier?outgoing.offset:0),earlier?24:8);
        bool canPush=client.canSendAttachments();
        ui([in=std::move(in),out=std::move(out),gen,earlier,manual,canPush,progress]{
            if(gen!=generation)return;
            library::canPushFiles=canPush;
            bool changed=in&&applyPage(inbox,*in,earlier);
            if(out)changed=applyPage(sent,*out,earlier)||changed;
            if(changed||manual||(!current()&&!newConversation))rebuild();
            saveHistory();updateTextControls();
            if(manual&&inputText(statusText)==progress)setTextIfChanged(statusText,L"");
        });
    });
}
void reloadTexts(bool manual){
    if(manual)texts::failedReads.clear();
    if(textBusy){if(manual)texts::needsRefresh=true;return;}
    fetchListing(false,manual);
}
void loadOlderTexts(){fetchListing(true,true);}
void pumpTexts(){
    using namespace texts;if(textBusy||!showingTexts||!online())return;
    if(needsRefresh){needsRefresh=false;reloadTexts(true);return;}
    auto needsBody=[](std::wstring const& id){return listedHandles.count(id)&&!history.bodies.count(id)&&!failedReads.count(id);};
    std::wstring id;
    if(auto chat=current();chat&&!newConversation){
        auto next=std::find_if(chat->handles.rbegin(),chat->handles.rend(),needsBody);
        if(next!=chat->handles.rend())id=*next;
    }
    // Opted-in archives also collect the bodies of other listed conversations while Texts is open.
    if(id.empty()&&keep&&!storageError){
        for(auto const& [handle,entry]:history.messages)if(needsBody(handle)){id=handle;break;}
    }
    if(id.empty())return;
    auto phone=connectedName;auto gen=generation;failedReads.insert(id);
    textWork([phone,id,gen]{
        auto body=messageClient(phone).read(id);
        ui([id,body=std::move(body),gen]{
            if(gen!=generation)return;
            if(!body.empty()){history.bodies[id]=body;failedReads.erase(id);historyDirty=true;}
            rebuild();saveHistory();
        });
    });
}
void moveToChat(std::wstring key,bool newChat){
    using namespace texts;
    if(newConversation==newChat && selected==key){pumpTexts();return;}
    drafts[newConversation?L"":selected]=inputText(composeBox);if(newConversation)newAddress=inputText(recipientBox);
    selected=std::move(key);newConversation=newChat;renaming=false;
    library::visibleCount=80;
    setTextIfChanged(composeBox,drafts[newConversation?L"":selected]);setTextIfChanged(recipientBox,newConversation?newAddress:L"");
    rebuild();pumpTexts();
}
void selectTextRow(){
    int i=static_cast<int>(SendMessageW(messageList,LB_GETCURSEL,0,0));
    if(i>=0&&static_cast<size_t>(i)<texts::chats.size())moveToChat(texts::chats[i].key,false);
}
void startNewText(){moveToChat(L"",true);SetFocus(recipientBox);}
void editContactName(bool edit){
    using namespace texts;auto chat=current();
    if(edit&&(!chat||newConversation))return;
    renaming=edit;if(edit){setTextIfChanged(nameEdit,chat->title);}
    showEdits();if(edit){SetFocus(nameEdit);SendMessageW(nameEdit,EM_SETSEL,0,-1);}else SetFocus(messageList);
}
void saveContactName(){
    using namespace texts;if(!renaming||!current())return;
    auto name=messageStore::trim(inputText(nameEdit));auto changed=aliases;
    if(name.empty())changed.erase(selected);else changed[selected]=name;
    try{messageStore::saveNames(namesFile,changed);}
    catch(std::exception const& e){status(to_hstring(e.what()).c_str());return;}
    aliases=std::move(changed);renaming=false;rebuild();SetFocus(messageList);
    status(L"Conversation name saved on this PC.");
}
void toggleHistory(){
    using namespace texts;if(profileId.empty())return;
    if(keep){
        if(MessageBoxW(window,L"Delete the saved message history for this iPhone from this PC? The messages on your iPhone stay available there.",L"Stop saving history",MB_OKCANCEL|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDOK)return;
        std::error_code ec;std::filesystem::remove(historyFile,ec);if(ec){status(L"Windows could not remove the saved history.");return;}
        keep=false;storageError=false;status(L"Saved history removed. This session's loaded messages are still visible.");
    }else{
        try{messageStore::saveHistory(historyFile,history);}
        catch(std::exception const& e){status(to_hstring(e.what()).c_str());return;}
        keep=true;historyDirty=false;storageError=false;status(L"Loaded messages and previews will be saved on this PC, encrypted for your Windows account.");
    }
    updateTextControls();pumpTexts();
}
void sendTextMessage(){
    using namespace texts;if(sending)return;
    auto number=normalizeNumber(recipient()),body=inputText(composeBox),phone=connectedName;
    auto path=activeFile();
    if(!path.empty()&&(!online()||!library::canPushFiles||library::largeFiles.count(path)||number.empty())){
        startHandoff(path,number,body);return;
    }
    if(number.empty()||(messageStore::trim(body).empty()&&path.empty())){status(L"Enter a phone number and a message or attachment.");return;}
    if(!online()){status(L"Connect your iPhone to send a message.");return;}
    if(textBusy){pendingSend=PendingSend{generation,draftKey(),number,body,path};status(L"Sending when Bluetooth is ready\u2026");return;}
    auto gen=generation;auto oldKey=newConversation?L"":selected;
    status(L"Sending through your iPhone\u2026");
    sending=true;
    textWork([number,body,phone,gen,oldKey,path]{
        struct Finish{~Finish(){ui([]{texts::sending=false;});}} finish;
        auto& client=messageClient(phone);std::wstring handle;blueMessages::Attachment attachment;
        if(path.empty())handle=client.send(number,body);
        else{
            std::ifstream file(path,std::ios::binary|std::ios::ate);auto size=file.tellg();
            if(size<=0||size>static_cast<std::streamoff>(blueMessages::maxAttachmentBytes))throw std::runtime_error("The file has changed or is too large for Bluetooth.");
            attachment.name=path.filename().wstring();attachment.mime=blueMessages::attachmentMime(attachment.name);
            attachment.data.resize(static_cast<size_t>(size));file.seekg(0);
            if(!file.read(reinterpret_cast<char*>(attachment.data.data()),size))throw std::runtime_error("The selected file could not be read.");
            handle=client.sendAttachment(number,body,attachment);
        }
        ui([number,body,handle,gen,oldKey,path,attachment=std::move(attachment)]() mutable {
            if(gen!=generation)return;
            auto id=handle.empty()?L"local-"+std::to_wstring(GetTickCount64()):handle;
            Entry e{id,L"",number,body,messageStore::mapTimeNow(),L"sent",L"",L""};
            if(!path.empty()){e.attachmentSize=static_cast<uint32_t>(attachment.data.size());e.messageType=L"MMS";if(e.subject.empty())e.subject=attachment.name;}
            merge(e);history.bodies[id]=body;
            if(!path.empty())library::sessionFiles[id].push_back(std::move(attachment));
            if((newConversation?L"":selected)==oldKey&&inputText(composeBox)==body&&normalizeNumber(recipient())==number&&activeFile()==path){
                drafts.erase(oldKey);SetWindowTextW(composeBox,L"");if(newConversation)newAddress.clear();
                library::draftFiles.erase(oldKey);
                newConversation=false;renaming=false;selected=messageStore::key(e);
            }else if(drafts[oldKey]==body)drafts.erase(oldKey);
            rebuild();saveHistory();status(L"Your iPhone accepted the message for sending.");
        });
    });
}
inline LRESULT scrollDraft(HWND hwnd,WPARAM wp,LPARAM lp,HWND transcript,int& remainder){
    RECT format{};SendMessageW(hwnd,EM_GETRECT,0,reinterpret_cast<LPARAM>(&format));
    HDC dc=GetDC(hwnd);
    auto oldFont=SelectObject(dc,reinterpret_cast<HFONT>(SendMessageW(hwnd,WM_GETFONT,0,0)));
    TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,oldFont);ReleaseDC(hwnd,dc);
    int visibleLines=std::max(1L,(format.bottom-format.top)/std::max(1L,metrics.tmHeight));
    int lines=static_cast<int>(SendMessageW(hwnd,EM_GETLINECOUNT,0,0));
    int first=static_cast<int>(SendMessageW(hwnd,EM_GETFIRSTVISIBLELINE,0,0));
    int delta=GET_WHEEL_DELTA_WPARAM(wp);
    if((delta>0&&first==0)||(delta<0&&first+visibleLines>=lines)){
        remainder=0;
        return SendMessageW(transcript,WM_MOUSEWHEEL,wp,lp);
    }
    UINT setting=3;SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&setting,0);
    int step=setting==WHEEL_PAGESCROLL?visibleLines:static_cast<int>(std::min(100u,setting));
    int units=remainder+delta*step;
    remainder=units%WHEEL_DELTA;
    if(units/WHEEL_DELTA)SendMessageW(hwnd,EM_LINESCROLL,0,-units/WHEEL_DELTA);
    return 0;
}
LRESULT CALLBACK composeProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
    static int wheelRemainder=0; // One composer in the main window.
    if(msg==WM_SETTEXT)wheelRemainder=0;
    if(msg==WM_MOUSEWHEEL)return scrollDraft(hwnd,wp,lp,messageView,wheelRemainder);
    if(msg==WM_IME_STARTCOMPOSITION)SetPropW(hwnd,L"BlueDial.Composition",reinterpret_cast<HANDLE>(1));
    if(msg==WM_IME_ENDCOMPOSITION)RemovePropW(hwnd,L"BlueDial.Composition");
    if(msg==WM_GETDLGCODE&&lp&&reinterpret_cast<MSG*>(lp)->wParam==VK_RETURN)return DLGC_WANTALLKEYS;
    if(msg==WM_KEYDOWN&&wp==VK_RETURN&&!(GetKeyState(VK_SHIFT)&0x8000)&&!GetPropW(hwnd,L"BlueDial.Composition")){
        if((lp&(1LL<<30))==0)sendTextMessage();return 0;
    }
    if(msg==WM_CHAR&&wp==L'\r'&&!(GetKeyState(VK_SHIFT)&0x8000)&&!GetPropW(hwnd,L"BlueDial.Composition"))return 0;
    return DefSubclassProc(hwnd,msg,wp,lp);
}
void drawConversationRow(DRAWITEMSTRUCT const& item){
    if(item.itemID<texts::chats.size())blueChat::drawRow(item,texts::chats[item.itemID].row,font,smallFont);
}
LRESULT CALLBACK nameEditProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
    if(msg==WM_GETDLGCODE && lp){
        auto key=reinterpret_cast<MSG*>(lp)->wParam;
        if(key==VK_RETURN||key==VK_ESCAPE)return DLGC_WANTALLKEYS;
    }
    if(msg==WM_KEYDOWN&&(wp==VK_RETURN||wp==VK_ESCAPE)){
        SendMessageW(window,WM_COMMAND,wp==VK_RETURN?SaveName:CancelName,0);return 0;
    }
    return DefSubclassProc(hwnd,msg,wp,lp);
}
struct TextLayout{
    int left=20,top=80,side,thread,right,bottom,composer;
    TextLayout(int w,int h):side(std::clamp(w/4,222,310)),thread(left+side+12),right(w-20),bottom(h-56),composer(bottom-87){}
};
void createTextControls(){
    auto edit=[](DWORD style,int id){return control(L"EDIT",L"",style|WS_TABSTOP,0,0,1,1,id);};
    auto button=[](LPCWSTR label,int id){control(L"BUTTON",label,WS_TABSTOP,0,0,1,1,id);};
    messageList=control(L"LISTBOX",L"",LBS_NOTIFY|LBS_OWNERDRAWFIXED|LBS_HASSTRINGS|LBS_NOINTEGRALHEIGHT|WS_VSCROLL|WS_TABSTOP,0,0,1,1,205);
    SendMessageW(messageList,LB_SETITEMHEIGHT,0,62);
    messageView=blueChat::createTranscript(window,206,font,smallFont);
    if(auto s=blueChat::detail::state(messageView))s->files=showMessageFiles;
    recipientBox=edit(ES_AUTOHSCROLL,204);SendMessageW(recipientBox,EM_SETLIMITTEXT,50,0);
    SendMessageW(recipientBox,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Recipient phone number"));
    composeBox=edit(ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN,207);
    SendMessageW(composeBox,EM_SETLIMITTEXT,4000,0);
    SetWindowSubclass(composeBox,composeProc,1,0);
    texts::nameEdit=edit(ES_AUTOHSCROLL,208);SendMessageW(texts::nameEdit,EM_SETLIMITTEXT,80,0);
    SendMessageW(texts::nameEdit,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Conversation name"));
    SetWindowSubclass(texts::nameEdit,nameEditProc,1,0);
    button(L"New",NewText);button(L"Refresh",ReloadTexts);button(L"Load earlier",OlderTexts);
    button(L"Keep history on PC",KeepHistory);button(L"Edit name",RenameChat);button(L"Save",SaveName);button(L"Cancel",CancelName);button(L"Send",SendText);
    button(L"Attach",library::attach);button(L"Earlier",library::olderInChat);
    for(int id:std::initializer_list<int>{204,205,206,207,208,NewText,ReloadTexts,OlderTexts,KeepHistory,RenameChat,SaveName,CancelName,SendText,library::attach,library::olderInChat})ShowWindow(GetDlgItem(window,id),SW_HIDE);
    openMessageProfile(preferredDevice.empty()?L"offline-library":preferredDevice);
}
void layoutTexts(int w,int h){
    if(!texts::nameEdit)return;TextLayout l(w,h);
    auto place=[](int id,int x,int y,int w,int h){SetWindowPos(GetDlgItem(window,id),nullptr,x-compact.x,y-compact.y,std::max(w,1),std::max(h,1),SWP_NOZORDER|SWP_NOACTIVATE);};
    int sideInner=l.side-24,older=sideInner*55/100;
    place(NewText,l.left+l.side-74,l.top+14,60,32);
    place(205,l.left+6,l.top+59,l.side-12,l.bottom-l.top-154);
    place(OlderTexts,l.left+12,l.bottom-84,older,32);place(ReloadTexts,l.left+18+older,l.bottom-84,sideInner-older-6,32);
    place(KeepHistory,l.left+12,l.bottom-44,sideInner,32);
    int inside=l.right-l.thread-40;
    place(204,l.thread+24,l.top+40,inside-12,24);
    place(RenameChat,l.right-112,l.top+20,92,33);
    place(library::olderInChat,l.right-190,l.top+20,72,33);
    place(208,l.thread+23,l.top+36,inside-156,24);
    place(SaveName,l.right-156,l.top+29,62,34);place(CancelName,l.right-88,l.top+29,72,34);
    place(206,l.thread+7,l.top+79,l.right-l.thread-14,l.composer-l.top-84);
    place(207,l.thread+24,l.composer+29,inside-196,40);
    place(library::attach,l.right-184,l.composer+23,72,37);
    place(SendText,l.right-106,l.composer+23,86,37);
}
void paintTexts(HDC dc,int w,int h){
    using namespace texts;TextLayout l(w,h);
    auto box=[&](int x,int y,int width,int height,int radius,COLORREF fill,COLORREF edge){
        rounded(dc,x,y,width,height,radius,edge);rounded(dc,x+1,y+1,width-2,height-2,radius-1,fill);
    };
    auto label=[&](std::wstring const& s,RECT r,HFONT face,COLORREF color){
        SelectObject(dc,face);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
        DrawTextW(dc,s.c_str(),-1,&r,DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
    };
    box(l.left,l.top,l.side,l.bottom-l.top,17,skin::panel,skin::stroke);
    box(l.thread,l.top,l.right-l.thread,l.bottom-l.top,17,skin::panel,skin::stroke);
    label(L"Messages",{l.left+18,l.top+8,l.left+l.side-80,l.top+52},headingFont,skin::ink);
    if(newConversation||renaming){
        label(newConversation?L"New message":L"Conversation name",{l.thread+20,l.top+4,l.right-165,l.top+29},smallFont,skin::muted);
        int fieldRight=renaming?l.right-165:l.right-16;
        box(l.thread+16,l.top+29,fieldRight-l.thread-16,39,9,skin::field,skin::stroke);
    }else{
        auto chat=current();
        int titleEnd=chat&&chat->handles.size()>library::visibleCount?l.right-200:l.right-120;
        label(chat?chat->title:L"Conversations",{l.thread+20,l.top+8,titleEnd,l.top+44},headingFont,skin::ink);
        std::wstring sub=chat?std::to_wstring(chat->handles.size())+(chat->handles.size()==1?L" message":L" messages"):L"";
        if(chat&&chat->address.rfind(L"Group/",0)==0)sub=L"Group history  \u00b7  "+sub;
        else if(chat&&!chat->address.empty()&&chat->address!=chat->title&&chat->address.rfind(L"Unknown/",0)!=0)sub=chat->address+L"  \u00b7  "+sub;
        label(sub,{l.thread+20,l.top+40,l.right-120,l.top+65},smallFont,skin::muted);
    }
    RECT divider{l.thread+12,l.top+75,l.right-12,l.top+76};HBRUSH edge=CreateSolidBrush(skin::stroke);FillRect(dc,&divider,edge);DeleteObject(edge);
    box(l.thread+12,l.composer,l.right-l.thread-24,76,12,skin::field,skin::stroke);
    auto file=activeFile();
    label(file.empty()?L"Message  \u00b7  Shift+Enter for a new line":file.filename().wstring(),{l.thread+24,l.composer+4,l.right-32,l.composer+24},smallFont,file.empty()?skin::muted:skin::softAccent);
}
void showTextControls(bool showTexts){
    bool entering=!showingTexts&&showTexts;showingTexts=showTexts;
    for(int id:std::initializer_list<int>{205,206,207,NewText,ReloadTexts,OlderTexts,KeepHistory,SendText,library::attach})ShowWindow(GetDlgItem(window,id),showTexts?SW_SHOW:SW_HIDE);
    texts::showEdits();
    if(entering){maybeRestoreBackup();texts::rebuild();if(texts::online())reloadTexts();else status(L"Offline. Connect your iPhone to send texts.");}
}
#include "contacts.h"
