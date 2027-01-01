// XefgInputs.cpp - the motion vectors and the depth on their way from a game to XeSS-FG: XefgHook.cpp shows every tag of
// a game to XefgInputsTag, and XefgAnswers.cpp calls XefgInputsPresent right before each Present.
//
// IGDEXT_XEFG_FIX_MV=1: motion vectors as long as the screen or longer, infinite or NaN become 0. XeSS-FG fetches the
// pixels of a generated picture from where the vectors point; where a whole sky has such vectors it fetches them from the
// picture's edge, and the generated pictures get soft dark patches there (Intel's library alone, on any GPU). The game's
// texture is copied where the game tags it, and a compute pass on the game's queue (xefg_mv_cs.hlsl) makes XeSS-FG's from
// the copy right before the Present.
//
// IGDEXT_XEFG_DUMP=1, debug build only: every 2 s a few lines in C:\igdext_xefg.log about what the game has tagged (Look),
// and every 10 s at most both textures as files, C:\igdext_xefg_mv.dds and C:\igdext_xefg_depth.dds.
#include "XellHook.h"
#include <cmath>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
// xefg_swapchain.h: resource types, validity, initialization flags
enum { RES_DEPTH = 1, RES_MV = 2, ONLY_NOW = 1, FLAG_INVERTED_DEPTH = 1, FLAG_NDC_VELOCITY = 8 };
const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

const unsigned char kMvCs[] = {
#include "xefg_mv_cs.inc"
};

// A tag of the game's. One that is valid until the Present is used there: `held` keeps its texture until then.
struct Tag
{
    XefgResData d; ComPtr<ID3D12Resource> held;
    void Set(const XefgResData& t, const D3D12_RESOURCE_DESC& r)
    {
        d = t;
        if (!d.w || !d.h) { d.w = (uint32_t) r.Width; d.h = r.Height; }
        d.w = std::min(d.w, (uint32_t) r.Width - d.baseX); d.h = std::min(d.h, r.Height - d.baseY);
        held = d.validity == ONLY_NOW ? nullptr : d.res;
    }
};

void Barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Transition = { r, 0, from, to };
    if (from != to) l->ResourceBarrier(1, &b);
}

// The first subresource of a tagged texture (of a depth-stencil texture: the depth). Copies and barriers only: a game's
// command list keeps all it has set, and the texture is in the game's state again afterwards.
void CopyTagged(ID3D12GraphicsCommandList* l, const XefgResData& d, const D3D12_TEXTURE_COPY_LOCATION& dst)
{
    const auto state = (D3D12_RESOURCE_STATES) d.state;
    const auto copy = state & D3D12_RESOURCE_STATE_COPY_SOURCE ? state : D3D12_RESOURCE_STATE_COPY_SOURCE;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = d.res;   // Type 0: a subresource, the first
    Barrier(l, d.res, state, copy);
    l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(l, d.res, copy, state);
}

DXGI_FORMAT Typed(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    default: return f;
    }
}

// All that belongs to one device; used with g_lock held
struct Inputs
{
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;      // the game's
    uint32_t flags = 0;                    // XeSS-FG's initialization flags
    float scale[2] = {};                   // the motion vectors are pixels after it, or -1..1 with FLAG_NDC_VELOCITY

    // work of our own on the queue
    ComPtr<ID3D12Fence> fence; UINT64 val = 0;
    ComPtr<ID3D12GraphicsCommandList> list;
    struct { ComPtr<ID3D12CommandAllocator> a; UINT64 done = 0; } al[4]; int iAl = 0;

