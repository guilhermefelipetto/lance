#include "capture.h"
#include <d3dcompiler.h>

static const char* kShaders = R"(
Texture2D t0 : register(t0);
SamplerState s0 : register(s0);
struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; };
VO fullVS(uint id : SV_VertexID) {
    VO o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uv;
    return o;
}
// BT.709, limited range (what players and editors expect from H.264)
float lumaOf(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)) * (219.0 / 255.0) + 16.0 / 255.0; }
float2 chromaOf(float3 c) {
    float y = dot(c, float3(0.2126, 0.7152, 0.0722));
    return float2((c.b - y) / 1.8556, (c.r - y) / 1.5748) * (224.0 / 255.0) + 128.0 / 255.0;
}
float yPS(VO i) : SV_Target { return lumaOf(saturate(t0.Sample(s0, i.uv).rgb)); }
// half-size target: one bilinear tap = 2x2 average
float2 uvPS(VO i) : SV_Target { return chromaOf(saturate(t0.Sample(s0, i.uv).rgb)); }
// Cursor, blended straight into the Y and UV planes (YUV is affine in RGB, so blending them = blending RGB).
float4 yCurPS(VO i) : SV_Target { float4 c = t0.Sample(s0, i.uv); return float4(lumaOf(saturate(c.rgb)), 0, 0, c.a); }
float4 uvCurPS(VO i) : SV_Target { float4 c = t0.Sample(s0, i.uv); return float4(chromaOf(saturate(c.rgb)), 0, c.a); }
)";

Capture::~Capture() {
    if (dup) dup->ReleaseFrame();
}

static ComPtr<ID3DBlob> compile(const char* entry, const char* target, std::string& err) {
    ComPtr<ID3DBlob> code, msg;
    HRESULT hr = D3DCompile(kShaders, strlen(kShaders), "lance", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &msg);
    if (FAILED(hr)) {
        err = std::string("shader ") + entry + ": " + (msg ? (const char*)msg->GetBufferPointer() : "?");
        return nullptr;
    }
    return code;
}

bool Capture::init(int monitor, std::string& err) {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) { err = "DXGI indisponivel"; return false; }
    struct Cand { ComPtr<IDXGIAdapter1> a; ComPtr<IDXGIOutput> o; bool primary; };
    std::vector<Cand> cands;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++, a.Reset()) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++, o.Reset()) {
            DXGI_OUTPUT_DESC d;
            o->GetDesc(&d);
            if (!d.AttachedToDesktop) continue;
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(d.Monitor, &mi);
            cands.push_back({a, o, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0});
        }
    }
    if (cands.empty()) { err = "nenhum monitor encontrado"; return false; }
    Cand* pick = nullptr;
    if (monitor <= 0) {
        for (auto& c : cands) if (c.primary) { pick = &c; break; }
        if (!pick) pick = &cands[0];
    } else {
        pick = &cands[std::min<size_t>(monitor - 1, cands.size() - 1)];
    }
    DXGI_ADAPTER_DESC1 ad;
    pick->a->GetDesc1(&ad);
    luid = ad.AdapterLuid;
    DXGI_OUTPUT_DESC od;
    pick->o->GetDesc(&od);
    monW = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    monH = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
    name = narrow(ad.Description) + " / " + narrow(od.DeviceName);
    if (FAILED(pick->o.As(&output))) { err = "saida de video sem IDXGIOutput1"; return false; }

    D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(pick->a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, fl, 2,
                                   D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { err = "nao consegui criar o device D3D11"; return false; }
    // The encoder works on this device from its own threads.
    if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);

    auto vs = [&](const char* e, ComPtr<ID3D11VertexShader>& out) {
        auto b = compile(e, "vs_5_0", err);
        return b && SUCCEEDED(dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &out));
    };
    auto ps = [&](const char* e, ComPtr<ID3D11PixelShader>& out) {
        auto b = compile(e, "ps_5_0", err);
        return b && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &out));
    };
    if (!vs("fullVS", fullVS) || !ps("yPS", yPS) || !ps("uvPS", uvPS) || !ps("yCurPS", yCurPS) || !ps("uvCurPS", uvCurPS))
        return false;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &sampler);
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bd, &noBlend);
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA; rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE; rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    dev->CreateBlendState(&bd, &alphaBlend);
    if (!sampler || !noBlend || !alphaBlend) { err = "estados D3D11 falharam"; return false; }
    openDup();   // may fail now (UAC screen, exclusive mode switch); grab() retries
    return true;
}

