#pragma once
#include <windows.h>
#include <commctrl.h>
#include <initializer_list>

namespace phonePointer {
inline bool hot(HWND control){return GetPropW(control,L"Phone.PointerInside")!=nullptr;}
inline int hotRow(HWND list){
    return static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(list,L"Phone.PointerRow")))-1;
}
// Both directories are fixed-height, owner-drawn list boxes. Native
// LB_ITEMFROMPOINT also returns the nearest item in the blank space below it.
inline int rowAt(HWND list,POINT point){
    RECT bounds{},first{};
    if(!GetClientRect(list,&bounds)||!PtInRect(&bounds,point))return -1;
    int top=static_cast<int>(SendMessageW(list,LB_GETTOPINDEX,0,0));
    if(top<0||SendMessageW(list,LB_GETITEMRECT,top,reinterpret_cast<LPARAM>(&first))==LB_ERR)return -1;
    int height=first.bottom-first.top;
    if(height<=0||point.y<first.top)return -1;
    int row=top+(point.y-first.top)/height;
    return row<SendMessageW(list,LB_GETCOUNT,0,0)?row:-1;
}
inline void highlightRow(HWND list,int row){
    int old=hotRow(list);
    if(old==row)return;
    if(row<0)RemovePropW(list,L"Phone.PointerRow");
    else SetPropW(list,L"Phone.PointerRow",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(row)+1));
    RECT bounds{};
    for(int index:{old,row})
        if(index>=0&&SendMessageW(list,LB_GETITEMRECT,index,reinterpret_cast<LPARAM>(&bounds))!=LB_ERR)
            InvalidateRect(list,&bounds,FALSE);
}
inline void leave(HWND control,bool list){
    if(RemovePropW(control,L"Phone.PointerInside")&&!list)InvalidateRect(control,nullptr,FALSE);
    if(list)highlightRow(control,-1);
}
inline LRESULT CALLBACK controlProc(HWND control,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR list){
    if(msg==WM_SETCURSOR&&reinterpret_cast<HWND>(wp)==control&&LOWORD(lp)==HTCLIENT){
        bool action=IsWindowEnabled(control)!=FALSE;
        if(action&&list){
            POINT p{};
            action=GetCursorPos(&p)&&ScreenToClient(control,&p)&&rowAt(control,p)>=0;
        }
        SetCursor(LoadCursorW(nullptr,action?IDC_HAND:IDC_ARROW));return TRUE;
    }
    if(msg==WM_MOUSEMOVE&&IsWindowEnabled(control)){
        POINT p{static_cast<short>(LOWORD(lp)),static_cast<short>(HIWORD(lp))};
        RECT bounds{};GetClientRect(control,&bounds);
        if(!PtInRect(&bounds,p)){
            // A pressed button can keep receiving moves outside its client area.
            leave(control,list!=0);
            return DefSubclassProc(control,msg,wp,lp);
        }
        if(!hot(control)){
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,control,0};
            if(TrackMouseEvent(&track))SetPropW(control,L"Phone.PointerInside",reinterpret_cast<HANDLE>(1));
            if(!list)InvalidateRect(control,nullptr,FALSE);
        }
        if(list)highlightRow(control,rowAt(control,p));
    }else if(msg==WM_MOUSELEAVE||(msg==WM_SHOWWINDOW&&!wp)||(msg==WM_ENABLE&&!wp)){
        leave(control,list!=0);
    }else if(list&&msg==WM_PAINT&&hot(control)){
        // A wheel, keyboard scroll, or list refresh can move a different
        // contact underneath a stationary pointer.
        POINT p{};
        if(GetCursorPos(&p)&&WindowFromPoint(p)==control&&ScreenToClient(control,&p)){
            int index=rowAt(control,p);
            if(index!=hotRow(control)){
                highlightRow(control,index);
                SetCursor(LoadCursorW(nullptr,index>=0?IDC_HAND:IDC_ARROW));
            }
        }
    }else if(msg==WM_NCDESTROY){
        RemovePropW(control,L"Phone.PointerInside");RemovePropW(control,L"Phone.PointerRow");
        RemoveWindowSubclass(control,controlProc,id);
    }
    return DefSubclassProc(control,msg,wp,lp);
}
inline void bind(HWND control,bool rows=false){
    if(control)SetWindowSubclass(control,controlProc,1,rows?1:0);
}
}
