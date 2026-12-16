// On a single Hyper-V graphics partition use the actual DXCore
// adapter ID. Return zero if the mapping is ambiguous or unavailable.
#define INITGUID
#include <wsl/winadapter.h>
#include <directx/dxcore.h>
#include <dlfcn.h>
#include <cstdint>
extern "C" int dxg_physical_ids(uint32_t *out) {
    auto h=dlopen("libdxcore.so", RTLD_LOCAL|RTLD_NOW);
    if (!h) return 0;
    typedef HRESULT (WINAPI *Factory)(REFIID,void**);
    auto create=(Factory)dlsym(h,"DXCoreCreateAdapterFactory");
    IDXCoreAdapterFactory *f=nullptr;
    IDXCoreAdapterList *list=nullptr;
    IDXCoreAdapter *a=nullptr;
    DXCoreHardwareID hw{};
    bool physical=false;
    bool ok=create && SUCCEEDED(create(IID_IDXCoreAdapterFactory,(void**)&f)) &&
        SUCCEEDED(f->CreateAdapterList(1,&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS,IID_IDXCoreAdapterList,(void**)&list)) &&
        list->GetAdapterCount()==1 &&
        SUCCEEDED(list->GetAdapter(0,IID_IDXCoreAdapter,(void**)&a)) && a->IsValid() &&
        SUCCEEDED(a->GetProperty(DXCoreAdapterProperty::IsHardware,&physical)) && physical &&
        SUCCEEDED(a->GetProperty(DXCoreAdapterProperty::HardwareID,&hw)) &&
        hw.vendorID>0 && hw.vendorID<0xffff && hw.deviceID>0 && hw.deviceID<0xffff &&
        !list->IsStale();
    if(ok){
       out[0]=hw.vendorID;out[1]=hw.deviceID;out[2]=hw.subSysID;out[3]=hw.revision;
    }
    if(a)a->Release();
    if(list)list->Release();
    if(f)f->Release();
    dlclose(h);
    return ok;
}