bool Capture::openDup() {
    dup.Reset();
    DXGI_OUTPUT_DESC od;
    output->GetDesc(&od);
    HRESULT hr;
    ComPtr<IDXGIOutput5> o5;
    if (SUCCEEDED(output.As(&o5))) {
        DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = o5->DuplicateOutput1(dev.Get(), 0, 1, fmts, &dup);
    } else {
        hr = output->DuplicateOutput(dev.Get(), &dup);
    }
    if (FAILED(hr)) {
        static HRESULT lastHr = S_OK;
        if (hr != lastHr) logf("captura: DuplicateOutput falhou (hr=%08lx), tentando de novo", (unsigned long)hr);
        lastHr = hr;
        dup.Reset();
        return false;
    }
    DXGI_OUTDUPL_DESC dd;
    dup->GetDesc(&dd);
    logf("captura: duplicando %ux%u @ %u/%u Hz", dd.ModeDesc.Width, dd.ModeDesc.Height, dd.ModeDesc.RefreshRate.Numerator,
         dd.ModeDesc.RefreshRate.Denominator);
    return true;
}

bool Capture::ensureTex(ComPtr<ID3D11Texture2D>& t, ComPtr<ID3D11ShaderResourceView>& srv,
                        ComPtr<ID3D11RenderTargetView>* rtv, int w, int h) {
    if (t) {
        D3D11_TEXTURE2D_DESC d;
        t->GetDesc(&d);
        if ((int)d.Width == w && (int)d.Height == h) return true;
    }
    t.Reset(); srv.Reset();
    if (rtv) rtv->Reset();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rtv ? D3D11_BIND_RENDER_TARGET : 0);
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &t))) return false;
    if (FAILED(dev->CreateShaderResourceView(t.Get(), nullptr, &srv))) return false;
    if (rtv && FAILED(dev->CreateRenderTargetView(t.Get(), nullptr, rtv->GetAddressOf()))) return false;
    return true;
}

bool Capture::grab() {
    if (dev->GetDeviceRemovedReason() != S_OK) return false;
    if (!dup) {
        double t = nowSec();
        if (t - lastTry < 0.25) return true;
        lastTry = t;
        if (!openDup()) return true;
    }
    DXGI_OUTDUPL_FRAME_INFO fi;
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup->AcquireNextFrame(0, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return true;
    if (FAILED(hr)) {
        // ACCESS_LOST: mode change, fullscreen switch, UAC/secure desktop... reopen and keep going.
        if (hr != DXGI_ERROR_ACCESS_LOST) logf("captura: AcquireNextFrame hr=%08lx", (unsigned long)hr);
        lostCount++;
        dup.Reset();
        return dev->GetDeviceRemovedReason() == S_OK;
    }
    if (fi.LastPresentTime.QuadPart != 0 || !have) {
        ComPtr<ID3D11Texture2D> t;
        if (SUCCEEDED(res.As(&t))) {
            D3D11_TEXTURE2D_DESC d;
            t->GetDesc(&d);
            if (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM && ensureTex(last, lastSrv, nullptr, d.Width, d.Height)) {
                ctx->CopyResource(last.Get(), t.Get());
                lastW = d.Width; lastH = d.Height;
                have = true;
                newFrames++;
            }
        }
    }
    updatePointer(fi);
    dup->ReleaseFrame();
    return true;
}

void Capture::updatePointer(const DXGI_OUTDUPL_FRAME_INFO& fi) {
    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        mouseUpdates++;
        curVisible = fi.PointerPosition.Visible != 0;
        curX = fi.PointerPosition.Position.x;
        curY = fi.PointerPosition.Position.y;
    }
    if (fi.PointerShapeBufferSize == 0) return;
    shapeBuf.resize(fi.PointerShapeBufferSize);
    UINT need = 0;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO si{};
    if (FAILED(dup->GetFramePointerShape((UINT)shapeBuf.size(), shapeBuf.data(), &need, &si))) return;
    int w = (int)si.Width, h = (int)si.Height;
    if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) h /= 2;
    if (w <= 0 || h <= 0) return;
    shapeUpdates++;
    lastShapeType = (int)si.Type;
    // Everything becomes straight-alpha BGRA. XOR pixels (inverting cursors) are approximated.
    std::vector<uint32_t> px((size_t)w * h);
    const uint8_t* b = shapeBuf.data();
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t& o = px[(size_t)y * w + x];
            if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                uint8_t bit = (uint8_t)(0x80 >> (x % 8));
                bool andM = (b[y * si.Pitch + x / 8] & bit) != 0, xorM = (b[(y + h) * si.Pitch + x / 8] & bit) != 0;
                o = !andM ? (xorM ? 0xFFFFFFFFu : 0xFF000000u) : (xorM ? 0xFF000000u : 0u);
            } else {
                uint32_t p = *(const uint32_t*)(b + y * si.Pitch + x * 4);
                if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) o = p;
                else o = (p >> 24) == 0 ? (p | 0xFF000000u) : ((p & 0xFFFFFF) ? (p | 0xFF000000u) : 0u);
            }
        }
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px.data(), (UINT)w * 4, 0};
    cursorTex.Reset(); cursorSrv.Reset();
    if (SUCCEEDED(dev->CreateTexture2D(&d, &init, &cursorTex))) dev->CreateShaderResourceView(cursorTex.Get(), nullptr, &cursorSrv);
    curW = w; curH = h;
    size_t opaque = 0;
    for (uint32_t v : px) if ((v >> 24) > 16) opaque++;
    if (shapeUpdates <= 2) logf("cursor: formato %dx%d tipo %d, %zu pixels visiveis, posicao %d,%d visivel %d", w, h, (int)si.Type, opaque, curX, curY, (int)curVisible);
}

