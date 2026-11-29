#pragma once
#include <windows.h>
#include <algorithm>

// At small dock sizes keep all four native pages reachable. Scrollbar controls
// are inside the viewport so the host never mistakes them for a window frame.
struct CompactView {
    static constexpr int minWidth=760,minHeight=555;
    HWND horizontal=nullptr,vertical=nullptr;
    int x=0,y=0,width=0,height=0,pageWidth=0,pageHeight=0;
    HWND previousFocus=nullptr;
    void create(HWND parent){
        auto bar=[parent](DWORD direction,LPCWSTR name){
            return CreateWindowExW(0,L"SCROLLBAR",name,WS_CHILD|direction,0,0,0,0,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
        };
        horizontal=bar(SBS_HORZ,L"Scroll page horizontally");vertical=bar(SBS_VERT,L"Scroll page vertically");
    }
    void size(int w,int h){
        const int v=GetSystemMetrics(SM_CXVSCROLL),s=GetSystemMetrics(SM_CYHSCROLL);
        bool horiz=w<minWidth,vert=h<minHeight;
        if(vert&&w-v<minWidth)horiz=true;
        if(horiz&&h-s<minHeight)vert=true;
        pageWidth=std::max(1,w-(vert?v:0));pageHeight=std::max(1,h-(horiz?s:0));
        width=std::max(minWidth,pageWidth);height=std::max(minHeight,pageHeight);
        x=std::clamp(x,0,width-pageWidth);y=std::clamp(y,0,height-pageHeight);
        auto bar=[](HWND handle,bool shown,int left,int top,int w,int h,int max,int page,int pos){
            if(!handle)return;
            if(!shown){
                if(GetWindowLongPtrW(handle,GWL_STYLE)&WS_VISIBLE)ShowWindow(handle,SW_HIDE);
                return;
            }
            SCROLLINFO info{sizeof(info),SIF_RANGE|SIF_PAGE|SIF_POS,0,max-1,static_cast<UINT>(page),pos,0};
            SetScrollInfo(handle,SB_CTL,&info,TRUE);
            SetWindowPos(handle,HWND_TOP,left,top,w,h,SWP_NOACTIVATE|SWP_SHOWWINDOW);
        };
        bar(horizontal,horiz,0,pageHeight,pageWidth,s,width,pageWidth,x);
        bar(vertical,vert,pageWidth,0,v,pageHeight,height,pageHeight,y);
    }
    void scroll(bool across,UINT command,int delta=0){
        int& pos=across?x:y;
        const int page=across?pageWidth:pageHeight,max=(across?width:height)-page;
        switch(command){
        case SB_LINEUP:pos-=32;break;case SB_LINEDOWN:pos+=32;break;
        case SB_PAGEUP:pos-=page;break;case SB_PAGEDOWN:pos+=page;break;
        case SB_TOP:pos=0;break;case SB_BOTTOM:pos=max;break;
        case SB_THUMBTRACK:case SB_THUMBPOSITION:{
            SCROLLINFO info{sizeof(info),SIF_TRACKPOS};
            if(GetScrollInfo(across?horizontal:vertical,SB_CTL,&info))pos=info.nTrackPos;
            break;
        }
        default:pos+=delta;break;
        }
        pos=std::clamp(pos,0,max);
    }
    bool revealNewFocus(HWND parent){
        auto focus=GetFocus();
        if(focus==previousFocus)return false;
        previousFocus=focus;
        if(!focus||focus==horizontal||focus==vertical||!IsChild(parent,focus)||
            (width==pageWidth&&height==pageHeight))return false;
        RECT r{};GetWindowRect(focus,&r);MapWindowPoints(nullptr,parent,reinterpret_cast<POINT*>(&r),2);
        auto offset=[](int nearEdge,int farEdge,int page){
            if(nearEdge>=0&&farEdge<=page)return 0;
            // A large conversation view or list can be partially visible.
            if(farEdge-nearEdge>=page&&farEdge>0&&nearEdge<page)return 0;
            return nearEdge<0?nearEdge:farEdge-page;
        };
        int nextX=std::clamp(x+offset(r.left,r.right,pageWidth),0,width-pageWidth);
        int nextY=std::clamp(y+offset(r.top,r.bottom,pageHeight),0,height-pageHeight);
        bool changed=nextX!=x||nextY!=y;x=nextX;y=nextY;return changed;
    }
} compact;
