#include <cstdio>
#include <ctime>
#include <cstdint>
#include <unistd.h>
#include <new>
#define INITGUID
#include <wsl/wrladapter.h>
#include <directx/d3d12.h>
#include <dxguids/dxguids.h>
using Microsoft::WRL::ComPtr;

extern "C" void *retain_texture(void *ptr)
{
   static_cast<ID3D12Resource *>(ptr)->AddRef();
   return ptr;
}
extern "C" void release_texture(void *ptr)
{
   static_cast<ID3D12Resource *>(ptr)->Release();
}

extern "C" void *take_fence(void *ptr){
 ((ID3D12Fence *)ptr)->AddRef();return ptr;
}
extern "C" void drop_fence(void *ptr){((ID3D12Fence *)ptr)->Release();}
static int64_t micros(){
 timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return int64_t(t.tv_sec)*1000000+t.tv_nsec/1000;
}

extern "C" int finish_read(void *ptr,uint64_t serial){
 auto *f=(ID3D12Fence*)ptr;
 auto start=micros();
 for(;;){
  uint64_t n=f->GetCompletedValue();
  int64_t us=micros()-start;
  if(n==UINT64_MAX||us>1800000)return -1;
  if(n>=serial)return int(us);
  if(us>20)usleep(50);
 }
}


// Local transport for a private DRM layout. The token is a real PRIME GEM
// object. Pixels live in the shared Direct3D render target.
extern "C" int create_shared_rgba(void *device,unsigned w,unsigned h){
 auto dev=(ID3D12Device3*)device;
 D3D12_HEAP_PROPERTIES props={}; props.Type=D3D12_HEAP_TYPE_DEFAULT;
 props.CreationNodeMask=props.VisibleNodeMask=1;
 D3D12_RESOURCE_DESC d={};
 d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
 d.Width=w;d.Height=h;d.DepthOrArraySize=d.MipLevels=1;
 d.Format=DXGI_FORMAT_R8G8B8A8_TYPELESS;
 d.SampleDesc.Count=1;
 d.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET|D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
 ComPtr<ID3D12Resource> tex;
 HANDLE fd=nullptr;
 auto hr=dev->CreateCommittedResource(&props,D3D12_HEAP_FLAG_SHARED,&d,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&tex));
 if(SUCCEEDED(hr))hr=dev->CreateSharedHandle(tex.Get(),nullptr,GENERIC_ALL,nullptr,&fd);
 if(FAILED(hr)||!fd){fprintf(stderr,"DXRGB texture create failed %x\n",(unsigned)hr);return -1;}
 return (int)(intptr_t)fd;
}

