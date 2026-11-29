#pragma once

#include <windows.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <algorithm>
#include <cwctype>
#include <functional>
#include <map>
#include <new>
#include <string>
#include <vector>
#include "pointer.h"

namespace blueChat {

struct Row { std::wstring name, preview; };
struct Bubble { std::wstring id, body, caption; bool outgoing = false; std::wstring fileLabel; };

namespace detail {
constexpr COLORREF panel = RGB(34,33,30), ink = RGB(236,232,225), muted = RGB(184,178,168);
constexpr COLORREF incoming = RGB(48,46,42), outgoing = RGB(88,57,45);

inline void fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc,color);
    FillRect(dc,&rect,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline void roundFill(HDC dc, RECT rect, int radius, COLORREF color) {
    using namespace Gdiplus;
    int w=rect.right-rect.left, h=rect.bottom-rect.top, d=std::min({2*radius,w,h});
    if (d<=0) return;
    Graphics graphics(dc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath path;
    path.AddArc(rect.left,rect.top,d,d,180,90);
    path.AddArc(rect.right-d,rect.top,d,d,270,90);
    path.AddArc(rect.right-d,rect.bottom-d,d,d,0,90);
    path.AddArc(rect.left,rect.bottom-d,d,d,90,90);
    path.CloseFigure();
    SolidBrush brush(Color(255,GetRValue(color),GetGValue(color),GetBValue(color)));
    graphics.FillPath(&brush,&path);
}

inline void label(HDC dc, std::wstring const& text, RECT rect, HFONT font, COLORREF color, UINT flags) {
    if (rect.right<=rect.left) return;
    SelectObject(dc,font);
    SetTextColor(dc,color);
    SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,text.c_str(),static_cast<int>(text.size()),&rect,flags|DT_NOPREFIX);
}

inline std::wstring initials(std::wstring const& name) {
    size_t first=name.find_first_not_of(L" \t");
    if (first==std::wstring::npos) return L"?";
    if (iswdigit(name[first]) || name[first]==L'+' || name[first]==L'(') {
        std::wstring digits;
        for (auto c:name) if (iswdigit(c)) digits+=c;
        return digits.empty()?L"#":digits.substr(digits.size()>2?digits.size()-2:0);
    }
    auto letter=[&](size_t at) {
        if (IS_HIGH_SURROGATE(name[at]) && at+1<name.size() && IS_LOW_SURROGATE(name[at+1])) return name.substr(at,2);
        return std::wstring(1,static_cast<wchar_t>(towupper(name[at])));
    };
    auto out=letter(first);
    auto end=name.find_last_not_of(L" \t");
    auto lastSpace=name.find_last_of(L" \t",end);
    if (lastSpace!=std::wstring::npos && lastSpace>=first) out+=letter(lastSpace+1);
    return out;
}
} // namespace detail

inline void drawRow(DRAWITEMSTRUCT const& item, Row const& row, HFONT normal, HFONT captionFont) {
    using namespace detail;
    if (item.itemID==static_cast<UINT>(-1)) return;
    HDC dc=item.hDC;
    int saved=SaveDC(dc);
    RECT area=item.rcItem;
    fill(dc,area,panel);
    bool selected=(item.itemState&ODS_SELECTED)!=0;
    RECT card=area;
    InflateRect(&card,-3,-2);
    if (selected) roundFill(dc,card,10,RGB(63,48,39));
    else if(phonePointer::hotRow(item.hwndItem)==static_cast<int>(item.itemID))
        roundFill(dc,card,10,RGB(48,46,42));
    int height=card.bottom-card.top;
    int avatar=std::min(36,std::max(22,height-16));
    int center=(card.top+card.bottom)/2;
    RECT circle{card.left+8,center-avatar/2,card.left+8+avatar,center-avatar/2+avatar};
    size_t seed=0;
    for (auto c:row.name) seed=seed*31+c;
    constexpr COLORREF colors[]{RGB(78,59,48),RGB(63,59,72),RGB(51,65,55),RGB(77,66,48)};
    roundFill(dc,circle,avatar/2,colors[seed%4]);
    label(dc,initials(row.name),circle,captionFont,ink,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    RECT title{circle.right+10,center-21,card.right-8,center+1};
    RECT preview{title.left,center+2,title.right,center+23};
    label(dc,row.name,title,normal,ink,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    auto line=row.preview;
    std::replace(line.begin(),line.end(),L'\r',L' ');
    std::replace(line.begin(),line.end(),L'\n',L' ');
    label(dc,line,preview,captionFont,muted,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    if ((item.itemState&ODS_FOCUS) && !(item.itemState&ODS_NOFOCUSRECT)) {
        InflateRect(&card,-2,-2);
        DrawFocusRect(dc,&card);
    }
    RestoreDC(dc,saved);
}

namespace detail {
struct Message {
    Bubble bubble;
    HWND editor=nullptr, fileButton=nullptr;
    int width=0, height=0, measuredAt=0;
    RECT card{};
};

struct Transcript {
    HFONT font=nullptr, captionFont=nullptr;
    HWND measure=nullptr, rail=nullptr;
    std::wstring key, empty;
    std::vector<Message> rows;
    int total=0, viewport=0, offset=0, wheelRemainder=0, lineHeight=20, captionHeight=19;
    bool layingOut=false;
    bool railHot=false;
    int grab=-1;
    std::function<void(std::wstring const&)> files;
};
constexpr int padX=13, padY=8, side=15, gap=11, railWidth=13;

inline Transcript* state(HWND window) {
    return reinterpret_cast<Transcript*>(GetWindowLongPtrW(window,GWLP_USERDATA));
}

inline LRESULT CALLBACK editProc(HWND edit, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg==WM_MOUSEWHEEL || (msg==WM_KEYDOWN && (wp==VK_PRIOR || wp==VK_NEXT)))
        return SendMessageW(GetParent(edit),msg,wp,lp);
    if (msg==WM_KEYDOWN && wp=='A' && (GetKeyState(VK_CONTROL)&0x8000)) {
        SendMessageW(edit,EM_SETSEL,0,-1);
        return 0;
    }
    if (msg==WM_NCDESTROY) RemoveWindowSubclass(edit,editProc,id);
    return DefSubclassProc(edit,msg,wp,lp);
}

// Standard multiline edits provide text selection, copying and accessible values for message bodies.
inline HWND makeEdit(HWND parent, HFONT font) {
    HWND edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|ES_READONLY|ES_MULTILINE|ES_AUTOVSCROLL|ES_NOHIDESEL,
        0,0,4,4,parent,nullptr,reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent,GWLP_HINSTANCE)),nullptr);
    SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
    SendMessageW(edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,0);
    return edit;
}

inline std::wstring editText(std::wstring const& body) {
    std::wstring out;
    out.reserve(body.size());
    for (size_t i=0;i<body.size();++i) {
        if (body[i]==L'\r' || body[i]==L'\n') {
            if (body[i]==L'\r' && i+1<body.size() && body[i+1]==L'\n') ++i;
            out+=L"\r\n";
        } else out+=body[i];
    }
    return out;
}

inline int textHeight(HDC dc, HFONT font) {
    SelectObject(dc,font);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc,&metrics);
    return std::max(1,static_cast<int>(metrics.tmHeight));
}

