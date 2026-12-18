#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "spirv_to_dxil.h"
using Microsoft::WRL::ComPtr;
static HMODULE mesa;
using Convert = bool (*)(const uint32_t*, size_t, struct dxil_spirv_specialization*, unsigned, dxil_spirv_shader_stage, const char*, enum dxil_validator_version, const struct dxil_spirv_debug_options*, const struct dxil_spirv_runtime_conf*, const struct dxil_spirv_logger*, struct dxil_spirv_object*);
using FreeObject = void (*)(struct dxil_spirv_object*);
static Convert convert_fn; static FreeObject free_fn;
static void fail(const char* w, HRESULT hr){ std::printf("%s failed: 0x%08lx\n", w, (unsigned long)hr); std::exit(1); }
static std::vector<uint8_t> make_dxil(const char* path){
    std::ifstream f(path, std::ios::binary); if(!f){std::printf("no %s\n",path);std::exit(1);} f.seekg(0,std::ios::end); size_t n=(size_t)f.tellg(); f.seekg(0);
    std::vector<uint32_t> words(n/4); f.read((char*)words.data(),(std::streamsize)words.size()*4);
    dxil_spirv_runtime_conf conf{}; conf.runtime_data_cbv={30,0}; conf.push_constant_cbv={30,0}; conf.workgroup_id_mode=DXIL_SPIRV_SYSVAL_TYPE_NATIVE; conf.shader_model_max=SHADER_MODEL_6_6;
    std::string log; dxil_spirv_logger logger{&log, [](void* p,const char* s){*(std::string*)p+=s;}};
    dxil_spirv_debug_options dbg{}; dxil_spirv_object obj{};
    if(!convert_fn(words.data(), words.size(), nullptr, 0, DXIL_SPIRV_SHADER_COMPUTE, "main", NO_DXIL_VALIDATION, &dbg, &conf, &logger, &obj)){ std::printf("convert failed: %s\n",log.c_str()); std::exit(1);} 
    std::vector<uint8_t> out((uint8_t*)obj.binary.buffer,(uint8_t*)obj.binary.buffer+obj.binary.size); free_fn(&obj); if(out.size()>=20) std::memset(out.data()+4,1,16); return out;
}
int main(int argc, char** argv){
    bool warp = false;
    bool subgroup = false;
    bool multi = false;
    bool active_test = false;
    bool raster = false;
    UINT groups = 1;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warp")) warp = true;
        if (!std::strcmp(argv[i], "--subgroup")) subgroup = true;
        if (!std::strcmp(argv[i], "--multi")) multi = true;
        if (!std::strcmp(argv[i], "--active")) active_test = true;
        if (!std::strcmp(argv[i], "--raster")) raster = true;
        if (!std::strncmp(argv[i], "--groups=", 9)) groups = (UINT)std::max(1, atoi(argv[i] + 9));
    }
    mesa=LoadLibraryA("spirv_to_dxil.dll"); if(!mesa) fail("LoadLibrary",E_FAIL);
    convert_fn=(Convert)(void*)GetProcAddress(mesa,"spirv_to_dxil"); free_fn=(FreeObject)(void*)GetProcAddress(mesa,"spirv_to_dxil_free");
    std::vector<uint8_t> dxil=make_dxil("wrap.spv");
    ComPtr<IDXGIFactory4> factory; if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) fail("factory",E_FAIL);
    ComPtr<IDXGIAdapter1> adapter;
    if (warp ? FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) : FAILED(factory->EnumAdapters1(0, &adapter)))
        fail("adapter", E_FAIL);
    ComPtr<ID3D12Device> device; if(FAILED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&device)))) fail("device",E_FAIL);
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{}; device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1);
    std::printf("device: wave %u..%u, warp %d\n", o1.WaveLaneCountMin, o1.WaveLaneCountMax, (int)warp);
    D3D12_DESCRIPTOR_RANGE1 range{}; range.RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV; range.NumDescriptors=2; range.BaseShaderRegister=0; range.RegisterSpace=3; range.Flags=D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE|D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    D3D12_ROOT_PARAMETER1 runtime{}; runtime.ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; runtime.Constants.ShaderRegister=0; runtime.Constants.RegisterSpace=30; runtime.Constants.Num32BitValues=12; runtime.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 table{}; table.ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; table.DescriptorTable.NumDescriptorRanges=1; table.DescriptorTable.pDescriptorRanges=&range; table.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 params[]={runtime,table};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs{}; rs.Version=D3D_ROOT_SIGNATURE_VERSION_1_1; rs.Desc_1_1.NumParameters=2; rs.Desc_1_1.pParameters=params; rs.Desc_1_1.Flags=D3D12_ROOT_SIGNATURE_FLAG_NONE;
    ComPtr<ID3DBlob> rsb, rse; if(FAILED(D3D12SerializeVersionedRootSignature(&rs,&rsb,&rse))){ if(rse) std::printf("rs: %s\n",(const char*)rse->GetBufferPointer()); fail("serialize",E_FAIL);} ComPtr<ID3D12RootSignature> root; if(FAILED(device->CreateRootSignature(0,rsb->GetBufferPointer(),rsb->GetBufferSize(),IID_PPV_ARGS(&root)))) fail("root",E_FAIL);
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature=root.Get(); pd.CS={dxil.data(),dxil.size()}; ComPtr<ID3D12PipelineState> pso; if(FAILED(device->CreateComputePipelineState(&pd,IID_PPV_ARGS(&pso)))) fail("pso",E_FAIL);
    D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type=D3D12_COMMAND_LIST_TYPE_DIRECT; ComPtr<ID3D12CommandQueue> queue; if(FAILED(device->CreateCommandQueue(&qd,IID_PPV_ARGS(&queue)))) fail("queue",E_FAIL);
    ComPtr<ID3D12CommandAllocator> alloc; if(FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&alloc)))) fail("alloc",E_FAIL);
    ComPtr<ID3D12GraphicsCommandList> list; if(FAILED(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,alloc.Get(),pso.Get(),IID_PPV_ARGS(&list)))) fail("list",E_FAIL);
    D3D12_HEAP_PROPERTIES hp{}; hp.Type=D3D12_HEAP_TYPE_DEFAULT;
    auto make_buf=[&](UINT64 bytes,D3D12_RESOURCE_STATES state,D3D12_RESOURCE_FLAGS flags){ D3D12_RESOURCE_DESC d{}; d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; d.Width=bytes; d.Height=1; d.DepthOrArraySize=1; d.MipLevels=1; d.SampleDesc.Count=1; d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags=flags; ComPtr<ID3D12Resource> r; if(FAILED(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,state,nullptr,IID_PPV_ARGS(&r)))) fail("buffer",E_FAIL); return r; };
    UINT64 record_bytes=(UINT64)groups*32*18*16, output_bytes=(UINT64)groups*32*16; ComPtr<ID3D12Resource> records=make_buf(record_bytes,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), outputs=make_buf(output_bytes,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    hp.Type=D3D12_HEAP_TYPE_UPLOAD; D3D12_RESOURCE_DESC ud{}; ud.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; ud.Width=record_bytes; ud.Height=1; ud.DepthOrArraySize=1; ud.MipLevels=1; ud.SampleDesc.Count=1; ud.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR; ComPtr<ID3D12Resource> upload; if(FAILED(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&ud,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&upload)))) fail("upload",E_FAIL);
    float* up=nullptr; if(FAILED(upload->Map(0,nullptr,(void**)&up))) fail("map up",E_FAIL);
    std::memset(up,0,(size_t)record_bytes);
    for(UINT i=0;i<32*groups;i++){
        const UINT lane = i & 31u;
        up[i*72+68]=1.0f;   // (slot 17: the lane is active)
        if (subgroup || active_test) {
            up[i*72+0]=active_test ? 1.0f : ((lane&1u)?1.0f:-1.0f); up[i*72+1]=(float)lane; up[i*72+2]=(float)lane; up[i*72+3]=1.0f;
            if (active_test) up[i*72+68]=(lane&1u)?1.0f:0.0f;
        } else if (multi) {
            up[i*72+0]=(float)i; up[i*72+1]=10.0f+(float)i; up[i*72+2]=20.0f+(float)i; up[i*72+3]=1.0f;
            up[i*72+8]=30.0f+(float)i; up[i*72+9]=40.0f+(float)i; up[i*72+10]=50.0f+(float)i; up[i*72+11]=1.0f;
            up[i*72+64]=100.0f+(float)i; up[i*72+65]=200.0f+(float)i; up[i*72+66]=0.0f; up[i*72+67]=1.0f;
        } else {
            up[i*72+0]=(float)i; up[i*72+1]=(float)i+0.5f; up[i*72+2]=-(float)i; up[i*72+3]=1.0f;
        }
    }
    upload->Unmap(0,nullptr);
    const UINT64 readback_bytes = raster ? record_bytes : output_bytes;
    hp.Type=D3D12_HEAP_TYPE_READBACK; D3D12_RESOURCE_DESC rd{}; rd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width=readback_bytes; rd.Height=1; rd.DepthOrArraySize=1; rd.MipLevels=1; rd.SampleDesc.Count=1; rd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR; ComPtr<ID3D12Resource> readback; if(FAILED(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&rd,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)))) fail("readback",E_FAIL);
    D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors=2; hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE; ComPtr<ID3D12DescriptorHeap> heap; if(FAILED(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)))) fail("heap",E_FAIL);
    UINT step=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV); D3D12_CPU_DESCRIPTOR_HANDLE cpu=heap->GetCPUDescriptorHandleForHeapStart();
    for(UINT i=0;i<2;i++){ D3D12_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format=DXGI_FORMAT_R32_TYPELESS; u.ViewDimension=D3D12_UAV_DIMENSION_BUFFER; u.Buffer.Flags=D3D12_BUFFER_UAV_FLAG_RAW; u.Buffer.NumElements=(UINT)((i==0?record_bytes:output_bytes)/4); device->CreateUnorderedAccessView(i==0?records.Get():outputs.Get(),nullptr,&u,cpu); cpu.ptr+=step; }
    list->CopyBufferRegion(records.Get(),0,upload.Get(),0,record_bytes);
    D3D12_RESOURCE_BARRIER b{}; b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource=records.Get(); b.Transition.StateBefore=D3D12_RESOURCE_STATE_COPY_DEST; b.Transition.StateAfter=D3D12_RESOURCE_STATE_UNORDERED_ACCESS; b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; list->ResourceBarrier(1,&b);
    list->SetComputeRootSignature(root.Get()); list->SetDescriptorHeaps(1,heap.GetAddressOf()); dxil_spirv_compute_runtime_data rt{}; rt.group_count_x=groups; rt.group_count_y=1; rt.group_count_z=1; uint32_t rw[12]{}; if (!raster) std::memcpy(rw,&rt,sizeof rt); list->SetComputeRoot32BitConstants(0,12,rw,0); list->SetComputeRootDescriptorTable(1,heap->GetGPUDescriptorHandleForHeapStart()); list->SetPipelineState(pso.Get()); list->Dispatch(groups,1,1);
    D3D12_RESOURCE_BARRIER uav{}; uav.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV; uav.UAV.pResource=raster ? records.Get() : outputs.Get(); list->ResourceBarrier(1,&uav);
    D3D12_RESOURCE_BARRIER t{}; t.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; t.Transition.pResource=raster ? records.Get() : outputs.Get(); t.Transition.StateBefore=D3D12_RESOURCE_STATE_UNORDERED_ACCESS; t.Transition.StateAfter=D3D12_RESOURCE_STATE_COPY_SOURCE; t.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; list->ResourceBarrier(1,&t);
    list->CopyBufferRegion(readback.Get(),0,raster ? records.Get() : outputs.Get(),0,readback_bytes); list->Close();
    ComPtr<ID3D12Fence> fence; if(FAILED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)))) fail("fence",E_FAIL); HANDLE ev=CreateEventA(nullptr,FALSE,FALSE,nullptr); ID3D12CommandList* ls[]={list.Get()}; queue->ExecuteCommandLists(1,ls); queue->Signal(fence.Get(),1); fence->SetEventOnCompletion(1,ev); WaitForSingleObject(ev,5000); CloseHandle(ev);
    HRESULT rem=device->GetDeviceRemovedReason(); if(FAILED(rem)){ std::printf("device removed %08lx\n",(unsigned long)rem); return 1; }
    float* got=nullptr; if(FAILED(readback->Map(0,nullptr,(void**)&got))) fail("map",E_FAIL); int bad=0;
    if (raster) {
        auto edge=[](float px,float py,float qx,float qy,float rx,float ry){ return (qx-px)*(ry-py)-(qy-py)*(rx-px); };
        for (UINT i=0;i<32;i++) {
            const UINT q=i>>2, qx=q&3u, qy=q>>2, px=qx*2u+(i&1u), py=qy*2u+((i>>1)&1u);
            const float x=float(px)+0.5f, y=float(py)+0.5f;
            const float w0=edge(8,0,0,4,x,y), w1=edge(0,4,0,0,x,y), w2=edge(0,0,8,0,x,y);
            const float area=edge(0,0,8,0,0,4);
            const bool inside=w0>=0.0f && w1>=0.0f && w2>=0.0f;
            const float want[18][4] = {
                {w0/area,w1/area,w2/area,1}, {0,0,0,0}, {x/8.0f,y/4.0f,0,1}, {0.5f,0.25f,0,1},
                {0.25f,0.5f,0,1}, {0.75f,0.75f,0,1},
                {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0},
                {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0}, {x,y,0.5f,1}, {inside?1.0f:0.0f,0,0,0}};
            for (UINT s=0;s<18;s++) for (int c=0;c<4;c++) {
                const float g=got[i*72+s*4+c], w=want[s][c];
                if (std::fabs(g-w)>1e-5f) { if(bad++<8) std::printf("lane %u slot %u c%d got %f want %f\n",i,s,c,g,w); }
            }
        }
    } else for(UINT i=0;i<32*groups;i++) for(int c=0;c<4;c++){
        const UINT lane = i & 31u;
        float w;
        if (subgroup || active_test) {
            if (c == 0) w = (float)0xAAAAAAAAu;
            else if (c == 1) w = 2.0f;
            else if (c == 2) w = (float)lane;
            else w = 1.0f;
        } else if (multi) {
            if (c == 0) w = 100.0f + (float)i;
            else if (c == 1) w = 200.0f + (float)i;
            else if (c == 2) w = 10.0f + (float)i;
            else w = 50.0f + (float)i;
        } else {
            if (c == 0) w = (float)i;
            else if (c == 1) w = (float)i + 0.5f;
            else if (c == 2) w = -(float)i;
            else w = 1.0f;
        }
        if(std::fabs(got[i*4+c]-w)>1e-5f){ if(bad++<8) std::printf("mismatch %u c%d got %f want %f\n",i,c,got[i*4+c],w); }
    }
    readback->Unmap(0,nullptr); std::printf("%s: %d differences\n",bad?"FAIL":"OK",bad); return bad?1:0;
}
