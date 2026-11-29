#pragma once
#include <wincrypt.h>
#pragma comment(lib,"crypt32.lib")

namespace blueMessages {
struct Attachment { std::wstring name, mime; Bytes data; };
inline constexpr size_t maxAttachmentBytes=8*1024*1024;

inline std::wstring attachmentMime(std::wstring const& filename) {
    auto dot=filename.rfind(L'.');std::wstring ext=dot==filename.npos?L"":filename.substr(dot);
    std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
    static const std::pair<wchar_t const*,wchar_t const*> types[]={
        {L".jpg",L"image/jpeg"},{L".jpeg",L"image/jpeg"},{L".png",L"image/png"},{L".gif",L"image/gif"},
        {L".webp",L"image/webp"},{L".heic",L"image/heic"},{L".mp4",L"video/mp4"},{L".mov",L"video/quicktime"},
        {L".m4a",L"audio/mp4"},{L".mp3",L"audio/mpeg"},{L".wav",L"audio/wav"},{L".pdf",L"application/pdf"},
        {L".txt",L"text/plain"},{L".vcf",L"text/vcard"}
    };
    for(auto const& [suffix,mime]:types)if(ext==suffix)return mime;
    return L"application/octet-stream";
}
inline std::wstring safeAttachmentName(std::wstring name) {
    auto sep=name.find_last_of(L"/\\");if(sep!=name.npos)name.erase(0,sep+1);
    for(auto& c:name)if(c<32 || std::wstring_view(L"<>:\"/\\|?*").find(c)!=std::wstring_view::npos)c=L'_';
    if(name.size()>160)name.resize(160);
    while(!name.empty() && (name.back()==L' '||name.back()==L'.' || (name.back()>=0xd800&&name.back()<=0xdbff)))name.pop_back();
    if(name.empty())return L"attachment";
    auto stem=name.substr(0,name.find(L'.'));
    while(!stem.empty() && stem.back()==L' ')stem.pop_back();
    std::transform(stem.begin(),stem.end(),stem.begin(),[](wchar_t c){return static_cast<wchar_t>(towupper(c));});
    if(stem==L"CON"||stem==L"NUL"||stem==L"AUX"||stem==L"PRN"||stem==L"CONIN$"||stem==L"CONOUT$"||
       (stem.size()==4 && (stem.substr(0,3)==L"COM"||stem.substr(0,3)==L"LPT") && std::wstring_view(L"0123456789\u00b9\u00b2\u00b3").find(stem.back())!=std::wstring_view::npos))
        name=L"_"+name;
    return name;
}
inline std::string mimeParameter(std::string_view headerText,std::string_view key) {
    auto pos=headerText.find(';');
    while(pos!=headerText.npos) {
        headerText.remove_prefix(pos+1);auto equal=headerText.find('=');if(equal==headerText.npos)break;
        auto field=trimMimeSpace(headerText.substr(0,equal));
        auto rest=trimMimeSpace(headerText.substr(equal+1));std::string value;
        if(!rest.empty() && rest.front()=='"') {
            size_t i=1;
            for(;i<rest.size();++i) {
                if(rest[i]=='"'){++i;break;}
                if(rest[i]=='\\' && i+1<rest.size())++i;
                value+=rest[i];
            }
            headerText=rest.substr(i);pos=headerText.find(';');
        }else{
            auto end=rest.find(';');value=trimMimeSpace(rest.substr(0,end));headerText=rest;pos=end;
        }
        if(equalsAscii(field,key))return value;
    }
    return {};
}
inline std::string_view stripLineBreak(std::string_view value) {
    if(!value.empty() && value.back()=='\n') {
        value.remove_suffix(1);
        if(!value.empty()&&value.back()=='\r')value.remove_suffix(1);
    }
    return value;
}
inline Bytes decodeMimeData(std::string_view value,std::string_view encoding) {
    if(equalsAscii(encoding,"base64")) {
        if(value.empty())return {};
        DWORD len=0;constexpr DWORD flags=CRYPT_STRING_BASE64;
        if(!CryptStringToBinaryA(value.data(),static_cast<DWORD>(value.size()),flags,nullptr,&len,nullptr,nullptr) || len>maxAttachmentBytes)
            throw std::runtime_error("The phone returned invalid or oversized attachment data.");
        Bytes decoded(len);
        if(len && !CryptStringToBinaryA(value.data(),static_cast<DWORD>(value.size()),flags,decoded.data(),&len,nullptr,nullptr))
            throw std::runtime_error("The attachment could not be decoded.");
        decoded.resize(len);return decoded;
    }
    if(equalsAscii(encoding,"quoted-printable")){
        Bytes result;
        auto hex=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='A'&&c<='F')return c-'A'+10;if(c>='a'&&c<='f')return c-'a'+10;return -1;};
        for(size_t i=0;i<value.size();++i){
            if(result.size()>=maxAttachmentBytes)throw std::runtime_error("This attachment exceeds 8 MiB.");
            if(value[i]!='='){result.push_back(static_cast<uint8_t>(value[i]));continue;}
            auto after=value.substr(i+1);
            if(after.substr(0,2)=="\r\n"){i+=2;continue;}
            if(!after.empty()&&after[0]=='\n'){++i;continue;}
            if(after.size()<2||hex(after[0])<0||hex(after[1])<0)throw std::runtime_error("The quoted attachment could not be decoded.");
            result.push_back(static_cast<uint8_t>(hex(after[0])*16+hex(after[1])));i+=2;
        }
        return result;
    }
    if(!encoding.empty()&&!equalsAscii(encoding,"binary")&&!equalsAscii(encoding,"7bit")&&!equalsAscii(encoding,"8bit"))
        throw std::runtime_error("The phone used an unsupported attachment encoding.");
    if(value.size()>maxAttachmentBytes)throw std::runtime_error("This attachment exceeds 8 MiB.");
    return Bytes(value.begin(),value.end());
}
inline void collectMedia(std::string_view entity,unsigned depth,std::vector<Attachment>& files) {
    if(depth>8||files.size()>=128)throw std::runtime_error("The message contains too many nested attachments.");
    size_t split=entity.find("\r\n\r\n");size_t gap=4;
    auto lf=entity.find("\n\n");
    if(lf!=entity.npos && lf<split){split=lf;gap=2;}
    if(split==entity.npos||split>128*1024)return;
    std::string headers(entity.substr(0,split));
    headers.erase(std::remove(headers.begin(),headers.end(),'\r'),headers.end());
    auto body=entity.substr(split+gap);auto typeText=mimeField(headers,"Content-Type");
    auto media=trimMimeSpace(std::string_view(typeText).substr(0,typeText.find(';')));
    if(equalsAscii(media.substr(0,10),"multipart/")) {
        auto boundary=mimeParameter(typeText,"boundary");if(boundary.empty()||boundary.size()>70)return;
        auto marker="--"+boundary, finish=marker+"--";size_t start=body.npos;
        for(size_t p=0;p<body.size();) {
            auto next=body.find('\n',p);
            auto line=body.substr(p,next==body.npos?next:next-p);
            if(!line.empty()&&line.back()=='\r')line.remove_suffix(1);
            line=trimMimeSpace(line);
            if(line==marker||line==finish) {
                if(start!=body.npos && p>=start)collectMedia(stripLineBreak(body.substr(start,p-start)),depth+1,files);
                if(line==finish)break;
                start=next==body.npos?body.npos:next+1;
            }
            if(next==body.npos)break;
            p=next+1;
        }
        return;
    }
    if(equalsAscii(media,"application/smil")||equalsAscii(media,"application/smil+xml"))return;
    auto disposition=mimeField(headers,"Content-Disposition");
    auto filename=mimeParameter(disposition,"filename");if(filename.empty())filename=mimeParameter(typeText,"name");
    if(filename.empty())filename=mimeField(headers,"Content-Location");
    if(filename.empty()&&!equalsAscii(trimMimeSpace(std::string_view(disposition).substr(0,disposition.find(';'))),"attachment")&&
        (media.empty()||equalsAscii(media,"text/plain")||equalsAscii(media,"text/html")))return;
    if(filename.empty())filename="attachment-"+std::to_string(files.size()+1);
    auto data=decodeMimeData(body,mimeField(headers,"Content-Transfer-Encoding"));
    if(data.empty())return;
    files.push_back({safeAttachmentName(std::wstring(winrt::to_hstring(filename))),
        std::wstring(winrt::to_hstring(media.empty()?"application/octet-stream":media)),std::move(data)});
}
inline std::vector<Attachment> attachmentsFromMessage(Bytes const& packet) {
    std::vector<Attachment> result;
    if(packet.empty())return result;
    std::string_view doc(reinterpret_cast<char const*>(packet.data()),packet.size());
    auto start=doc.find("\nBEGIN:MSG\r\n");size_t skip=12;
    if(start==doc.npos){start=doc.find("\nBEGIN:MSG\n");skip=11;}
    if(start==doc.npos)return result;
    auto end=doc.rfind("\nEND:MSG"); if(end==doc.npos||end<start+skip)return result;
    if(end && doc[end-1]=='\r')--end;
    auto body=doc.substr(start+skip,end-start-skip);
    std::string unescaped;unescaped.reserve(body.size());
    for(size_t pos=0;pos<body.size();){
        auto newline=body.find('\n',pos);auto next=newline==body.npos?body.size():newline+1;
        auto line=body.substr(pos,next-pos);auto slashes=line.find_first_not_of('/');
        if(slashes && slashes!=line.npos && line.substr(slashes,7)=="END:MSG")line.remove_prefix(1);
        unescaped.append(line);pos=next;
    }
    collectMedia(unescaped,0,result);return result;
}
inline std::string fileBase64(Bytes const& data) {
    DWORD length=0;
    if(!CryptBinaryToStringA(data.data(),static_cast<DWORD>(data.size()),CRYPT_STRING_BASE64,nullptr,&length))
        throw std::runtime_error("Windows could not encode the attachment.");
    std::string encoded(length,'\0');
    if(!CryptBinaryToStringA(data.data(),static_cast<DWORD>(data.size()),CRYPT_STRING_BASE64,encoded.data(),&length))
        throw std::runtime_error("Windows could not encode the attachment.");
    encoded.resize(length);return encoded;
}
inline std::string outgoingMms(std::wstring const& recipient,std::wstring const& caption,Attachment const& file) {
    auto phone=winrt::to_string(recipient);size_t first=!phone.empty()&&phone.front()=='+'?1:0;
    if(phone.size()-first<3||phone.size()-first>15||phone.find_first_not_of("0123456789",first)!=phone.npos)
        throw std::runtime_error("Enter a valid recipient phone number.");
    if(file.data.empty()||file.data.size()>maxAttachmentBytes)throw std::runtime_error("Choose an attachment between 1 byte and 8 MiB.");
    auto label=winrt::to_string(safeAttachmentName(file.name));
    for(auto& c:label)if(static_cast<unsigned char>(c)>=127||c=='"')c='_';
    auto mime=winrt::to_string(attachmentMime(file.name));
    auto text=winrt::to_string(caption);if(text.size()>16000)throw std::runtime_error("Keep the caption under 16,000 UTF-8 bytes.");
    std::string boundary="=_BlueDial_Media_1";
    while(text.find(boundary)!=text.npos)boundary+='x';
    std::string body="MIME-Version: 1.0\r\nTo: "+phone+"\r\nContent-Type: multipart/mixed; boundary=\""+boundary+"\"\r\n\r\n";
    if(!text.empty()){
        body+="--"+boundary+"\r\nContent-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n";
        for(size_t pos=0;pos<text.size();){
            auto eol=text.find_first_of("\r\n",pos);auto line=std::string_view(text).substr(pos,eol==text.npos?eol:eol-pos);
            auto slashes=line.find_first_not_of('/');if(slashes!=line.npos && line.substr(slashes,7)=="END:MSG")body+='/';
            body.append(line);
            if(eol==text.npos)break;
            body+="\r\n";pos=eol+1;if(text[eol]=='\r'&&pos<text.size()&&text[pos]=='\n')++pos;
        }
        body+="\r\n";
    }
    body+="--"+boundary+"\r\nContent-Type: "+mime+"; name=\""+label+"\"\r\nContent-Disposition: attachment; filename=\""+label+"\"\r\nContent-Transfer-Encoding: base64\r\n\r\n";
    body+=fileBase64(file.data);body+="--"+boundary+"--\r\n";
    auto message="BEGIN:MSG\r\n"+body+"\r\nEND:MSG\r\n";
    return "BEGIN:BMSG\r\nVERSION:1.0\r\nSTATUS:UNREAD\r\nTYPE:MMS\r\nFOLDER:telecom/msg/outbox\r\nBEGIN:BENV\r\nBEGIN:VCARD\r\nVERSION:2.1\r\nN:\r\nTEL:"+phone+
        "\r\nEND:VCARD\r\nBEGIN:BBODY\r\nENCODING:8BIT\r\n"+(text.empty()?"":"CHARSET:UTF-8\r\n")+"LENGTH:"+std::to_string(message.size())+"\r\n"+message+
        "END:BBODY\r\nEND:BENV\r\nEND:BMSG\r\n";
}
}