    bool Wait(UINT64 v)
    {
        if (fence->GetCompletedValue() >= v) return true;
        HANDLE e = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        const bool ok = e && SUCCEEDED(fence->SetEventOnCompletion(v, e)) && WaitForSingleObject(e, 2000) == WAIT_OBJECT_0;
        if (ok) CloseHandle(e);   // otherwise it may still be signalled
        return ok;
    }
    bool Open()
    {
        auto& x = al[iAl = (iAl + 1) % 4];
        if (!x.a && FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&x.a)))) return false;
        if (!Wait(x.done) || FAILED(x.a->Reset())) return false;
        return SUCCEEDED(list ? list->Reset(x.a.Get(), nullptr) : dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, x.a.Get(), nullptr, IID_PPV_ARGS(&list)));
    }
    UINT64 Submit()   // the fence's value behind it
    {
        ID3D12CommandList* const l[] = { list.Get() };
        if (SUCCEEDED(list->Close())) queue->ExecuteCommandLists(1, l);
        if (SUCCEEDED(queue->Signal(fence.Get(), val + 1))) ++val;
        return al[iAl].done = val;
    }

    // the screen's size in the units of the tagged motion vectors (infinite while their scale is not known)
    void Screen(const XefgResData& d, float* s) const
    {
        const bool ndc = (flags & FLAG_NDC_VELOCITY) != 0;
        s[0] = (ndc ? 2.f : (float) d.w) / fabsf(scale[0]);
        s[1] = (ndc ? 2.f : (float) d.h) / fabsf(scale[1]);
    }

    // ----- IGDEXT_XEFG_FIX_MV -----
    ComPtr<ID3D12RootSignature> rs; ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> heap; UINT step = 0;   // game and xefg of both frames
    // two frames in turn: the next one may be tagged before this one is presented
    struct Mv
    {
        ComPtr<ID3D12Resource> game, xefg;   // the copy of the game's motion vectors, XeSS-FG's
        Tag tag; uint32_t id = 0; bool due = false;
        UINT64 done = 0;
    } mv[2]; int iMv = 0;
    struct Old { ComPtr<ID3D12Resource> r; UINT64 at; }; std::vector<Old> old;   // of another size: the GPU may still read them
    bool mvOff = false;                      // cannot be done: XeSS-FG gets the game's

    bool MvMake(Mv& f, const D3D12_RESOURCE_DESC& g)
    {
        HRESULT hr = S_OK;
        if (!heap)
        {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
            const D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
            hr = dev->CreateRootSignature(0, kMvCs, sizeof(kMvCs), IID_PPV_ARGS(&rs));
            pd.pRootSignature = rs.Get();
            pd.CS = { kMvCs, sizeof(kMvCs) };
            if (SUCCEEDED(hr)) hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso));
            if (SUCCEEDED(hr)) hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
            step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        const DXGI_FORMAT fmt = Typed(g.Format);
        if (f.game)
        {
            const D3D12_RESOURCE_DESC h = f.game->GetDesc();
            if (h.Width == g.Width && h.Height == g.Height && h.Format == fmt) return true;
            if (!Wait(f.done)) return false;   // its descriptors are written below
            old.push_back({ f.game, val + 8 }); old.push_back({ f.xefg, val + 8 });
            f.game.Reset(); f.xefg.Reset();
        }
        const D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = g.Width; rd.Height = g.Height; rd.DepthOrArraySize = rd.MipLevels = 1; rd.SampleDesc.Count = 1;
        rd.Format = fmt;
        if (SUCCEEDED(hr)) hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, kRead, nullptr, IID_PPV_ARGS(&f.game));
        rd.Format = DXGI_FORMAT_R16G16_FLOAT; rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (SUCCEEDED(hr)) hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, kRead, nullptr, IID_PPV_ARGS(&f.xefg));
        mvOff = FAILED(hr);
        FLog("IGDEXT_XEFG_FIX_MV: motion vectors %llux%u format %d %s (%08lx)", (unsigned long long) g.Width, g.Height, g.Format,
             mvOff ? "go to XeSS-FG as they are" : "as long as the screen or longer become 0", hr);
        if (mvOff) return false;
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (&f - mv) * 2 * step;
        dev->CreateShaderResourceView(f.game.Get(), nullptr, h);
        h.ptr += step;
        dev->CreateUnorderedAccessView(f.xefg.Get(), nullptr, nullptr, h);
        return true;
    }

    void MvCopy(ID3D12GraphicsCommandList* l, Mv& f)
    {
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = f.game.Get();
        Barrier(l, f.game.Get(), kRead, D3D12_RESOURCE_STATE_COPY_DEST);
        CopyTagged(l, f.tag.d, dst);
        Barrier(l, f.game.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
    }

    // true: XeSS-FG gets *mine
    bool MvTag(ID3D12GraphicsCommandList* l, uint32_t id, const XefgResData& d, const D3D12_RESOURCE_DESC& g, XefgResData* mine)
    {
        if (mv[iMv].id != id) iMv ^= 1;
        Mv& f = mv[iMv];
        if (mvOff || !MvMake(f, g)) return false;
        f.tag.Set(d, g);
        if (!f.tag.held) MvCopy(l, f);
        f.id = id; f.due = true;
        *mine = d;
        mine->res = f.xefg.Get(); mine->state = kRead; mine->validity = 0;   // until the next Present
        return true;
    }

    void MvPresent(uint32_t id)
    {
        Mv& f = mv[mv[iMv].id == id ? iMv : iMv ^ 1];
        if (!f.due || f.id != id || !Open()) return;
        f.due = false;
        if (f.tag.held) MvCopy(list.Get(), f);
        struct { float screen[2]; uint32_t x, y; } c = { {}, f.tag.d.baseX, f.tag.d.baseY };
        Screen(f.tag.d, c.screen);
        D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += (UINT64) (&f - mv) * 2 * step;
        list->SetPipelineState(pso.Get());
        list->SetDescriptorHeaps(1, heap.GetAddressOf());
        list->SetComputeRootSignature(rs.Get());
        list->SetComputeRoot32BitConstants(0, 4, &c, 0);
        list->SetComputeRootDescriptorTable(1, h);
        Barrier(list.Get(), f.xefg.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->Dispatch((f.tag.d.w + 7) / 8, (f.tag.d.h + 7) / 8, 1);
        Barrier(list.Get(), f.xefg.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
        f.done = Submit();
        f.tag.held.Reset();
        const UINT64 now = old.empty() ? 0 : fence->GetCompletedValue();
        old.erase(std::remove_if(old.begin(), old.end(), [&](const Old& o) { return o.at <= now; }), old.end());
    }

#ifdef IGDEXT_DEBUG
    // ----- IGDEXT_XEFG_DUMP -----
    struct Shot
    {
        Tag tag; bool have = false; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        ComPtr<ID3D12Resource> buf; UINT64 size = 0; D3D12_PLACED_SUBRESOURCE_FOOTPRINT at = {};   // where the CPU reads it
    } shot[2];                                // depth, motion vectors
    enum { NONE, TAGS, READ } state = NONE;   // READ: the thread has it
    uint32_t shotId = 0; ULONGLONG next = 0; UINT64 shotDone = 0;
    struct { uint32_t id; XefgFrameConstants c; } con[16] = {};

    void ShotCopy(ID3D12GraphicsCommandList* l, Shot& s)
    {
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = s.buf.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = s.at;
        CopyTagged(l, s.tag.d, dst);
    }
    void ShotTag(ID3D12GraphicsCommandList* l, uint32_t id, const XefgResData& d, const D3D12_RESOURCE_DESC& g)
    {
        if (state == NONE && GetTickCount64() >= next)
        {
            next = GetTickCount64() + 2000;
            state = TAGS; shotId = id;
            for (Shot& s : shot) { s.have = false; s.tag.held.Reset(); }
        }
        if (state != TAGS || id != shotId) return;
        Shot& s = shot[d.type - RES_DEPTH];
        UINT64 size = 0;
        dev->GetCopyableFootprints(&g, 0, 1, 0, &s.at, nullptr, nullptr, &size);
        if (s.size < size)
        {
            const D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd = {};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rd.Width = size; rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1; rd.SampleDesc.Count = 1;
            s.size = SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(s.buf.ReleaseAndGetAddressOf()))) ? size : 0;
            if (!s.size) return;
        }
        s.tag.Set(d, g); s.fmt = Typed(g.Format); s.have = true;
        if (!s.tag.held) ShotCopy(l, s);
    }
    // true: the thread can read it, once the fence has reached shotDone
    bool ShotPresent(uint32_t id)
    {
        if (state != TAGS || (int32_t) (id - shotId) < 0) return false;
        const bool ok = id == shotId && Open();
        for (Shot& s : shot) if (ok && s.tag.held) ShotCopy(list.Get(), s);
        if (ok) shotDone = Submit();
        for (Shot& s : shot) s.tag.held.Reset();
        state = ok ? READ : NONE;
        return ok;
    }
    void Look(const uint8_t* zp, const uint8_t* vp);
#endif
};