inline void measure(Message& row, int maxWidth, Transcript& s, HDC dc) {
    if (maxWidth==row.measuredAt) return;
    int maxText=std::max(1,maxWidth-2*padX);
    int textWidth=maxText;
    if (row.bubble.body.size()<=256) {
        RECT natural{};
        DrawTextW(dc,row.bubble.body.c_str(),-1,&natural,DT_CALCRECT|DT_NOPREFIX|DT_EXPANDTABS);
        textWidth=std::clamp(static_cast<int>(natural.right)+3,std::min(18,maxText),maxText);
    }
    SetWindowPos(s.measure,nullptr,0,0,textWidth,3*s.lineHeight,SWP_NOACTIVATE|SWP_NOZORDER);
    RECT format{0,0,textWidth,3*s.lineHeight};
    SendMessageW(s.measure,EM_SETRECTNP,0,reinterpret_cast<LPARAM>(&format));
    SetWindowTextW(s.measure,row.bubble.body.c_str());
    int lines=std::max(1,static_cast<int>(SendMessageW(s.measure,EM_GETLINECOUNT,0,0)));
    row.width=textWidth+2*padX;
    if(!row.bubble.fileLabel.empty())row.width=std::min(maxWidth,std::max(170,row.width));
    row.height=lines*s.lineHeight+2*padY+2+(row.bubble.fileLabel.empty()?0:32);
    row.measuredAt=maxWidth;
}

