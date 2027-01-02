// (longshot) The GPU half of actor motion (d3d_actor_motion.h; docs/d3d12.md section 9), a part of d3d_draw.cpp, whose helpers it draws
// with: each skinned draw that has a pose of the frame before, drawn again into the upscaler's motion image

namespace {
struct ActorStage {
    Program p;
    bool tried = false, ok = false;
    bool ready(const char* what, const uint32_t* spv, size_t words, int nvn_stage) {
        if (tried) return ok;
        tried = true;
        std::string why;
        ok = builtin_program(spv, words, p, why, nvn_stage);
        if (!ok) logf("d3d12: actor motion's %s stage does not translate: %s; the upscaler has the camera's motion alone", what, why.c_str());
        return ok;
    }
} actor_vertex, actor_fragment;

/// The five inputs of actor_motion.vert, each in a slot of its own: the stream from where the input starts, 4-aligned down, and what is
/// left of its offset. So a pipeline is a vertex format's, not a model's
struct ActorInputs {
    uint32_t at[5];
    DXGI_FORMAT format[5];
    uint64_t key = 0;
    explicit ActorInputs(const actor_motion::Layout& k) {
        at[0] = k.pos;
        format[0] = k.formats & dlss_actor::kHalfPosition ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R32G32B32_FLOAT;
        for (int i = 0; i < 2; i++) {
            const int set = i < k.sets ? i : 0;   // (a set there is none of: the first's, which the shader leaves alone)
            const uint32_t n = actor_motion::influences(k.formats, set);
            const bool byte = k.formats & dlss_actor::kByteJoints << set;
            at[1 + 2 * i] = k.weights[set], at[2 + 2 * i] = k.joints[set];
            format[1 + 2 * i] = n == 1 ? DXGI_FORMAT_R8_UNORM : n == 2 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
            format[2 + 2 * i] = n == 1   ? byte ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT
                                : n == 2 ? DXGI_FORMAT_R8G8_UINT
                                         : byte ? DXGI_FORMAT_R8G8B8A8_UINT : DXGI_FORMAT_R16G16B16A16_UINT;
        }
        for (int i = 0; i < 5; i++) key = key << 10 | (uint64_t)format[i] << 2 | (at[i] & 3);
    }
};

/// The pipeline of a vertex format, or null: the driver did not make it, or this frame has made its share (few_left: each is waited for)
ID3D12PipelineState* actor_pipeline(const ActorInputs& in, int* few_left) {
    static std::unordered_map<uint64_t, Ref<ID3D12PipelineState>>& made = *new std::unordered_map<uint64_t, Ref<ID3D12PipelineState>>;
    if (const auto it = made.find(in.key); it != made.end()) return it->second.get();
    const Stage &v = actor_vertex.p.stages[0], &f = actor_fragment.p.stages[0];
    // (none left for the driver's compiler: it writes null and closes the app. Asked again the next frame, not waited for)
    if (--*few_left < 0 || !memory_there(pipeline_bytes(v.dxil.size() + f.dxil.size()), 0)) return nullptr;
    Ref<ID3D12PipelineState>& pso = made[in.key];
    D3D12_INPUT_ELEMENT_DESC e[5]{};
    for (UINT i = 0; i < 5; i++)
        e[i].SemanticName = "TEXCOORD", e[i].SemanticIndex = i, e[i].Format = in.format[i], e[i].InputSlot = i, e[i].AlignedByteOffset = in.at[i] & 3;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_graphics.get();
    d.VS = {v.dxil.data(), v.dxil.size()}, d.PS = {f.dxil.data(), f.dxil.size()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = ~0u;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID, d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.InputLayout = {e, 5};
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1, d.RTVFormats[0] = DXGI_FORMAT_R16G16_FLOAT;
    d.SampleDesc.Count = 1;
    const Waiting in_it("actor motion's pipeline");
    if (!device_ok(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(pso.put())), "CreateGraphicsPipelineState (actor motion)")) debug_messages();
    return pso.get();
}
}  // namespace