SRWLOCK g_lock = SRWLOCK_INIT;
Inputs* g_in;                        // never freed: at the process's end the device may be gone first
volatile LONG64 g_present = -1;      // the frame that the next Present shows; -1: not told yet

#ifdef IGDEXT_DEBUG
float Half(uint16_t h)
{
    union { uint32_t u; float f; } v = { (uint32_t) (h & 0x7fff) << 13 };
    v.f *= 5.192296858534828e33f;                // 2^112: the exponents' bias
    if (v.f >= 65536.f) v.u |= 0x7f800000;       // infinite, NaN
    v.u |= (uint32_t) (h & 0x8000) << 16;
    return v.f;
}

bool WriteDds(const char* path, uint32_t w, uint32_t h, DXGI_FORMAT fmt, uint32_t texel, const uint8_t* p, size_t pitch)
{
    uint32_t t[37] = { 0x20534444, 124, 0x100F, h, w, w * texel, 0, 1 };   // "DDS ", its header, then DX10's
    t[19] = 32; t[20] = 4; t[21] = 0x30315844; t[27] = 0x1000; t[32] = fmt; t[33] = 3; t[35] = 1;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f) return false;
    bool ok = fwrite(t, sizeof(t), 1, f) == 1;
    for (uint32_t y = 0; ok && y < h; ++y) ok = fwrite(p + y * pitch, texel, w, f) == w;
    return fclose(f) == 0 && ok;
}

