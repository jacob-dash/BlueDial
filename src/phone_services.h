#pragma once

namespace blueMessages {
inline BTH_ADDR pairedAddress(std::wstring const& phoneName) {
    BLUETOOTH_DEVICE_SEARCH_PARAMS search{};
    search.dwSize=sizeof(search); search.fReturnAuthenticated=TRUE; search.fReturnConnected=TRUE;
    BLUETOOTH_DEVICE_INFO info{}; info.dwSize=sizeof(info);
    auto found=BluetoothFindFirstDevice(&search,&info);
    BTH_ADDR address=0; bool ambiguous=false;
    if (found) {
        do {
            if (phoneName!=info.szName || !info.fAuthenticated) continue;
            if (address && address!=info.Address.ullLong) ambiguous=true;
            address=info.Address.ullLong;
        } while (BluetoothFindNextDevice(found,&info));
        BluetoothFindDeviceClose(found);
    }
    if (ambiguous) throw std::runtime_error("Two paired phones share this Bluetooth name. Give the selected phone a unique name and reconnect.");
    if (!address) throw std::runtime_error("The selected phone was not found in paired Bluetooth devices.");
    return address;
}
struct ServiceRecord {
    ULONG channel=0;
    unsigned messageTypes=0, features=0;
    bool mmsUpload() const { return (messageTypes&8)!=0 && (features&8)!=0; }
};
inline std::vector<ServiceRecord> serviceRecords(BTH_ADDR phone, unsigned service) {
    std::vector<ServiceRecord> records;
    SOCKADDR_BTH address{}; address.addressFamily=AF_BTH; address.btAddr=phone;
    wchar_t context[80]{}; DWORD chars=80;
    if (WSAAddressToStringW(reinterpret_cast<sockaddr*>(&address),sizeof(address),nullptr,context,&chars)) return records;
    GUID id{service,0,0x1000,{0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
    WSAQUERYSETW query{}; query.dwSize=sizeof(query); query.dwNameSpace=NS_BTH; query.lpszContext=context; query.lpServiceClassId=&id;
    HANDLE lookup=nullptr; const DWORD fields=LUP_RETURN_BLOB|LUP_RETURN_ADDR;
    if (WSALookupServiceBeginW(&query,fields|LUP_FLUSHCACHE,&lookup)!=0) return records;
    std::vector<BYTE> buffer(8192);
    for (;;) {
        DWORD length=static_cast<DWORD>(buffer.size());
        auto result=reinterpret_cast<WSAQUERYSETW*>(buffer.data());
        ZeroMemory(result,sizeof(*result)); result->dwSize=sizeof(*result);
        if (WSALookupServiceNextW(lookup,fields,&length,result)!=0) {
            if (WSAGetLastError()==WSAEFAULT && length>buffer.size() && length<=1024*1024) { buffer.resize(length); continue; }
            break;
        }
        ServiceRecord record;
        for (unsigned i=0;i<result->dwNumberOfCsAddrs;++i) {
            auto const& info=result->lpcsaBuffer[i];
            for (auto a:{info.RemoteAddr,info.LocalAddr}) {
                if (a.lpSockaddr && a.iSockaddrLength>=int(sizeof(SOCKADDR_BTH)) && a.lpSockaddr->sa_family==AF_BTH) {
                    auto socketAddress=reinterpret_cast<SOCKADDR_BTH*>(a.lpSockaddr);
                    if (socketAddress->port>=1 && socketAddress->port<=30 && socketAddress->btAddr==phone)
                        record.channel=socketAddress->port;
                }
            }
        }
        if (result->lpBlob && result->lpBlob->pBlobData) {
            auto& blob=*result->lpBlob;
            SDP_ELEMENT_DATA value{};
            if (BluetoothSdpGetAttributeValue(blob.pBlobData,blob.cbSize,0x0316,&value)==ERROR_SUCCESS && value.specificType==SDP_ST_UINT8)
                record.messageTypes=value.data.uint8;
            if (BluetoothSdpGetAttributeValue(blob.pBlobData,blob.cbSize,0x0317,&value)==ERROR_SUCCESS && value.specificType==SDP_ST_UINT32)
                record.features=value.data.uint32;
        }
        records.push_back(record);
    }
    WSALookupServiceEnd(lookup);
    return records;
}
}