Capture::Slot* Capture::freeSlot(int W, int H) {
    if (W != slotW || H != slotH) { slots.clear(); slotW = W; slotH = H; }
    for (auto& s : slots) {   // free once the encoder dropped every reference it took
        s->tex->AddRef();
        if (s->tex->Release() == s->baseRef) return s.get();
    }
    if (slots.size() >= 12) return nullptr;
    auto s = std::make_unique<Slot>();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_NV12; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &s->tex))) return nullptr;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Format = DXGI_FORMAT_R8_UNORM;
    if (FAILED(dev->CreateRenderTargetView(s->tex.Get(), &rd, &s->y))) return nullptr;
    rd.Format = DXGI_FORMAT_R8G8_UNORM;
    if (FAILED(dev->CreateRenderTargetView(s->tex.Get(), &rd, &s->uv))) return nullptr;
    s->tex->AddRef();
    s->baseRef = s->tex->Release();
    slots.push_back(std::move(s));
    return slots.back().get();
}

ID3D11Texture2D* Capture::convert(int W, int H) {
    if (!have) return nullptr;
    Slot* sl = freeSlot(W, H);
    if (!sl) return nullptr;
    // The encoder works on this same device context from its own threads: hold the lock for the whole
    // sequence and start from a clean pipeline state.
    if (mt) mt->Enter();
    ctx->ClearState();
    // Selftest with LANCE_FAKECURSOR=1: a magenta square walking along y=300, to check the cursor path
    // without depending on what is on the screen.
    if (fakeCursor && drawCursor) {
        if (!fakeSrv) {
            std::vector<uint32_t> px(32 * 32, 0xFFFF00FFu);
            for (int i = 0; i < 32; i++) px[i] = px[31 * 32 + i] = px[i * 32] = px[i * 32 + 31] = 0xFF000000u;
            D3D11_TEXTURE2D_DESC d{};
            d.Width = 32; d.Height = 32; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{px.data(), 32 * 4, 0};
            ComPtr<ID3D11Texture2D> t;
            if (SUCCEEDED(dev->CreateTexture2D(&d, &init, &t))) dev->CreateShaderResourceView(t.Get(), nullptr, &fakeSrv);
        }
        converts++;
    }
    bool fake = fakeCursor && drawCursor && fakeSrv;
    ID3D11ShaderResourceView* cur = fake ? fakeSrv.Get() : cursorSrv.Get();
    int cx = fake ? 400 + (int)(converts * 4 % 1200) : curX, cy = fake ? 300 : curY;
    int cw = fake ? 32 : curW, ch = fake ? 32 : curH;
    bool withCursor = cur && (fake || (drawCursor && curVisible)) && lastW > 0 && lastH > 0;
    if (withCursor) cursorDraws++;

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(fullVS.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    for (int pass = 0; pass < 2; pass++) {
        int tw = pass == 0 ? W : W / 2, th = pass == 0 ? H : H / 2;
        ctx->OMSetRenderTargets(1, pass == 0 ? sl->y.GetAddressOf() : sl->uv.GetAddressOf(), nullptr);
        // the desktop
        D3D11_VIEWPORT vp{0, 0, (float)tw, (float)th, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetBlendState(noBlend.Get(), nullptr, 0xffffffff);
        ctx->PSSetShader(pass == 0 ? yPS.Get() : uvPS.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, lastSrv.GetAddressOf());
        ctx->Draw(3, 0);
        if (withCursor) {   // the cursor: a viewport the size of the cursor (scaled to this plane), alpha-blended
            float sx = (float)tw / lastW, sy = (float)th / lastH;
            D3D11_VIEWPORT cv{cx * sx, cy * sy, cw * sx, ch * sy, 0, 1};
            ctx->RSSetViewports(1, &cv);
            ctx->OMSetBlendState(alphaBlend.Get(), nullptr, 0xffffffff);
            ctx->PSSetShader(pass == 0 ? yCurPS.Get() : uvCurPS.Get(), nullptr, 0);
            ctx->PSSetShaderResources(0, 1, &cur);
            ctx->Draw(3, 0);
        }
        ID3D11ShaderResourceView* none = nullptr;
        ctx->PSSetShaderResources(0, 1, &none);
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (mt) mt->Leave();
    return sl->tex.Get();
}
