#pragma once
#include <winsqlite/winsqlite3.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#pragma comment(lib, "winsqlite3.lib")

// Read-only import from a completed Apple Devices / Finder computer backup chosen by its owner.
namespace blueBackup {
namespace fs = std::filesystem;
struct Contact { std::wstring name,address; };
struct Attachment { std::wstring name,mime; fs::path source; };
struct Message {
    blueMessages::Entry entry;
    std::wstring body;
    std::vector<Attachment> attachments;
    std::wstring sender;
};
struct Result {
    std::vector<Message> messages;
    std::vector<Contact> contacts;
    size_t unsupportedBodies=0;
    bool hasMessages=false,hasContacts=false;
};

namespace detail {
using RowId=sqlite3_int64;

inline std::wstring lower(std::wstring s) {
    for(auto& c:s)c=static_cast<wchar_t>(towlower(c));
    return s;
}
inline std::wstring contactKey(std::wstring value) {
    std::wstring digits;
    for(auto c:value){
        if(c>=L'0'&&c<=L'9')digits+=c;
        else if(c!=L'+'&&c!=L' '&&c!=L'-'&&c!=L'('&&c!=L')'&&c!=L'.')return lower(value);
    }
    if(digits.size()==10)digits=L"1"+digits;
    return digits.empty()?lower(value):digits;
}
inline std::wstring cleanName(std::wstring value) {
    auto slash=value.find_last_of(L"/\\");
    if(slash!=value.npos)value.erase(0,slash+1);
    for(auto& c:value)if(c<L' '||std::wstring_view(L"<>:\"|?*").find(c)!=std::wstring_view::npos)c=L'_';
    while(!value.empty()&&(value.back()==L' '||value.back()==L'.'))value.pop_back();
    return value.empty()?L"Attachment":value;
}
inline bool validFileId(std::wstring const& id) {
    return id.size()==40&&id.find_first_not_of(L"0123456789abcdefABCDEF")==id.npos;
}
inline fs::path within(fs::path const& root,fs::path const& candidate) {
    std::error_code err;
    if(!fs::is_regular_file(candidate,err))return {};
    auto target=fs::canonical(candidate,err);
    auto relative=target.lexically_relative(root);
    return err||relative.empty()||relative.is_absolute()||*relative.begin()==L".."?fs::path{}:target;
}
inline bool sqliteHeader(fs::path const& path) {
    char h[16]{};
    std::ifstream in(path,std::ios::binary);
    return in.read(h,sizeof(h))&&std::memcmp(h,"SQLite format 3\0",16)==0;
}
inline std::string sqliteURI(fs::path const& path) {
    // Encode URI metacharacters occurring in user-selected paths. The drive prefix is OK in a file URI.
    auto raw=path.generic_u8string();std::string uri="file:";
    for(unsigned char c:raw){
        if(c=='%'||c=='#'||c=='?'){constexpr char hex[]="0123456789ABCDEF";uri+='%',uri+=hex[c>>4],uri+=hex[c&15];}
        else uri+=static_cast<char>(c);
    }
    return uri+"?immutable=1";
}
class Db final {
    sqlite3* db_=nullptr;
    fs::path temporary_;
    void release() noexcept {
        if(db_)sqlite3_close(db_);
        if(!temporary_.empty()){
            std::error_code ec;
            for(auto name:{L"db-shm",L"db-wal",L"db-journal",L"db"})fs::remove(temporary_/name,ec);
            fs::remove(temporary_,ec);
        }
    }
public:
    Db(fs::path const& path,fs::path const& wal={}) {
        if(!sqliteHeader(path))throw std::runtime_error("This backup database is encrypted, incomplete, or unreadable. Select a completed unencrypted computer backup.");
        try{
            int flags=SQLITE_OPEN_READONLY|SQLITE_OPEN_URI|SQLITE_OPEN_PRIVATECACHE;
            std::string target=sqliteURI(path);
            if(!wal.empty()&&fs::file_size(wal)>0){
                // Apple may store a database's write-ahead log under a separate hashed name.
                // Reassemble that pair in a private working directory; SQLite can rebuild its own shared index there.
                static std::atomic<unsigned> serial{0};
                fs::path scratch;
                do{
                    scratch=fs::temp_directory_path()/(L"BlueDial-import-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(++serial));
                }while(!fs::create_directory(scratch));
                temporary_=scratch;
                fs::copy_file(path,temporary_/L"db");fs::copy_file(wal,temporary_/L"db-wal");
                target=(temporary_/L"db").u8string();flags=SQLITE_OPEN_READWRITE|SQLITE_OPEN_PRIVATECACHE;
            }
            if(sqlite3_open_v2(target.c_str(),&db_,flags,nullptr)!=SQLITE_OK)
                throw std::runtime_error("Windows could not open the selected backup database.");
            if(sqlite3_exec(db_,"PRAGMA trusted_schema=OFF; PRAGMA query_only=ON;",nullptr,nullptr,nullptr)!=SQLITE_OK)
                throw std::runtime_error("Windows could not read the selected backup database.");
        }catch(...){release();throw;}
    }
    Db(Db const&)=delete;
    Db& operator=(Db const&)=delete;
    ~Db(){release();}
    sqlite3* get() const{return db_;}
};
class Query final {
    sqlite3_stmt* s_=nullptr;
public:
    Query(Db const& db,std::string const& sql){
        if(sqlite3_prepare_v2(db.get(),sql.c_str(),-1,&s_,nullptr)!=SQLITE_OK)
            throw std::runtime_error("The selected backup uses an unsupported database schema.");
    }
    Query(Query const&)=delete;
    Query& operator=(Query const&)=delete;
    ~Query(){sqlite3_finalize(s_);}
    void bind(int i,std::wstring const& text){
        if(sqlite3_bind_text16(s_,i,text.data(),static_cast<int>(text.size()*sizeof(wchar_t)),SQLITE_TRANSIENT)!=SQLITE_OK)
            throw std::runtime_error("Could not query the backup index.");
    }
    void reset(){sqlite3_reset(s_);sqlite3_clear_bindings(s_);}
    bool next(){
        int rc=sqlite3_step(s_);
        if(rc==SQLITE_ROW)return true;
        if(rc==SQLITE_DONE)return false;
        throw std::runtime_error("The backup database could not be read completely.");
    }
    std::wstring text(int col) const {
        auto p=static_cast<wchar_t const*>(sqlite3_column_text16(s_,col));
        return p?std::wstring(p,sqlite3_column_bytes16(s_,col)/sizeof(wchar_t)):L"";
    }
    RowId number(int col) const{return sqlite3_column_int64(s_,col);}
    std::string_view blob(int col) const {
        auto p=static_cast<char const*>(sqlite3_column_blob(s_,col));
        return p?std::string_view(p,sqlite3_column_bytes(s_,col)):std::string_view{};
    }
};
inline std::set<std::string> columns(Db const& db,std::string const& table){
    // The only table names passed to this helper are constants in this source.
    Query exists(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='"+table+"' COLLATE NOCASE");
    std::set<std::string> result;
    if(!exists.next())return result;
    Query q(db,"PRAGMA table_info("+table+")");
    while(q.next())result.insert(winrt::to_string(lower(q.text(1))));
    return result;
}
inline std::string field(std::set<std::string> const& cols,std::string const& alias,std::string const& col){
    return cols.count(col)?alias+".["+col+"]":"NULL";
}
class Index final {
    fs::path root_;
    Query lookup_;
public:
    Index(fs::path root,Db const& manifest):root_(std::move(root)),
        lookup_(manifest,"SELECT fileID FROM Files WHERE domain=?1 AND relativePath=?2 AND flags=1 LIMIT 1"){}
    fs::path file(std::wstring const& domain,std::wstring const& path){
        lookup_.reset();lookup_.bind(1,domain);lookup_.bind(2,path);
        if(!lookup_.next())return {};
        auto id=lookup_.text(0);if(!validFileId(id))throw std::runtime_error("The backup index contains an invalid file identifier.");
        auto location=within(root_,root_/id.substr(0,2)/id);
        return !location.empty()?location:within(root_,root_/id);
    }
};
inline std::wstring cleanBody(std::wstring s){
    s.erase(std::remove(s.begin(),s.end(),L'\uFFFC'),s.end());
    return s;
}
inline std::wstring attributedText(std::string_view blob){
    // The plain NSString in an NSAttributedString typedstream is a length-prefixed UTF-8 byte array.
    // Ignore unsupported archives and metadata instead of presenting class names as message text.
    if(blob.size()<16||blob.substr(0,16).find("streamtyped")==blob.npos)return {};
    auto klass=blob.find("NSString");if(klass==blob.npos)return {};
    auto pos=blob.find(std::string_view("\x01+",2),klass+8);
    if(pos==blob.npos||pos-klass>96||pos+2>=blob.size())return {};
    pos+=2;unsigned char tag=static_cast<unsigned char>(blob[pos++]);size_t count=tag;
    if(tag==0x81||tag==0x82){
        size_t length=tag==0x81?2:4;if(length>blob.size()-pos)return {};
        count=0;for(size_t i=0;i<length;++i)count|=size_t(static_cast<unsigned char>(blob[pos++]))<<(8*i);
    }else if(tag>=0x80&&tag<=0x86)return {};
    if(!count||count>blob.size()-pos||count>INT_MAX)return {};
    auto p=blob.data()+pos;int n=static_cast<int>(count);
    int chars=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,p,n,nullptr,0);if(!chars)return {};
    std::wstring result(chars,L'\0');MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,p,n,result.data(),chars);
    if(result.find(L'\0')!=result.npos)return {};
    return cleanBody(std::move(result));
}
inline std::wstring timestamp(RowId raw){
    if(!raw)return {};
    // NSDate's epoch is 2001-01-01 UTC. Older databases store seconds; newer versions use nanoseconds.
    auto seconds=raw>100000000000LL||raw< -100000000000LL?raw/1000000000LL:raw;
    if(seconds < -12622780800LL || seconds>252423993599LL)return {};
    ULARGE_INTEGER value{};value.QuadPart=static_cast<ULONGLONG>(12622780800LL+seconds)*10000000ULL;
    FILETIME file{value.LowPart,value.HighPart};SYSTEMTIME utc{},local{};
    if(!FileTimeToSystemTime(&file,&utc)||!SystemTimeToTzSpecificLocalTime(nullptr,&utc,&local))return {};
    wchar_t result[32];swprintf_s(result,L"%04u%02u%02uT%02u%02u%02u",local.wYear,local.wMonth,local.wDay,local.wHour,local.wMinute,local.wSecond);
    return result;
}
inline std::wstring attachmentRelative(std::wstring const& filename){
    const std::wstring prefix=L"Library/SMS/Attachments/";
    if(filename.rfind(prefix,0)==0)return filename;
    for(auto base:{L"~/",L"/var/mobile/",L"/private/var/mobile/"})
        if(filename.rfind(std::wstring(base)+prefix,0)==0)return filename.substr(wcslen(base));
    return {};
}
inline std::map<RowId,std::vector<Attachment>> readAttachments(Db const& db,Index& index){
    std::map<RowId,std::vector<Attachment>> out;
    auto a=columns(db,"attachment"),join=columns(db,"message_attachment_join");
    if(a.empty()||!join.count("message_id")||!join.count("attachment_id"))return out;
    Query q(db,"SELECT j.message_id,"+field(a,"a","filename")+","+field(a,"a","transfer_name")+","+
        field(a,"a","mime_type")+" FROM message_attachment_join j JOIN attachment a ON j.attachment_id=a.ROWID ORDER BY j.message_id,a.ROWID");
    while(q.next()){
        Attachment att;auto filename=q.text(1);att.name=cleanName(q.text(2).empty()?filename:q.text(2));att.mime=q.text(3);
        auto relative=attachmentRelative(filename);
        if(!relative.empty())for(auto domain:{L"MediaDomain",L"HomeDomain"}){
            att.source=index.file(domain,relative);if(!att.source.empty())break;
        }
        out[q.number(0)].push_back(std::move(att));
    }
    return out;
}
inline std::map<std::wstring,std::wstring> readContacts(Db const& db,Result& out){
    auto person=columns(db,"ABPerson"),values=columns(db,"ABMultiValue");
    if(person.empty()||!values.count("record_id")||!values.count("property")||!values.count("value"))
        throw std::runtime_error("The contacts database in this backup uses an unsupported layout.");
    Query q(db,"SELECT "+field(person,"p","first")+","+field(person,"p","middle")+","+field(person,"p","last")+","+
        field(person,"p","organization")+",v.value FROM ABPerson p JOIN ABMultiValue v ON v.record_id=p.ROWID "
        "WHERE v.property IN (3,4) AND typeof(v.value)='text' ORDER BY p.ROWID,v.ROWID");
    std::map<std::wstring,std::wstring> map;
    std::set<std::pair<std::wstring,std::wstring>> unique;
    while(q.next()){
        auto address=q.text(4);if(address.empty())continue;
        std::wstring name;
        for(int i=0;i<3;++i){auto part=q.text(i);if(!part.empty()){if(!name.empty())name+=L" ";name+=part;}}
        if(name.empty())name=q.text(3);if(name.empty())name=address;
        auto key=contactKey(address);if(!unique.emplace(name,key).second)continue;
        auto [it,added]=map.emplace(key,name);if(!added&&it->second!=name)it->second.clear();
        out.contacts.push_back({std::move(name),std::move(address)});
    }
    out.hasContacts=true;return map;
}
struct Chat {std::wstring identifier,guid,name; bool group=false; std::vector<std::wstring> members;};
inline std::map<RowId,Chat> readChats(Db const& db){
    std::map<RowId,Chat> chats;
    auto chat=columns(db,"chat");
    if(chat.empty())return chats;
    Query q(db,"SELECT c.ROWID,"+field(chat,"c","chat_identifier")+","+field(chat,"c","guid")+","+
        field(chat,"c","display_name")+","+field(chat,"c","style")+" FROM chat c");
    while(q.next()){
        auto& c=chats[q.number(0)];c.identifier=q.text(1);c.guid=q.text(2);c.name=q.text(3);
        c.group=q.number(4)==43 || c.guid.find(L";+;")!=c.guid.npos ||
            (c.identifier.rfind(L"chat",0)==0&&c.identifier.size()>4&&c.identifier.find_first_not_of(L"0123456789",4)==c.identifier.npos);
    }
    auto members=columns(db,"chat_handle_join");if(!members.count("chat_id")||!members.count("handle_id"))return chats;
    Query join(db,"SELECT DISTINCT j.chat_id,h.id FROM chat_handle_join j JOIN handle h ON h.ROWID=j.handle_id WHERE h.id IS NOT NULL");
    while(join.next()){auto it=chats.find(join.number(0));if(it!=chats.end())it->second.members.push_back(join.text(1));}
    for(auto& [id,c]:chats)if(c.members.size()>1)c.group=true;
    return chats;
}
inline std::wstring contactLabel(std::map<std::wstring,std::wstring> const& names,std::wstring const& address){
    auto it=names.find(contactKey(address));return it==names.end()||it->second.empty()?address:it->second;
}
inline void readMessages(Db const& db,Index& index,std::map<std::wstring,std::wstring> const& names,Result& out){
    auto m=columns(db,"message");
    if(!m.count("is_from_me")||!m.count("handle_id")||!columns(db,"handle").count("id"))
        throw std::runtime_error("The Messages database in this backup uses an unsupported layout.");
    auto chats=readChats(db);auto files=readAttachments(db,index);
    auto join=columns(db,"chat_message_join");bool hasJoin=join.count("message_id")&&join.count("chat_id");
    std::string from=" FROM message m LEFT JOIN handle h ON h.ROWID=m.handle_id ";
    if(hasJoin)from+="LEFT JOIN chat_message_join j ON j.message_id=m.ROWID ";
    // A message can belong to multiple chat records. Keep each conversation association independently.
    Query q(db,"SELECT m.ROWID,"+field(m,"m","guid")+","+field(m,"m","text")+","+field(m,"m","attributedbody")+","+
        field(m,"m","date")+",m.is_from_me,h.id,"+(hasJoin?"j.chat_id":"NULL")+","+field(m,"m","subject")+from);
    while(q.next()){
        auto id=q.number(0),chatId=q.number(7);bool sent=q.number(5)!=0;
        auto author=q.text(6);auto chat=chats.find(chatId);
        auto address=author;std::wstring display;
        Message msg;
        if(chat!=chats.end()){
            auto const& c=chat->second;
            if(c.group){
                address=L"Group/"+(c.guid.empty()?std::to_wstring(chatId):c.guid);
                display=c.name;
                if(display.empty()){
                    for(auto const& member:c.members){if(!display.empty())display+=L", ";display+=contactLabel(names,member);}
                    if(display.empty())display=L"Group conversation";
                }
                if(!sent)msg.sender=contactLabel(names,author);
            }else{
                if(c.members.size()==1)address=c.members.front();
                else if(!c.identifier.empty())address=c.identifier;
            }
        }
        if(address.empty())address=L"Unknown/"+(chatId?std::to_wstring(chatId):std::to_wstring(id));
        if(display.empty())display=address.rfind(L"Unknown/",0)==0?L"Unknown contact":contactLabel(names,address);
        msg.body=cleanBody(q.text(2));auto archive=q.blob(3);
        if(msg.body.empty()&&!archive.empty())msg.body=attributedText(archive);
        auto found=files.find(id);if(found!=files.end())msg.attachments=found->second;
        auto subject=q.text(8);
        if(!subject.empty()&&subject!=msg.body)msg.body=subject+(msg.body.empty()?L"":L"\n"+msg.body);
        if(msg.body.empty()&&msg.attachments.empty()){
            if(archive.empty())continue;
            ++out.unsupportedBodies;msg.body=L"The backup contains a message format Phone cannot display.";
        }
        auto guid=q.text(1);
        msg.entry.handle=L"backup/"+(guid.empty()?L"row/"+std::to_wstring(id):guid)+L"/"+
            (chat!=chats.end()&&!chat->second.guid.empty()?chat->second.guid:std::to_wstring(chatId));
        msg.entry.folder=sent?L"sent":L"inbox";
        if(sent){msg.entry.to=address;msg.entry.recipientName=display;}
        else{msg.entry.from=address;msg.entry.senderName=display;}
        msg.entry.subject=msg.body.substr(0,160);
        if(msg.entry.subject.empty()&&!msg.attachments.empty())msg.entry.subject=msg.attachments.front().name;
        msg.entry.time=timestamp(q.number(4));out.messages.push_back(std::move(msg));
    }
    out.hasMessages=true;
}
} // namespace detail

inline Result read(fs::path const& selectedFolder){
    std::error_code ec;auto root=fs::canonical(selectedFolder,ec);
    if(ec||!fs::is_directory(root))throw std::runtime_error("Choose the iPhone backup folder that contains Manifest.db.");
    auto manifest=detail::within(root,root/L"Manifest.db");
    if(manifest.empty())throw std::runtime_error("Choose the individual iPhone backup folder that contains Manifest.db.");
    detail::Db catalog(manifest,detail::within(root,root/L"Manifest.db-wal"));
    detail::Index index(root,catalog);Result out;
    std::map<std::wstring,std::wstring> names;
    std::wstring book=L"Library/AddressBook/AddressBook.sqlitedb",sms=L"Library/SMS/sms.db";
    if(auto path=index.file(L"HomeDomain",book);!path.empty()){
        detail::Db contacts(path,index.file(L"HomeDomain",book+L"-wal"));
        names=detail::readContacts(contacts,out);
    }
    if(auto path=index.file(L"HomeDomain",sms);!path.empty()){
        detail::Db messages(path,index.file(L"HomeDomain",sms+L"-wal"));detail::readMessages(messages,index,names,out);
    }
    if(!out.hasMessages&&!out.hasContacts)throw std::runtime_error("This backup contains no readable Messages or Contacts database. Data synced to iCloud may be absent.");
    return out;
}
} // namespace blueBackup
