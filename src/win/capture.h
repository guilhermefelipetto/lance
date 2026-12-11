#pragma once
#include "winutil.h"
#include <dxgi1_6.h>

// Desktop Duplication of one monitor: reads what the monitor shows (game, desktop, anything), the same way
// OBS "Display Capture" does. Nothing touches the game process. Everything stays on the GPU.
class Capture {
public:
    ~Capture();
    bool init(int monitor, std::string& err);
    ID3D11Device* device() const { return dev.Get(); }
    LUID adapterLuid() const { return luid; }
    int width() const { return monW; }
    int height() const { return monH; }
    std::string monitorName() const { return name; }

    // Takes the newest desktop image if the screen changed (never waits). False = device lost (start over).
    bool grab();
    bool hasFrame() const { return have; }
    bool duplicating() const { return (bool)dup; }
    // Draws the latest image (plus the mouse cursor) into a free NV12 texture of W x H. Null if none is free.
    ID3D11Texture2D* convert(int W, int H);

    long long newFrames = 0, lostCount = 0;
    long long shapeUpdates = 0, mouseUpdates = 0, cursorDraws = 0;
    int lastShapeType = 0;
    bool cursorVisibleNow() const { return curVisible; }
    bool drawCursor = true;
    bool fakeCursor = false;   // selftest: draws a moving test square instead of the real cursor

private:
    struct Slot {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> y, uv;
        ULONG baseRef = 0;
    };
    bool openDup();
    void updatePointer(const DXGI_OUTDUPL_FRAME_INFO& fi);
    Slot* freeSlot(int W, int H);
    bool ensureTex(ComPtr<ID3D11Texture2D>& t, ComPtr<ID3D11ShaderResourceView>& srv,
                   ComPtr<ID3D11RenderTargetView>* rtv, int w, int h);

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Multithread> mt;
    ComPtr<IDXGIOutput1> output;
    ComPtr<IDXGIOutputDuplication> dup;
    LUID luid{};
    int monW = 0, monH = 0;
    std::string name;
    double lastTry = 0;
    bool have = false;

    ComPtr<ID3D11Texture2D> last;   // last desktop image
    ComPtr<ID3D11ShaderResourceView> lastSrv;
    int lastW = 0, lastH = 0;

    ComPtr<ID3D11Texture2D> cursorTex;
    ComPtr<ID3D11ShaderResourceView> cursorSrv;
    int curW = 0, curH = 0, curX = 0, curY = 0;
    bool curVisible = false;
    std::vector<uint8_t> shapeBuf;
    ComPtr<ID3D11ShaderResourceView> fakeSrv;
    long long converts = 0;

    ComPtr<ID3D11VertexShader> fullVS;
    ComPtr<ID3D11PixelShader> yPS, uvPS, yCurPS, uvCurPS;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> noBlend, alphaBlend;
    std::vector<std::unique_ptr<Slot>> slots;
    int slotW = 0, slotH = 0;
};