inline bool visible(Message const& row, Transcript const& s) {
    return row.card.bottom+s.captionHeight>=s.offset && row.card.top<s.offset+s.viewport;
}

inline void positionEditors(HWND window, Transcript& s) {
    for (auto& row:s.rows) {
        if (!visible(row,s)) {
            if(row.fileButton){DestroyWindow(row.fileButton);row.fileButton=nullptr;}
            if (row.editor) {
                if (GetFocus()==row.editor) SetFocus(window);
                DestroyWindow(row.editor);
                row.editor=nullptr;
            }
            continue;
        }
        if (!row.editor) {
            row.editor=makeEdit(window,s.font);
            if (!row.editor) continue;
            SetWindowLongPtrW(row.editor,GWLP_USERDATA,row.bubble.outgoing?1:0);
            SetWindowSubclass(row.editor,editProc,1,0);
            SetWindowTextW(row.editor,row.bubble.body.c_str());
        }
        RECT r=row.card;
        OffsetRect(&r,0,-s.offset);
        InflateRect(&r,-padX,-padY);
        if(!row.bubble.fileLabel.empty()){
            if(!row.fileButton){
                row.fileButton=CreateWindowW(L"BUTTON",row.bubble.fileLabel.c_str(),WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,1,1,window,nullptr,nullptr,nullptr);
                phonePointer::bind(row.fileButton);
                SendMessageW(row.fileButton,WM_SETFONT,reinterpret_cast<WPARAM>(s.captionFont),FALSE);
            }
            SetWindowPos(row.fileButton,nullptr,r.left,r.bottom-29,r.right-r.left,27,SWP_NOZORDER|SWP_NOACTIVATE|SWP_SHOWWINDOW);r.bottom-=32;
        }
        SetWindowPos(row.editor,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,
            SWP_NOACTIVATE|SWP_NOZORDER|SWP_SHOWWINDOW);
        RECT format{0,0,r.right-r.left,r.bottom-r.top};
        SendMessageW(row.editor,EM_SETRECTNP,0,reinterpret_cast<LPARAM>(&format));
    }
    InvalidateRect(window,nullptr,FALSE);
}

struct Anchor { std::wstring id; int delta=0; bool follow=true; };

inline Anchor scrollAnchor(Transcript const& s) {
    Anchor a;
    a.follow=s.offset+s.viewport>=s.total-4;
    if (!a.follow) {
        for (auto const& row:s.rows) if (visible(row,s)) {
            a.id=row.bubble.id;
            a.delta=s.offset-row.card.top;
            break;
        }
    }
    return a;
}

