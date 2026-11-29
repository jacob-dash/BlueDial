#pragma once
#include "pointer.h"
#include <wincodec.h>
#pragma comment(lib,"windowscodecs.lib")

namespace receivedFiles {
struct File {
    std::wstring name,mime;
    std::filesystem::path source;
    std::shared_ptr<blueMessages::Bytes const> bytes;
    bool available() const {
        if(bytes)return !bytes->empty();
        std::error_code error;
        return !source.empty()&&std::filesystem::is_regular_file(source,error);
    }
};
struct Preview {
    UINT width=0,height=0;
    std::vector<uint32_t> pixels;
};
inline Preview decodeImage(File const& file) {
    Preview preview;
    // Decode only raster images through installed Windows Imaging Component codecs.
    // Keep the original bytes on disk when previewing files from a phone backup.
    auto mime=file.mime.empty()?blueMessages::attachmentMime(file.name):file.mime;
    if(_wcsnicmp(mime.c_str(),L"image/",6)!=0)return preview;
    std::error_code ec;
    auto size=file.bytes?file.bytes->size():std::filesystem::file_size(file.source,ec);
    if(ec||!size||size>32*1024*1024)return preview;
    winrt::com_ptr<IWICImagingFactory> factory;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(factory.put()))))return preview;
    winrt::com_ptr<IWICStream> stream;winrt::com_ptr<IWICBitmapDecoder> decoder;
    if(file.bytes){
        if(FAILED(factory->CreateStream(stream.put())) ||
           FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(file.bytes->data()),static_cast<DWORD>(size))) ||
           FAILED(factory->CreateDecoderFromStream(stream.get(),nullptr,WICDecodeMetadataCacheOnDemand,decoder.put())))return preview;
    }else if(FAILED(factory->CreateDecoderFromFilename(file.source.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder.put())))return preview;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    UINT width=0,height=0;
    if(FAILED(decoder->GetFrame(0,frame.put()))||FAILED(frame->GetSize(&width,&height))||!width||!height||
       width>20000||height>20000||static_cast<uint64_t>(width)*height>48000000)return preview;
    auto scale=std::min({1.0,1600.0/width,1200.0/height});
    auto w=std::max(1u,static_cast<UINT>(width*scale)),h=std::max(1u,static_cast<UINT>(height*scale));
    winrt::com_ptr<IWICBitmapScaler> scaler;
    winrt::com_ptr<IWICFormatConverter> converter;
    if(FAILED(factory->CreateBitmapScaler(scaler.put())) ||
       FAILED(scaler->Initialize(frame.get(),w,h,WICBitmapInterpolationModeFant)) ||
       FAILED(factory->CreateFormatConverter(converter.put())) ||
       FAILED(converter->Initialize(scaler.get(),GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom)))return preview;
    preview.pixels.resize(static_cast<size_t>(w)*h);
    if(FAILED(converter->CopyPixels(nullptr,w*4,w*h*4,reinterpret_cast<BYTE*>(preview.pixels.data()))))return {};
    // Composite translucent pixels on the viewer surface before drawing the DIB.
    constexpr uint32_t base=30;
    for(auto& pixel:preview.pixels){
        auto alpha=pixel>>24;
        if(alpha!=255){
            auto add=base*(255-alpha)/255;
            pixel=(std::min(255u,((pixel>>16)&255)+add)<<16)|(std::min(255u,((pixel>>8)&255)+add)<<8)|std::min(255u,(pixel&255)+add);
        }
    }
    preview.width=w;preview.height=h;return preview;
}
inline void save(File file){
    auto dest=library::pick(library::Picker::Save,L"Save attachment",blueMessages::safeAttachmentName(file.name));
    if(dest.empty())return;
    std::error_code ec;
    if(!file.source.empty()&&std::filesystem::equivalent(file.source,dest,ec)){
        status(L"This is the original attachment file. Choose a different destination.");return;
    }
    GUID guid{};winrt::check_hresult(CoCreateGuid(&guid));wchar_t key[40]{};StringFromGUID2(guid,key,40);
    auto staging=dest.parent_path()/(std::wstring(L".BlueDial-")+key+L".tmp");
    if(file.bytes){
        auto out=CreateFileW(staging.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(out==INVALID_HANDLE_VALUE)throw std::runtime_error("Windows could not create the saved file.");
        DWORD count=0,required=static_cast<DWORD>(file.bytes->size());
        bool written=WriteFile(out,file.bytes->data(),required,&count,nullptr)&&count==required&&FlushFileBuffers(out);
        CloseHandle(out);
        if(!written){DeleteFileW(staging.c_str());throw std::runtime_error("Windows could not write the complete attachment.");}
    }else{
        if(!CopyFileW(file.source.c_str(),staging.c_str(),TRUE)){
            DeleteFileW(staging.c_str());throw std::runtime_error("The backup attachment could not be copied.");
        }
    }
    if(!MoveFileExW(staging.c_str(),dest.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){
        DeleteFileW(staging.c_str());throw std::runtime_error("Windows could not finish saving the attachment.");
    }
    status(L"Attachment saved.");
}
struct View { File file; Preview image; HWND saveButton=nullptr; bool owned=false; };
inline HWND viewer=nullptr;
inline void textLine(HDC dc,RECT rect,std::wstring const& value,HFONT face,COLORREF color,UINT format){
    SelectObject(dc,face);SetTextColor(dc,color);SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,value.c_str(),-1,&rect,format|DT_NOPREFIX);
}
inline LRESULT CALLBACK viewProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
    auto data=reinterpret_cast<View*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    switch(msg){
    case WM_NCCREATE:
        data=reinterpret_cast<View*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(data));break;
    case WM_CREATE:{
        BOOL dark=TRUE;DwmSetWindowAttribute(hwnd,20,&dark,sizeof(dark));
        data->saveButton=CreateWindowW(L"BUTTON",L"Save a copy",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,
            0,0,112,32,hwnd,reinterpret_cast<HMENU>(1),nullptr,nullptr);
        phonePointer::bind(data->saveButton);
        SendMessageW(data->saveButton,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
        EnableWindow(data->saveButton,data->file.available());return 0;
    }
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize={340,240};return 0;
    case WM_SIZE:
        if(data&&data->saveButton)SetWindowPos(data->saveButton,nullptr,std::max(10,static_cast<int>(LOWORD(lp))-128),
            std::max(8,static_cast<int>(HIWORD(lp))-46),112,32,SWP_NOZORDER|SWP_NOACTIVATE);
        InvalidateRect(hwnd,nullptr,FALSE);return 0;
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{
        PAINTSTRUCT ps{};auto paint=BeginPaint(hwnd,&ps);RECT r{};GetClientRect(hwnd,&r);
        HBRUSH bg=CreateSolidBrush(skin::bg);FillRect(paint,&r,bg);DeleteObject(bg);
        if(data){
            RECT title{18,7,r.right-18,42};
            textLine(paint,title,data->file.name,headingFont,skin::ink,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
            RECT canvas{12,49,r.right-12,r.bottom-60};auto panel=CreateSolidBrush(skin::panel);FillRect(paint,&canvas,panel);DeleteObject(panel);
            if(!data->image.pixels.empty()){
                auto& im=data->image;
                auto scale=std::min(double(canvas.right-canvas.left)/im.width,double(canvas.bottom-canvas.top)/im.height);
                int w=std::max(1,static_cast<int>(im.width*scale)),h=std::max(1,static_cast<int>(im.height*scale));
                BITMAPINFO info{};auto& dib=info.bmiHeader;dib.biSize=sizeof(dib);dib.biWidth=im.width;dib.biHeight=-static_cast<LONG>(im.height);
                dib.biPlanes=1;dib.biBitCount=32;dib.biCompression=BI_RGB;
                SetStretchBltMode(paint,HALFTONE);SetBrushOrgEx(paint,0,0,nullptr);
                StretchDIBits(paint,canvas.left+(canvas.right-canvas.left-w)/2,canvas.top+(canvas.bottom-canvas.top-h)/2,w,h,
                    0,0,im.width,im.height,im.pixels.data(),&info,DIB_RGB_COLORS,SRCCOPY);
            }else{
                std::wstring label=data->file.available()?L"Save a copy to open this attachment.":L"This file is missing from the selected backup.";
                InflateRect(&canvas,-12,0);
                textLine(paint,canvas,label,font,skin::muted,DT_CENTER|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
            }
            RECT metadata{18,r.bottom-49,r.right-138,r.bottom-10};
            textLine(paint,metadata,data->file.mime,smallFont,skin::muted,DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
        }
        EndPaint(hwnd,&ps);return 0;
    }
    case WM_DRAWITEM:{
        auto d=reinterpret_cast<DRAWITEMSTRUCT*>(lp);auto rect=d->rcItem;
        auto bg=CreateSolidBrush(skin::bg);FillRect(d->hDC,&rect,bg);DeleteObject(bg);
        auto fill=(d->itemState&ODS_DISABLED)?skin::field:(phonePointer::hot(d->hwndItem)?RGB(231,138,105):skin::accent);
        rounded(d->hDC,0,0,rect.right,rect.bottom,8,fill);
        textLine(d->hDC,rect,L"Save a copy",font,(d->itemState&ODS_DISABLED)?skin::muted:skin::bg,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
        if(d->itemState&ODS_FOCUS){InflateRect(&rect,-3,-3);DrawFocusRect(d->hDC,&rect);}
        return TRUE;
    }
    case WM_COMMAND:
        if(LOWORD(wp)==1&&data){
            try{save(data->file);}
            catch(std::exception const& e){status(winrt::to_hstring(e.what()).c_str());}
            catch(winrt::hresult_error const&){status(L"Windows could not open the Save dialog.");}
        }
        return 0;
    case WM_KEYDOWN:if(wp==VK_ESCAPE){DestroyWindow(hwnd);return 0;}break;
    case WM_NCDESTROY:
        if(viewer==hwnd)viewer=nullptr;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);if(data&&data->owned)delete data;break;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
inline void open(File file){
    auto instance=GetModuleHandleW(nullptr);WNDCLASSW wc{};
    wc.lpfnWndProc=viewProc;wc.hInstance=instance;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpszClassName=L"BlueDial.AttachmentPreview";
    if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS){status(L"Windows could not create the attachment preview.");return;}
    auto data=std::make_unique<View>();data->file=std::move(file);if(data->file.available())data->image=decodeImage(data->file);
    if(viewer&&IsWindow(viewer)){
        auto old=reinterpret_cast<View*>(GetWindowLongPtrW(viewer,GWLP_USERDATA));
        data->saveButton=old->saveButton;data->owned=true;auto button=data->saveButton;
        SetWindowLongPtrW(viewer,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(data.release()));delete old;
        auto current=reinterpret_cast<View*>(GetWindowLongPtrW(viewer,GWLP_USERDATA));
        EnableWindow(button,current->file.available());InvalidateRect(viewer,nullptr,TRUE);
        ShowWindow(viewer,SW_RESTORE);SetForegroundWindow(viewer);return;
    }
    RECT parent{};GetWindowRect(window,&parent);MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor);auto bounds=monitor.rcWork;
    LONG width=std::min<LONG>(740,bounds.right-bounds.left),height=std::min<LONG>(590,bounds.bottom-bounds.top);
    LONG x=std::clamp<LONG>((parent.left+parent.right-width)/2,bounds.left,bounds.right-width);
    LONG y=std::clamp<LONG>((parent.top+parent.bottom-height)/2,bounds.top,bounds.bottom-height);
    // A failed CreateWindow can still deliver WM_NCDESTROY. Transfer ownership only on success.
    viewer=CreateWindowExW(0,wc.lpszClassName,L"Attachment preview \u2013 Phone",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,x,y,width,height,window,nullptr,instance,data.get());
    if(!viewer){status(L"Windows could not display the attachment preview.");return;}
    data->owned=true;data.release();ShowWindow(viewer,SW_SHOW);SetForegroundWindow(viewer);
}
inline size_t choose(std::vector<std::wstring> const& labels){
    if(labels.size()==1)return 0;if(labels.empty())return SIZE_MAX;
    auto menu=CreatePopupMenu();if(!menu)return SIZE_MAX;
    for(size_t i=0;i<labels.size();++i){
        std::wstring label;
        for(auto c:labels[i]){if(c=='&')label+=L'&';label+=c;}
        AppendMenuW(menu,MF_STRING,1+i,label.c_str());
    }
    POINT point{};GetCursorPos(&point);RECT owner{};GetWindowRect(window,&owner);
    if(!PtInRect(&owner,point)){point.x=(owner.left+owner.right)/2;point.y=(owner.top+owner.bottom)/2;}
    auto selected=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,point.x,point.y,0,window,nullptr);
    DestroyMenu(menu);
    return selected>0?static_cast<size_t>(selected-1):SIZE_MAX;
}
inline bool openCached(std::wstring const& id){
    if(auto found=library::importedFiles.find(id);found!=library::importedFiles.end()&&!found->second.empty()){
        auto files=found->second;std::vector<std::wstring> names;
        for(auto const& file:files)names.push_back(blueMessages::safeAttachmentName(file.name));
        auto index=choose(names);if(index<files.size()){auto& file=files[index];open({names[index],file.mime,file.source,{}});}
        return true;
    }
    if(auto found=library::sessionFiles.find(id);found!=library::sessionFiles.end()&&!found->second.empty()){
        std::vector<std::wstring> names;
        for(auto const& file:found->second)names.push_back(blueMessages::safeAttachmentName(file.name));
        auto epoch=library::profileEpoch;auto index=choose(names);
        // The popup can dispatch incoming reconnects and message updates.
        found=library::sessionFiles.find(id);
        if(epoch==library::profileEpoch&&found!=library::sessionFiles.end()&&index<found->second.size()){
            auto& file=found->second[index];
            open({blueMessages::safeAttachmentName(file.name),file.mime,{},std::make_shared<blueMessages::Bytes const>(file.data)});
        }
        return true;
    }
    return false;
}
}
inline void showMessageFiles(std::wstring const& id) {
    if(receivedFiles::openCached(id))return;
    if(textBusy){status(L"Another Bluetooth transfer is in progress. Select the attachment again when it finishes.");return;}
    if(!texts::online()||!texts::listedHandles.count(id)){status(L"Connect the iPhone that shared this message to download its attachments.");return;}
    if(!texts::history.messages.count(id))return;
    auto phone=connectedName;auto generation=texts::generation;
    status(L"Retrieving attachments from your iPhone\u2026");
    textWork([phone,id,generation]{
        auto files=messageClient(phone).readAttachments(id);
        ui([id,generation,files=std::move(files)]()mutable{
            if(generation!=texts::generation||!texts::history.messages.count(id))return;
            if(files.empty()){status(L"The iPhone returned the message without attachment data. A local backup may contain the file.");return;}
            library::sessionFiles[id]=std::move(files);status(L"Attachment download complete.");receivedFiles::openCached(id);
        });
    });
}