struct Range { float lo = INFINITY, hi = -INFINITY; void Add(float f) { lo = std::min(lo, f); hi = std::max(hi, f); } };

// What the game has tagged for a frame: the range of the motion vectors shorter than the screen, in the whole picture and
// where the depth is far away; how many are longer, where, and which values these are. The files: the newest frame with
// more than 0.5% of such, or the newest one while there was none.
void Inputs::Look(const uint8_t* zp, const uint8_t* vp)
{
    const Shot &z = shot[0], &v = shot[1];
    const uint32_t w = v.tag.d.w, h = v.tag.d.h, zw = z.tag.d.w, zh = z.tag.d.h;
    const bool half = v.fmt == DXGI_FORMAT_R16G16_FLOAT || v.fmt == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!half && v.fmt != DXGI_FORMAT_R32G32_FLOAT && v.fmt != DXGI_FORMAT_R32G32B32A32_FLOAT) { FLog("inputs of frame %u: motion vectors of format %d, not read", shotId, v.fmt); return; }
    const uint32_t texel = v.fmt == DXGI_FORMAT_R16G16_FLOAT ? 4 : v.fmt == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 : 8;
    const size_t pitch = v.at.Footprint.RowPitch;
    vp += v.tag.d.baseY * pitch + (size_t) v.tag.d.baseX * texel;
    std::vector<float> depth;   // as floats, whatever the format
    if (zp)
    {
        const bool z16 = z.fmt == DXGI_FORMAT_R16_TYPELESS || z.fmt == DXGI_FORMAT_D16_UNORM || z.fmt == DXGI_FORMAT_R16_UNORM;
        const bool z24 = z.fmt == DXGI_FORMAT_R24G8_TYPELESS || z.fmt == DXGI_FORMAT_D24_UNORM_S8_UINT || z.fmt == DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        depth.reserve((size_t) zw * zh);
        for (uint32_t y = 0; y < zh; ++y)
        {
            const uint8_t* row = zp + (size_t) (y + z.tag.d.baseY) * z.at.Footprint.RowPitch;
            for (uint32_t x = z.tag.d.baseX; x < z.tag.d.baseX + zw; ++x)
                depth.push_back(z16 ? ((const uint16_t*) row)[x] / 65535.f : z24 ? (((const uint32_t*) row)[x] & 0xFFFFFF) / 16777215.f : ((const float*) row)[x]);
        }
    }
    float screen[2]; Screen(v.tag.d, screen);
    Range all[2], sky[2], px, py, pz;
    struct { float v[2]; uint64_t n; } val[8] = {};   // the first eight different values of the long ones
    uint64_t n = 0, bad = 0, nSky = 0, nSkyLong = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
        {
            const uint8_t* p = vp + y * pitch + (size_t) x * texel;
            float m[2];
            for (int i = 0; i < 2; ++i) m[i] = half ? Half(((const uint16_t*) p)[i]) : ((const float*) p)[i];
            const float d = depth.empty() ? NAN : depth[(size_t) y * zh / h * zw + (size_t) x * zw / w];
            const bool isSky = flags & FLAG_INVERTED_DEPTH ? d < 1e-4f : d >= 1.f;
            nSky += isSky;
            if (fabsf(m[0]) < screen[0] && fabsf(m[1]) < screen[1])
            {
                for (int i = 0; i < 2; ++i) { all[i].Add(m[i]); if (isSky) sky[i].Add(m[i]); }
                continue;
            }
            ++n; nSkyLong += isSky; bad += !std::isfinite(m[0]) || !std::isfinite(m[1]);
            px.Add((float) x); py.Add((float) y); pz.Add(d);
            for (auto& e : val)
            {
                if (!e.n) memcpy(e.v, m, sizeof(m));
                if (!memcmp(e.v, m, sizeof(m))) { ++e.n; break; }
            }
        }
    const double pct = (double) w * h / 100;
    char s[400]; int o = snprintf(s, sizeof(s), "%.1f%% of it far away", nSky / pct);
    if (nSky > nSkyLong) snprintf(s + o, sizeof(s) - o, ", there x %g to %g, y %g to %g", sky[0].lo, sky[0].hi, sky[1].lo, sky[1].hi);
    FLog("inputs of frame %u: motion vectors %ux%u format %d, %g x %g is the screen; x %g to %g, y %g to %g; %s", shotId, w, h, v.fmt, screen[0], screen[1], all[0].lo, all[0].hi,
         all[1].lo, all[1].hi, zp ? s : "no depth");
    if (n)
    {
        o = 0;
        for (auto& e : val) if (e.n) o += snprintf(s + o, sizeof(s) - o, " %g,%g (%llu)", e.v[0], e.v[1], (unsigned long long) e.n);
        FLog("  as long as the screen or longer: %.1f%% of the picture, %.1f%% of what is far away; at x %g to %g, y %g to %g, depth %g to %g; %llu not finite; the first values:%s", n / pct,
             nSky ? 100. * nSkyLong / nSky : 0., px.lo, px.hi, py.lo, py.hi, pz.lo, pz.hi, (unsigned long long) bad, s);
    }

    static ULONGLONG fileNext; static bool fileLong;
    const bool isLong = n > pct / 2;
    if (GetTickCount64() < fileNext || (fileLong && !isLong)) return;
    fileNext = GetTickCount64() + 10000; fileLong |= isLong;
    const bool okV = WriteDds("C:\\igdext_xefg_mv.dds", w, h, v.fmt, texel, vp, pitch);
    const bool okZ = zp && WriteDds("C:\\igdext_xefg_depth.dds", zw, zh, DXGI_FORMAT_R32_FLOAT, 4, (const uint8_t*) depth.data(), (size_t) zw * 4);
    FLog("  frame %u in C:\\igdext_xefg_mv.dds: %s, C:\\igdext_xefg_depth.dds: %s", shotId, okV ? "ok" : "failed", okZ ? "ok" : zp ? "failed" : "no depth tagged");
    for (uint32_t id : { shotId - 1, shotId }) if (con[id % 16].id == id) XefgLogConstants("  constants", id, con[id % 16].c);
}