// doc: docs/d3d12.md#9-upscaling
int actor_motion_draw(ID3D12Resource* motion, Target* depth, uint32_t w, uint32_t h, const std::vector<ActorDraw>& draws) {
    if (draws.empty() || !setup() || !actor_vertex.ready("vertex", ACTOR_MOTION_VERT_SPV, sizeof ACTOR_MOTION_VERT_SPV / 4, 0) ||
        !actor_fragment.ready("fragment", ACTOR_MOTION_FRAG_SPV, sizeof ACTOR_MOTION_FRAG_SPV / 4, 4))
        return 0;
    static D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    if (!rtv.ptr && !rtv_heap.alloc(&rtv)) return 0;
    view_rtv(motion, nullptr, rtv);   // (read as it is bound: made over the last frame's)
    D3D12_SAMPLER_DESC point{};
    point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    point.AddressU = point.AddressV = point.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point.MaxAnisotropy = 1, point.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER, point.MaxLOD = D3D12_FLOAT32_MAX;
    static State& s = *new State;   // (what the geometry's helpers read of a draw's: its one stream)
    s.nvattr = 1;
    const CrumbFor crumb("actor motion", 0);
    uint64_t set_at = ~0ull;        // (the list its targets are bound on)
    int drawn = 0, few_left = 2;
    for (const ActorDraw& x : draws) {
        const actor_motion::Model& m = *x.model;
        const ActorInputs in(m.layout);
        ID3D12PipelineState* const pso = actor_pipeline(in, &few_left);
        if (!pso) continue;
        nvn_va_st reach{};   // (how far into a vertex it reads: upload_vertices)
        reach.offset = *std::max_element(in.at, in.at + 5);
        std::memcpy(&s.vattr[0], &reach, sizeof reach);
        s.vbuf[0].address = m.vbuf, s.vbuf[0].size = m.vsize;
        s.vstream[0].stride = m.stride, s.vstream[0].divisor = 0;
        s.restart = m.restart != ~0u, s.restart_index = m.restart;
        DrawArgs a;
        a.prim = NVN_DRAW_PRIMITIVE_TRIANGLES, a.indexed = true, a.itype = m.itype, a.count = m.count, a.base_vertex = m.base_vertex, a.ibuf = m.ibuf;
        D3D12_INDEX_BUFFER_VIEW ibv{};
        D3D12_VERTEX_BUFFER_VIEW vbv[16]{};
        GeometryPools pools;
        const bool in_place = geometry_in_place(s, a, 1, m.restart, &ibv, vbv, &pools);
        int64_t first_vertex = 0, last_vertex = 0;
        const uint8_t* scanned = nullptr;
        thread_local std::vector<uint32_t> indices;
        if (!in_place) {
            uint32_t largest = 0, least = 0;
            if (!scan_indices(s, a, &scanned, &largest, &least) && !read_indices(s, a, indices, &largest, &least)) continue;
            last_vertex = (int64_t)m.base_vertex + largest;
            first_vertex = std::clamp<int64_t>((int64_t)m.base_vertex + least, 0, std::max<int64_t>(last_vertex, 0));
        }
        Tables t[2];
        const bool taken = take_all([&] {
            if (in_place) {
                ID3D12GraphicsCommandList* const l = cmd();
                if (!l) return false;
                for (int i = 0; i < pools.n; i++) buffer_use(l, pools.r[i], kGeometryRead);
            } else if (!(scanned ? upload_scanned(scanned, m.itype == 2 ? 4 : 2, (uint64_t)a.count, m.restart, &ibv)
                                 : upload_indices(indices, m.itype == 2, m.restart, &ibv)) ||
                       !upload_vertices(s, 1, a, first_vertex, last_vertex, vbv)) {
                return false;
            }
            t[0] = t[1] = Tables{};
            const uint32_t used = (uint32_t)(x.constants.size() * 4), bytes = (used + 255) & ~255u;
            D3D12_GPU_VIRTUAL_ADDRESS va = 0;
            uint8_t* const p = upload_take(bytes, 256, &va);
            if (!p) return false;
            std::memcpy(p, x.constants.data(), used);
            t[0].first = views.alloc(2, 1);
            if (t[0].first == kNone) return false;
            t[0].n[kCbv] = 1, t[1].first = t[0].first + 1, t[1].n[kSrv] = t[1].n[kSampler] = 1;
            cbv_at(va, bytes, view_at(t[0].first));
            if (!depth_srv(depth, view_at(t[1].first))) return false;
            t[1].samplers = sampler_table(&point, 1);
            return true;
        }, 1);   // (1: never on a list after a copy, as the game's draws: copy_split)
        if (!taken || !vbv[0].BufferLocation || (in_place && !pools.still_read())) continue;
        ID3D12GraphicsCommandList* const l = cmd();
        if (!l) break;
        set_heaps(l);
        if (graphics_root_at != flushes) {
            graphics_root_use(l);
            graphics_root_at = flushes;
        }
        if (set_at != flushes) {   // (a take may have sent the list on)
            set_at = flushes;
            l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            const D3D12_VIEWPORT v{0, 0, (float)w, (float)h, 0, 1};
            const D3D12_RECT r{0, 0, (LONG)w, (LONG)h};
            l->RSSetViewports(1, &v);
            l->RSSetScissorRects(1, &r);
            bound_targets.list = ~0ull;   // (the next draw of the game's binds its own again)
        }
        set_pso(l, pso);
        set_topology(l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        uint32_t push[kPushWords]{}, runtime[kRuntimeWords]{};
        static_assert(sizeof x.push <= sizeof push);
        std::memcpy(push, &x.push, sizeof x.push);
        l->SetGraphicsRoot32BitConstants(0, kPushWords, push, 0);
        l->SetGraphicsRoot32BitConstants(1, kRuntimeWords, runtime, 0);
        for (size_t k = 0; k < 2; k++) set_stage_tables(l, false, k, t[k]);
        D3D12_VERTEX_BUFFER_VIEW slots[5];
        for (int i = 0; i < 5; i++) {
            const uint32_t skip = std::min(in.at[i] & ~3u, vbv[0].SizeInBytes);
            slots[i] = {vbv[0].BufferLocation + skip, vbv[0].SizeInBytes - skip, vbv[0].StrideInBytes};
        }
        l->IASetVertexBuffers(0, 5, slots);
        l->IASetIndexBuffer(&ibv);
        l->DrawIndexedInstanced((UINT)a.count, 1, 0, (INT)(m.base_vertex - first_vertex), 0);
        drawn++;
    }
    pass_step("actor motion");
    return drawn;
}