inline void layout(HWND window, Transcript& s, Anchor const& anchor) {
    if (!s.measure || s.layingOut) return;
    s.layingOut=true;
    HDC dc=GetDC(window);
    auto oldFont=SelectObject(dc,s.font);
    RECT rect{};GetClientRect(window,&rect);
    s.viewport=rect.bottom;
    int inner=std::max(1,static_cast<int>(rect.right)-2*side);
    int maxWidth=std::min(inner,std::clamp(inner*84/100,72,590));
    int y=10;
    for(auto& row:s.rows){
        measure(row,maxWidth,s,dc);
        int x=row.bubble.outgoing?rect.right-side-row.width:side;
        row.card={x,y,x+row.width,y+row.height};
        y=row.card.bottom+s.captionHeight+gap;
        if(!anchor.follow&&row.bubble.id==anchor.id)s.offset=row.card.top+anchor.delta;
    }
    s.total=s.rows.empty()?0:y;
    int maxOffset=std::max(0,s.total-s.viewport);
    s.offset=anchor.follow?maxOffset:std::clamp(s.offset,0,maxOffset);
    SCROLLINFO scroll{sizeof(scroll),SIF_RANGE|SIF_PAGE|SIF_POS,0,std::max(0,s.total-1),static_cast<UINT>(std::max(1,s.viewport)),s.offset,0};
    SetScrollInfo(s.rail,SB_CTL,&scroll,FALSE);
    SetWindowPos(s.rail,nullptr,std::max(0L,rect.right-railWidth),0,railWidth,s.viewport,
        SWP_NOZORDER|SWP_NOACTIVATE|(maxOffset&&s.viewport>0?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
    InvalidateRect(s.rail,nullptr,FALSE);
    SelectObject(dc,oldFont);
    ReleaseDC(window,dc);
    positionEditors(window,s);
    s.layingOut=false;
}

inline void scrollTo(HWND window, Transcript& s, int position) {
    position=std::clamp(position,0,std::max(0,s.total-s.viewport));
    if (position==s.offset) return;
    s.offset=position;
    SCROLLINFO scroll{sizeof(scroll),SIF_POS,0,0,0,position,0};
    SetScrollInfo(s.rail,SB_CTL,&scroll,FALSE);
    InvalidateRect(s.rail,nullptr,FALSE);
    positionEditors(window,s);
}

// The thumb sits inside the bubble margin so incoming messages never change
// the wrapping width. A native scrollbar still exposes its range to Windows.
struct RailGeometry {
    int inset,length,thumb,travel,maximum,top;
    explicit RailGeometry(Transcript const& s) {
        inset=std::min(5,s.viewport/4);
        length=std::max(0,s.viewport-2*inset);
        maximum=std::max(0,s.total-s.viewport);
        thumb=std::clamp(MulDiv(length,s.viewport,std::max(1,s.total)),std::min(26,length),length);
        travel=length-thumb;
        top=inset+MulDiv(s.offset,travel,std::max(1,maximum));
    }
};
inline void paintRail(HWND rail,HDC dc,Transcript const& s){
    RECT client{};GetClientRect(rail,&client);
    const RailGeometry g(s);
    HIGHCONTRASTW contrast{sizeof(contrast),0,nullptr};
    bool highContrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0)&&(contrast.dwFlags&HCF_HIGHCONTRASTON);
    fill(dc,client,highContrast?GetSysColor(COLOR_WINDOW):panel);
    int width=(s.railHot||s.grab>=0)?7:5;
    int left=(client.right-width)/2;
    auto color=highContrast?GetSysColor(COLOR_WINDOWTEXT):s.grab>=0?RGB(219,153,124):s.railHot?RGB(171,158,140):RGB(116,109,97);
    roundFill(dc,{left,g.top,left+width,g.top+g.thumb},width/2,color);
}
inline LRESULT CALLBACK railProc(HWND rail,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR){
    HWND transcript=GetParent(rail);
    auto s=state(transcript);
    if(!s)return DefSubclassProc(rail,msg,wp,lp);
    const int y=static_cast<short>(HIWORD(lp));
    switch(msg){
    case WM_PAINT:{PAINTSTRUCT ps{};auto dc=BeginPaint(rail,&ps);paintRail(rail,dc,*s);EndPaint(rail,&ps);return 0;}
    case WM_PRINTCLIENT:paintRail(rail,reinterpret_cast<HDC>(wp),*s);return 0;
    case WM_ERASEBKGND:return 1;
    case WM_SETCURSOR:if(LOWORD(lp)==HTCLIENT){SetCursor(LoadCursorW(nullptr,IDC_HAND));return TRUE;}break;
    case WM_MOUSEWHEEL:case WM_KEYDOWN:return SendMessageW(transcript,msg,wp,lp);
    case WM_LBUTTONDOWN:case WM_LBUTTONDBLCLK:{
        SetFocus(transcript);
        RailGeometry g(*s);
        if(y>=g.top&&y<g.top+g.thumb){s->grab=y-g.top;SetCapture(rail);InvalidateRect(rail,nullptr,FALSE);}
        else scrollTo(transcript,*s,s->offset+(y<g.top?-1:1)*std::max(1,s->viewport-s->lineHeight));
        return 0;
    }
    case WM_MOUSEMOVE:{
        if(!s->railHot){
            s->railHot=true;TRACKMOUSEEVENT event{sizeof(event),TME_LEAVE,rail,0};TrackMouseEvent(&event);
            InvalidateRect(rail,nullptr,FALSE);
        }
        if(s->grab>=0&&GetCapture()==rail){
            RailGeometry g(*s);
            int track=std::clamp(y-g.inset-s->grab,0,g.travel);
            if(g.travel)scrollTo(transcript,*s,MulDiv(track,g.maximum,g.travel));
        }
        return 0;
    }
    case WM_MOUSELEAVE:s->railHot=false;InvalidateRect(rail,nullptr,FALSE);return 0;
    case WM_LBUTTONUP:case WM_CANCELMODE:
        if(GetCapture()==rail)ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:s->grab=-1;InvalidateRect(rail,nullptr,FALSE);return 0;
    }
    return DefSubclassProc(rail,msg,wp,lp);
}

inline void paint(HWND window, Transcript const& s) {
    PAINTSTRUCT ps{};
    HDC target=BeginPaint(window,&ps);
    RECT client{};
    GetClientRect(window,&client);
    HDC dc=CreateCompatibleDC(target);
    auto bitmap=CreateCompatibleBitmap(target,std::max<LONG>(1,client.right),std::max<LONG>(1,client.bottom));
    auto oldBitmap=SelectObject(dc,bitmap);
    fill(dc,client,panel);
    if (s.rows.empty()) {
        RECT prompt=client;
        InflateRect(&prompt,-16,0);
        RECT size{0,0,std::max<LONG>(1,prompt.right-prompt.left),0};
        SelectObject(dc,s.font);
        DrawTextW(dc,s.empty.c_str(),-1,&size,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);
        prompt.top=std::max<LONG>(4,(client.bottom-size.bottom)/2);
        label(dc,s.empty,prompt,s.font,muted,DT_CENTER|DT_WORDBREAK);
    }
    for (auto const& row:s.rows) {
        if (!visible(row,s)) continue;
        RECT rect=row.card;
        OffsetRect(&rect,0,-s.offset);
        roundFill(dc,rect,13,row.bubble.outgoing?outgoing:incoming);
        RECT caption{side+3,rect.bottom+2,client.right-side-3,rect.bottom+s.captionHeight};
        label(dc,row.bubble.caption,caption,s.captionFont,muted,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|(row.bubble.outgoing?DT_RIGHT:DT_LEFT));
    }
    if (GetFocus()==window && !(SendMessageW(window,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS)) {
        RECT focus=client;
        InflateRect(&focus,-1,-1);
        DrawFocusRect(dc,&focus);
    }
    BitBlt(target,ps.rcPaint.left,ps.rcPaint.top,ps.rcPaint.right-ps.rcPaint.left,ps.rcPaint.bottom-ps.rcPaint.top,
        dc,ps.rcPaint.left,ps.rcPaint.top,SRCCOPY);
    SelectObject(dc,oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window,&ps);
}

struct Fonts { HFONT normal,captionFont; };
inline LRESULT CALLBACK transcriptProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg==WM_NCCREATE) {
        auto fonts=static_cast<Fonts*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        auto data=new(std::nothrow) Transcript;
        if (!data) return FALSE;
        data->font=fonts->normal;
        data->captionFont=fonts->captionFont;
        SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(data));
    }
    auto s=state(window);
    if (!s) return DefWindowProcW(window,msg,wp,lp);
    switch (msg) {
    case WM_COMMAND:
        if(HIWORD(wp)==BN_CLICKED && lp)for(auto const& row:s->rows)if(row.fileButton==reinterpret_cast<HWND>(lp)&&s->files){auto id=row.bubble.id;s->files(id);return 0;}
        break;
    case WM_DRAWITEM: {
        auto item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);RECT box=item->rcItem;
        fill(item->hDC,box,phonePointer::hot(item->hwndItem)?RGB(76,61,51):RGB(61,52,45));
        wchar_t title[160]{};GetWindowTextW(item->hwndItem,title,160);InflateRect(&box,-7,0);label(item->hDC,title,box,s->captionFont,RGB(244,188,162),DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
        if(item->itemState&ODS_FOCUS)DrawFocusRect(item->hDC,&box);return TRUE;
    }
    case WM_CREATE: {
        s->measure=makeEdit(window,s->font);
        s->rail=CreateWindowExW(0,L"SCROLLBAR",L"Conversation scroll",WS_CHILD|SBS_VERT,0,0,railWidth,1,
            window,nullptr,reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window,GWLP_HINSTANCE)),nullptr);
        if(!s->measure||!s->rail||!SetWindowSubclass(s->rail,railProc,1,0))return -1;
        HDC dc=GetDC(window);
        auto old=SelectObject(dc,s->font);
        s->lineHeight=textHeight(dc,s->font);
        s->captionHeight=textHeight(dc,s->captionFont)+4;
        SelectObject(dc,old);
        ReleaseDC(window,dc);
        return 0;
    }
    case WM_SIZE: layout(window,*s,scrollAnchor(*s)); return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(window,nullptr,FALSE); return 0;
    case WM_LBUTTONDOWN: SetFocus(window); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(window,*s); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        auto color=GetWindowLongPtrW(reinterpret_cast<HWND>(lp),GWLP_USERDATA)?outgoing:incoming;
        HDC dc=reinterpret_cast<HDC>(wp);
        SetTextColor(dc,ink);
        SetBkColor(dc,color);
        SetDCBrushColor(dc,color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
        int page=std::max(s->lineHeight,s->viewport-s->lineHeight);
        switch (wp) {
        case VK_HOME: scrollTo(window,*s,0); break;
        case VK_END: scrollTo(window,*s,s->total); break;
        case VK_PRIOR: scrollTo(window,*s,s->offset-page); break;
        case VK_NEXT: scrollTo(window,*s,s->offset+page); break;
        case VK_UP: scrollTo(window,*s,s->offset-s->lineHeight); break;
        case VK_DOWN: scrollTo(window,*s,s->offset+s->lineHeight); break;
        default: return DefWindowProcW(window,msg,wp,lp);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const int delta=GET_WHEEL_DELTA_WPARAM(wp);
        if((delta>0&&s->offset==0)||(delta<0&&s->offset>=s->total-s->viewport)){
            s->wheelRemainder=0;
            return DefWindowProcW(window,msg,wp,lp);
        }
        UINT lines=3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&lines,0);
        int amount=lines==WHEEL_PAGESCROLL?s->viewport:s->lineHeight*static_cast<int>(std::min<UINT>(100,lines));
        int units=delta*amount+s->wheelRemainder;
        s->wheelRemainder=units%WHEEL_DELTA;
        scrollTo(window,*s,s->offset-units/WHEEL_DELTA);
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO info{sizeof(info),SIF_TRACKPOS};
        GetScrollInfo(s->rail,SB_CTL,&info);
        int next=s->offset;
        switch (LOWORD(wp)) {
        case SB_LINEUP: next-=s->lineHeight; break;
        case SB_LINEDOWN: next+=s->lineHeight; break;
        case SB_PAGEUP: next-=s->viewport; break;
        case SB_PAGEDOWN: next+=s->viewport; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: next=info.nTrackPos; break;
        case SB_TOP: next=0; break;
        case SB_BOTTOM: next=s->total; break;
        default: return 0;
        }
        scrollTo(window,*s,next);
        return 0;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(window,GWLP_USERDATA,0);
        delete s;
        break;
    }
    return DefWindowProcW(window,msg,wp,lp);
}
} // namespace detail