HANDLE g_shotEvent;
DWORD WINAPI ShotThread(void*)
{
    for (;; WaitForSingleObject(g_shotEvent, INFINITE))
    {
        AcquireSRWLockShared(&g_lock);
        Inputs* in = g_in && g_in->state == Inputs::READ ? g_in : nullptr;   // left alone while it is READ
        ReleaseSRWLockShared(&g_lock);
        if (!in) continue;
        if (in->Wait(in->shotDone))
        {
            const uint8_t* p[2] = {};
            for (int i = 0; i < 2; ++i) if (in->shot[i].have && FAILED(in->shot[i].buf->Map(0, nullptr, (void**) &p[i]))) p[i] = nullptr;
            if (p[1]) in->Look(p[0], p[1]); else FLog("inputs of frame %u: no motion vectors tagged", in->shotId);
            const D3D12_RANGE none = {};
            for (int i = 0; i < 2; ++i) if (p[i]) in->shot[i].buf->Unmap(0, &none);
        }
        AcquireSRWLockExclusive(&g_lock);
        in->state = Inputs::NONE;
        ReleaseSRWLockExclusive(&g_lock);
    }
}
#endif
}

// XeSS-FG is initialized with this queue and these flags
void XefgInputsInit(void* queue, uint32_t flags)
{
    ComPtr<ID3D12Device> dev;
    auto* q = (ID3D12CommandQueue*) queue;
    if (!q || FAILED(q->GetDevice(IID_PPV_ARGS(&dev)))) return;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_in || g_in->dev != dev)   // what belongs to an old device is not freed
    {
        Inputs* n = new Inputs;
        n->dev = dev;
        if (SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&n->fence)))) g_in = n; else delete n;
    }
    if (g_in && g_in->dev == dev) { g_in->queue = q; g_in->flags = flags; }
    ReleaseSRWLockExclusive(&g_lock);
}

