#pragma once
namespace contacts {
HWND search=nullptr,rows=nullptr;
std::vector<library::DirectoryEntry> visible;
std::wstring selectedKey;
bool open=false,syncing=false;
unsigned syncEpoch=0,attempted=0;
std::wstring folded(std::wstring value){for(auto& c:value)c=static_cast<wchar_t>(towlower(c));return value;}
std::wstring digits(std::wstring const& value){std::wstring out;for(auto c:value)if(c>=L'0'&&c<=L'9')out+=c;return out;}
}
void updateContactDirectory(){
    using namespace contacts;
    enableControl(ImportBackup,!library::importBusy);
    enableControl(UnlinkBackup,!library::importBusy&&!library::backupPath.empty());
    if(!rows||!open)return;
    library::Directory all=library::importedContacts;
    for(auto const& [key,c]:library::phoneContacts)all[key]=c;
    for(auto const& chat:texts::chats){
        auto const& a=chat.address;
        if(a.empty()||a.rfind(L"Group/",0)==0||a.rfind(L"Unknown/",0)==0)continue;
        if(!all.count(chat.key))all[chat.key]={chat.title,a};
    }
    auto filter=folded(inputText(search));auto numeric=digits(filter);
    std::vector<library::DirectoryEntry> next;
    for(auto& [key,c]:all){
        auto alias=texts::aliases.find(key);if(alias!=texts::aliases.end())c.name=alias->second;
        if(c.name.empty())c.name=c.address;
        if(!filter.empty()&&folded(c.name).find(filter)==filter.npos&&folded(c.address).find(filter)==filter.npos
            &&(numeric.empty()||digits(c.address).find(numeric)==numeric.npos))continue;
        next.push_back(std::move(c));
    }
    std::sort(next.begin(),next.end(),[](auto const& a,auto const& b){auto x=folded(a.name),y=folded(b.name);return x==y?a.address<b.address:x<y;});
    bool different=next.size()!=visible.size()||!std::equal(next.begin(),next.end(),visible.begin(),[](auto const& a,auto const& b){return a.name==b.name&&a.address==b.address;});
    visible=std::move(next);
    if(different){
        auto top=SendMessageW(rows,LB_GETTOPINDEX,0,0);
        SendMessageW(rows,WM_SETREDRAW,FALSE,0);SendMessageW(rows,LB_RESETCONTENT,0,0);
        for(auto const& c:visible)SendMessageW(rows,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(c.name.c_str()));
        int at=visible.empty()?-1:0;for(size_t i=0;i<visible.size();++i)if(library::addressKey(visible[i].address)==selectedKey){at=static_cast<int>(i);break;}
        SendMessageW(rows,LB_SETCURSEL,at,0);if(top>0)SendMessageW(rows,LB_SETTOPINDEX,top,0);
        SendMessageW(rows,WM_SETREDRAW,TRUE,0);InvalidateRect(rows,nullptr,FALSE);
    }
    int at=static_cast<int>(SendMessageW(rows,LB_GETCURSEL,0,0));bool valid=at>=0&&static_cast<size_t>(at)<visible.size();
    auto number=valid?normalizeNumber(visible[at].address):std::wstring{};
    selectedKey=valid?library::addressKey(visible[at].address):L"";
    enableControl(library::contactCall,!number.empty());
    enableControl(library::contactText,valid&&(!number.empty()||std::any_of(texts::chats.begin(),texts::chats.end(),[](auto const& c){return c.key==contacts::selectedKey;})));
    enableControl(library::syncContacts,texts::online()&&!(syncing&&syncEpoch==library::profileEpoch));
    InvalidateRect(window,nullptr,FALSE);
}
void syncPhonebook(){
    using namespace contacts;if(!texts::online()||(syncing&&syncEpoch==library::profileEpoch))return;
    auto epoch=library::profileEpoch;syncEpoch=attempted=epoch;syncing=true;
    updateContactDirectory();auto phone=connectedName;status(L"Reading your iPhone contacts\u2026");
    std::thread([phone,epoch]{
        std::wstring error;library::Directory directory;
        try{init_apartment(apartment_type::multi_threaded);for(auto const& c:blueMessages::readContacts(phone))library::addContact(directory,c.name,c.number);}
        catch(std::exception const& e){error=to_hstring(e.what()).c_str();}
        catch(hresult_error const& e){error=errorText(e);}
        ui([directory=std::move(directory),error,epoch]() mutable {
            if(epoch!=library::profileEpoch)return;contacts::syncing=false;
            if(error.empty()){
                library::phoneContacts=std::move(directory);texts::rebuild();
                status(library::phoneContacts.empty()?L"Your iPhone shared no contacts. Check Sync Contacts in Bluetooth settings.":std::to_wstring(library::phoneContacts.size())+L" contact numbers synced from your iPhone.");
            }else status(L"Contacts: "+error);
            updateContactDirectory();
        });
    }).detach();
}
void onDirectoryConnected(){
    if(contacts::open){updateContactDirectory();if(contacts::attempted!=library::profileEpoch)syncPhonebook();}
}
void clearImportedRows(){
    auto& h=texts::history;
    for(auto i=h.messages.begin();i!=h.messages.end();){
        if(library::imported(i->first)){h.bodies.erase(i->first);i=h.messages.erase(i);}else ++i;
    }
    library::groupSenders.clear();library::importedFiles.clear();library::importedContacts.clear();
}
void readBackup(std::filesystem::path folder,bool remember){
    if(library::importBusy||folder.empty())return;
    auto epoch=library::profileEpoch;library::importBusy=true;library::restorePending=false;updateContactDirectory();
    status(L"Reading the selected backup\u2026");
    std::thread([epoch,folder,remember]{
        std::wstring error;auto result=std::make_shared<blueBackup::Result>();
        try{init_apartment(apartment_type::multi_threaded);*result=blueBackup::read(folder);}
        catch(std::exception const& e){error=to_hstring(e.what()).c_str();}
        catch(hresult_error const& e){error=errorText(e);}
        ui([epoch,result,error,folder,remember]{
            if(epoch!=library::profileEpoch)return;library::importBusy=false;
            if(!error.empty()){status(L"Backup: "+error);updateContactDirectory();return;}
            if(remember){
                try{messageStore::saveNames(library::sourceFile,{{L"backup",folder.wstring()}});}
                catch(std::exception const& e){status(to_hstring(e.what()).c_str());updateContactDirectory();return;}
            }
            clearImportedRows();library::backupPath=folder;
            for(auto& c:result->contacts)library::addContact(library::importedContacts,std::move(c.name),std::move(c.address));
            size_t outgoing=0;
            for(auto& m:result->messages){
                auto id=m.entry.handle;if(m.entry.folder==L"sent")++outgoing;
                texts::history.messages[id]=std::move(m.entry);texts::history.bodies[id]=std::move(m.body);
                if(!m.attachments.empty())library::importedFiles[id]=std::move(m.attachments);
                if(!m.sender.empty())library::groupSenders[id]=std::move(m.sender);
            }
            texts::rebuild();
            std::wstring summary=L"Backup opened. "+std::to_wstring(result->messages.size())+L" messages, including "+std::to_wstring(outgoing)+L" sent, and "+std::to_wstring(library::importedContacts.size())+L" contact addresses.";
            if(!result->hasMessages)summary+=L" This backup contains no Messages database.";
            status(summary);
        });
    }).detach();
}
void importPhoneBackup(){
    if(library::importBusy)return;
    try{auto folder=library::pick(library::Picker::Folder,L"Choose the iPhone backup folder containing Manifest.db");if(!folder.empty())readBackup(std::move(folder),true);}
    catch(hresult_error const& e){status(errorText(e));}
}
void maybeRestoreBackup(){if(library::restorePending&&!library::importBusy)readBackup(library::backupPath,false);}
void forgetPhoneBackup(){
    if(library::importBusy||library::backupPath.empty())return;
    std::error_code ec;std::filesystem::remove(library::sourceFile,ec);
    if(ec){status(L"Windows could not unlink this backup.");return;}
    library::backupPath.clear();library::restorePending=false;clearImportedRows();texts::rebuild();status(L"Backup unlinked.");
}
void attachToDraft(){
    auto key=texts::draftKey();
    if(!texts::activeFile().empty())library::draftFiles.erase(key);
    else{
        auto path=library::pick(library::Picker::File,L"Attach a file");if(path.empty())return;
        std::error_code ec;auto size=std::filesystem::file_size(path,ec);
        if(ec||size==0||size>64ULL*1024*1024){status(L"Choose a file between 1 byte and 64 MiB.");return;}
        if(size>blueMessages::maxAttachmentBytes)library::largeFiles.insert(path);else library::largeFiles.erase(path);
        library::draftFiles[key]=std::move(path);
    }
    updateTextControls();InvalidateRect(window,nullptr,FALSE);SetFocus(composeBox);
    if(!texts::activeFile().empty()&&!library::canPushFiles)status(L"Choose On iPhone to transfer this file over Wi-Fi and send it in Messages.");
}
void createContacts(){
    using namespace library;
    contacts::search=control(L"EDIT",L"",ES_AUTOHSCROLL|WS_TABSTOP,0,0,1,1,searchContact);
    SendMessageW(contacts::search,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Search by name or number"));
    contacts::rows=control(L"LISTBOX",L"",LBS_NOTIFY|LBS_OWNERDRAWFIXED|LBS_HASSTRINGS|LBS_NOINTEGRALHEIGHT|WS_VSCROLL|WS_TABSTOP,0,0,1,1,contactList);
    SendMessageW(contacts::rows,LB_SETITEMHEIGHT,0,58);
    control(L"BUTTON",L"Sync contacts",WS_TABSTOP,0,0,1,1,syncContacts);
    control(L"BUTTON",L"Use in dial pad",WS_TABSTOP,0,0,1,1,contactCall);
    control(L"BUTTON",L"Message",WS_TABSTOP,0,0,1,1,contactText);
    for(int id:{searchContact,contactList,syncContacts,contactCall,contactText})ShowWindow(GetDlgItem(window,id),SW_HIDE);
}
void showContacts(bool show){
    using namespace library;bool entering=show&&!contacts::open;contacts::open=show;
    for(int id:{searchContact,contactList,syncContacts,contactCall,contactText})ShowWindow(GetDlgItem(window,id),show?SW_SHOW:SW_HIDE);
    if(entering){maybeRestoreBackup();updateContactDirectory();if(texts::online()&&contacts::attempted!=profileEpoch)syncPhonebook();}
}
struct ContactLayout{
    int left=20,top=80,side,detail,right,bottom;
    ContactLayout(int w,int h):side(std::clamp(w*43/100,290,445)),detail(left+side+14),right(w-20),bottom(h-56){}
};
void layoutContacts(int w,int h){
    using namespace library;if(!contacts::rows)return;ContactLayout l(w,h);
    auto move=[](int id,int x,int y,int width,int height){SetWindowPos(GetDlgItem(window,id),nullptr,x-compact.x,y-compact.y,width,std::max(1,height),SWP_NOZORDER|SWP_NOACTIVATE);};
    move(syncContacts,l.left+l.side-130,l.top+14,112,32);move(searchContact,l.left+24,l.top+71,l.side-48,24);
    move(contactList,l.left+9,l.top+111,l.side-18,l.bottom-l.top-122);
    move(contactCall,l.detail+24,l.top+142,126,38);move(contactText,l.detail+159,l.top+142,104,38);
}
void paintContacts(HDC dc,int w,int h){
    ContactLayout l(w,h);
    auto box=[&](int x,int y,int width,int height,int r,COLORREF fill){rounded(dc,x,y,width,height,r,skin::stroke);rounded(dc,x+1,y+1,width-2,height-2,r-1,fill);};
    auto line=[&](std::wstring const& value,RECT r,HFONT face,COLORREF color){SelectObject(dc,face);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);DrawTextW(dc,value.c_str(),-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);};
    box(l.left,l.top,l.side,l.bottom-l.top,12,skin::panel);box(l.detail,l.top,l.right-l.detail,l.bottom-l.top,12,skin::panel);
    line(L"Contacts",{l.left+18,l.top+9,l.left+l.side-142,l.top+50},headingFont,skin::ink);
    box(l.left+14,l.top+59,l.side-28,44,8,skin::field);
    int at=static_cast<int>(SendMessageW(contacts::rows,LB_GETCURSEL,0,0));
    auto chosen=at>=0&&static_cast<size_t>(at)<contacts::visible.size()?&contacts::visible[at]:nullptr;
    line(chosen?chosen->name:L"No contact selected",{l.detail+24,l.top+30,l.right-24,l.top+79},titleFont,skin::ink);
    line(chosen?chosen->address:(contacts::syncing?L"Reading iPhone phonebook\u2026":L"Sync your iPhone or import a backup in Settings."),{l.detail+24,l.top+84,l.right-24,l.top+120},font,skin::muted);
    if(chosen){
        auto key=library::addressKey(chosen->address);
        auto source=library::phoneContacts.count(key)?L"iPhone phonebook":(library::importedContacts.count(key)?L"iPhone backup":L"Recent conversation");
        line(source,{l.detail+24,l.top+184,l.right-20,l.top+222},smallFont,skin::muted);
    }
}
bool drawContactItem(DRAWITEMSTRUCT const& item){
    if(item.CtlID!=library::contactList)return false;
    if(item.itemID<contacts::visible.size()){auto const& c=contacts::visible[item.itemID];blueChat::drawRow(item,{c.name,c.address},font,smallFont);}
    return true;
}
bool handleContactCommand(int id,int notification){
    using namespace library;
    if(id==searchContact&&notification==EN_CHANGE){updateContactDirectory();return true;}
    if(id==contactList&&notification==LBN_SELCHANGE){updateContactDirectory();return true;}
    if(notification!=BN_CLICKED)return false;
    if(id==syncContacts){syncPhonebook();return true;}
    if(id==olderInChat){visibleCount+=80;texts::drawTranscript();texts::showEdits();return true;}
    if(id==attach){try{attachToDraft();}catch(hresult_error const& e){status(errorText(e));}return true;}
    if(id!=contactText&&id!=contactCall)return false;
    int index=static_cast<int>(SendMessageW(contacts::rows,LB_GETCURSEL,0,0));
    if(index<0||static_cast<size_t>(index)>=contacts::visible.size())return true;
    auto c=contacts::visible[index];
    if(id==contactCall){navigateTo(CallsTab);setTextIfChanged(numberBox,c.address);SetFocus(numberBox);}
    else{
        auto key=addressKey(c.address);navigateTo(TextsTab);
        bool existing=std::any_of(texts::chats.begin(),texts::chats.end(),[&](auto const& chat){return chat.key==key;});
        if(existing)moveToChat(key,false);
        else{startNewText();setTextIfChanged(recipientBox,c.address);}
        SetFocus(composeBox);
    }
    return true;
}
#include "received_files.h"
#include "handoff.h"
void startHandoff(std::filesystem::path const& path,std::wstring const& recipient,std::wstring const& caption){
    try{blueHandoff::show(window,path,recipient,caption);}
    catch(std::exception const& e){status(to_hstring(e.what()).c_str());}
    catch(hresult_error const& e){status(errorText(e));}
}
