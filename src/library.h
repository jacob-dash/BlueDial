#pragma once
#include <shobjidl.h>
#include <tuple>
#include "backup.h"

namespace library {
constexpr int attach=430, olderInChat=431, searchContact=432, contactList=433, syncContacts=434, contactCall=435, contactText=436;
struct DirectoryEntry{std::wstring name,address;};
using Directory=std::map<std::wstring,DirectoryEntry>;
Directory importedContacts,phoneContacts;
std::map<std::wstring,std::vector<blueBackup::Attachment>> importedFiles;
std::map<std::wstring,std::wstring> groupSenders;
std::map<std::wstring,std::filesystem::path> draftFiles;
std::set<std::filesystem::path> largeFiles;
std::map<std::wstring,std::vector<blueMessages::Attachment>> sessionFiles;
std::filesystem::path sourceFile,backupPath;
bool importBusy=false,restorePending=false,canPushFiles=false;
size_t visibleCount=80;
unsigned profileEpoch=0;
inline bool imported(std::wstring const& id){return id.compare(0,7,L"backup/")==0;}
inline std::wstring addressKey(std::wstring const& address){
    blueMessages::Entry e{};e.from=address;return messageStore::key(e);
}
inline std::wstring nameFor(std::wstring const& key){
    for(auto list:{&phoneContacts,&importedContacts}){
        auto it=list->find(key);if(it!=list->end()&&!it->second.name.empty())return it->second.name;
    }
    return {};
}
inline void addContact(Directory& list,std::wstring name,std::wstring addr){
    addr=messageStore::trim(addr);if(addr.empty())return;
    auto key=addressKey(addr);auto& contact=list[key];if(!name.empty())contact.name=std::move(name);contact.address=std::move(addr);
}
inline void reset(std::filesystem::path const& directory,std::wstring const& prefix){
    ++profileEpoch;importedContacts.clear();phoneContacts.clear();importedFiles.clear();groupSenders.clear();draftFiles.clear();largeFiles.clear();sessionFiles.clear();
    visibleCount=80;canPushFiles=false;backupPath.clear();restorePending=false;importBusy=false;
    sourceFile=directory/(L"source-"+prefix+L".dat");
    if(std::filesystem::exists(sourceFile)){
        try{auto values=messageStore::loadNames(sourceFile);backupPath=values[L"backup"];restorePending=!backupPath.empty();}
        catch(std::exception const& e){status(to_hstring(e.what()).c_str());}
    }
}
enum class Picker{File,Folder,Save};
inline std::filesystem::path pick(Picker mode,std::wstring const& title,std::wstring filename=L""){
    winrt::com_ptr<IFileDialog> dialog;
    winrt::check_hresult(CoCreateInstance(mode==Picker::Save?CLSID_FileSaveDialog:CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(dialog.put())));
    DWORD flags=0;dialog->GetOptions(&flags);
    flags|=FOS_FORCEFILESYSTEM|FOS_NOCHANGEDIR|FOS_PATHMUSTEXIST;
    if(mode==Picker::Folder)flags|=FOS_PICKFOLDERS;
    if(mode==Picker::File)flags|=FOS_FILEMUSTEXIST;
    if(mode==Picker::Save)flags|=FOS_OVERWRITEPROMPT;
    winrt::check_hresult(dialog->SetOptions(flags));
    dialog->SetTitle(title.c_str());
    if(!filename.empty())dialog->SetFileName(filename.c_str());
    HRESULT result=dialog->Show(window);if(result==HRESULT_FROM_WIN32(ERROR_CANCELLED))return {};
    winrt::check_hresult(result);winrt::com_ptr<IShellItem> item;winrt::check_hresult(dialog->GetResult(item.put()));
    PWSTR path=nullptr;winrt::check_hresult(item->GetDisplayName(SIGDN_FILESYSPATH,&path));std::filesystem::path out(path);CoTaskMemFree(path);return out;
}
}