inline HWND createTranscript(HWND parent, int id, HFONT normal, HFONT captionFont) {
    using namespace detail;
    HINSTANCE instance=reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent,GWLP_HINSTANCE));
    WNDCLASSW wc{};
    wc.lpfnWndProc=transcriptProc;
    wc.hInstance=instance;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.lpszClassName=L"BlueDial.ConversationTranscript";
    if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    Fonts fonts{normal,captionFont};
    HWND widget=CreateWindowExW(0,wc.lpszClassName,L"Conversation messages",WS_CHILD|WS_TABSTOP|WS_CLIPCHILDREN,
        0,0,1,1,parent,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance,&fonts);
    if (widget) SetWindowTheme(widget,L"DarkMode_Explorer",nullptr);
    return widget;
}

inline void setTranscript(HWND window, std::wstring const& conversationKey, std::vector<Bubble> const& bubbles,
        std::wstring const& emptyText=L"Select a conversation to read its messages.") {
    using namespace detail;
    auto s=state(window);
    if (!s) return;
    bool sameThread=conversationKey==s->key;
    bool changed=!sameThread || s->rows.size()!=bubbles.size() || (bubbles.empty() && s->empty!=emptyText);
    if (!changed) {
        for (size_t i=0;i<bubbles.size();++i) {
            auto const& a=s->rows[i].bubble;
            auto const& b=bubbles[i];
            if (a.id!=b.id || a.caption!=b.caption || a.outgoing!=b.outgoing || a.fileLabel!=b.fileLabel || a.body!=editText(b.body)) {changed=true;break;}
        }
    }
    if (!changed) return;
    auto anchor=sameThread?scrollAnchor(*s):Anchor{};
    std::map<std::wstring,size_t> previous;
    if (sameThread) for (size_t i=0;i<s->rows.size();++i) previous.emplace(s->rows[i].bubble.id,i);
    std::vector<Message> rows;
    rows.reserve(bubbles.size());
    for (auto const& b:bubbles) {
        Message row;
        row.bubble={b.id,editText(b.body),b.caption,b.outgoing,b.fileLabel};
        auto found=previous.find(b.id);
        if (found!=previous.end()) {
            auto& old=s->rows[found->second];
            if (old.bubble.body==row.bubble.body && old.bubble.outgoing==row.bubble.outgoing && old.bubble.fileLabel==row.bubble.fileLabel) {
                row.measuredAt=old.measuredAt;
                row.width=old.width;
                row.height=old.height;
                row.editor=old.editor;
                old.editor=nullptr;row.fileButton=old.fileButton;old.fileButton=nullptr;
            }
            previous.erase(found);
        }
        rows.push_back(std::move(row));
    }
    for(auto& old:s->rows)if(old.fileButton)DestroyWindow(old.fileButton);
    for (auto& old:s->rows) if (old.editor) {
        if (GetFocus()==old.editor) SetFocus(window);
        DestroyWindow(old.editor);
    }
    s->key=conversationKey;
    s->empty=emptyText;
    s->rows=std::move(rows);
    layout(window,*s,anchor);
}
} // namespace blueChat
