#pragma once

namespace blueMessages {
struct Contact { std::wstring name, number; };
struct CardPage { std::vector<Contact> contacts; uint32_t cards=0; };
inline std::string unescapeCard(std::string_view text) {
    std::string value;
    for(size_t i=0;i<text.size();++i) {
        char c=text[i];
        if(c=='\\' && i+1<text.size()) {
            c=text[++i]; if(c=='n'||c=='N') c=' ';
        }
        if(c>=' ' || static_cast<unsigned char>(c)>=128) value.push_back(c);
    }
    return value;
}
inline CardPage parsePhonebook(Bytes const& payload) {
    std::string cards(payload.begin(),payload.end());
    std::vector<std::string> lines;
    for(size_t p=0;p<cards.size();) {
        size_t end=cards.find('\n',p);
        auto line=std::string_view(cards).substr(p,end==cards.npos?end:end-p);
        if(!line.empty() && line.back()=='\r')line.remove_suffix(1);
        if(!line.empty() && (line.front()==' '||line.front()=='\t') && !lines.empty())lines.back().append(line.substr(1));
        else lines.emplace_back(line);
        if(end==cards.npos)break;
        p=end+1;
    }
    CardPage page; bool inCard=false;std::string label,structured;
    std::vector<std::string> numbers;
    for(auto const& line:lines) {
        if(equalsAscii(line,"BEGIN:VCARD")) {inCard=true;label.clear();structured.clear();numbers.clear();continue;}
        if(!inCard)continue;
        if(equalsAscii(line,"END:VCARD")) {
            ++page.cards;inCard=false;
            auto display=trimMimeSpace(label.empty()?structured:label);
            for(auto const& number:numbers)page.contacts.push_back({std::wstring(winrt::to_hstring(display)),std::wstring(winrt::to_hstring(number))});
            continue;
        }
        auto colon=line.find(':'); if(colon==line.npos)continue;
        auto attribute=std::string_view(line).substr(0,colon);
        auto key=attribute.substr(0,attribute.find(';')); auto dot=key.rfind('.');
        if(dot!=key.npos)key.remove_prefix(dot+1);
        auto value=std::string_view(line).substr(colon+1);
        if(equalsAscii(key,"FN"))label=unescapeCard(value);
        if(equalsAscii(key,"N")) {
            std::vector<std::string> fields;
            size_t start=0;
            for(size_t i=0;i<=value.size();++i) {
                if(i<value.size() && value[i]=='\\') {if(i+1<value.size())++i;continue;}
                if(i==value.size() || value[i]==';') {fields.push_back(unescapeCard(value.substr(start,i-start)));start=i+1;}
            }
            for(auto index:{3u,1u,2u,0u,4u})if(index<fields.size()&&!fields[index].empty()) {
                if(!structured.empty())structured+=' ';structured+=fields[index];
            }
        }
        if(equalsAscii(key,"TEL")) {
            value=trimMimeSpace(value);
            if(equalsAscii(value.substr(0,4),"tel:"))value.remove_prefix(4);
            auto number=unescapeCard(value); if(!number.empty())numbers.push_back(std::move(number));
        }
    }
    return page;
}
}