void XefgInputsConstants(uint32_t id, const XefgFrameConstants& c)
{
    AcquireSRWLockExclusive(&g_lock);
    if (g_in)
    {
        g_in->scale[0] = c.mvScaleX; g_in->scale[1] = c.mvScaleY;
#ifdef IGDEXT_DEBUG
        g_in->con[id % 16] = { id, c };
#endif
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// a game tags a resource, on this command list; true: XeSS-FG gets *mine in its place
bool XefgInputsTag(void* cl, uint32_t id, const XefgResData& d, XefgResData* mine)
{
    if ((d.type != RES_DEPTH && d.type != RES_MV) || !d.res || (d.validity == ONLY_NOW && !cl)) return false;
    const D3D12_RESOURCE_DESC g = d.res->GetDesc();
    if (g.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || g.SampleDesc.Count != 1) return false;
    bool r = false;
    AcquireSRWLockExclusive(&g_lock);
    if (g_in && g_present >= 0 && g_scVt)   // the queue is known, and the hooks on the frame's number and on its Present are in
    {
#ifdef IGDEXT_DEBUG
        if (g_xefgDump) g_in->ShotTag((ID3D12GraphicsCommandList*) cl, id, d, g);
#endif
        r = g_xefgFixMv && d.type == RES_MV && g_in->MvTag((ID3D12GraphicsCommandList*) cl, id, d, g, mine);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return r;
}

void XefgInputsPresentId(uint32_t id) { InterlockedExchange64(&g_present, id); }

void XefgInputsPresent()
{
    const LONG64 id = g_present;
    if (id < 0) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_in)
    {
        g_in->MvPresent((uint32_t) id);
#ifdef IGDEXT_DEBUG
        if (g_in->ShotPresent((uint32_t) id))
        {
            if (!g_shotEvent) g_shotEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            static HANDLE thread = CreateThread(nullptr, 0, ShotThread, nullptr, 0, nullptr);
            SetEvent(g_shotEvent);
        }
#endif
    }
    ReleaseSRWLockExclusive(&g_lock);
}
