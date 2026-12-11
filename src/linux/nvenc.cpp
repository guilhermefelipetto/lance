#include "nvenc.h"
#include <ffnvcodec/dynlink_loader.h>

struct NvEncoder::Impl {
    CudaFunctions* cu = nullptr;
    NvencFunctions* nv = nullptr;
    NV_ENCODE_API_FUNCTION_LIST fl{};
    CUcontext ctx = nullptr;
    void* enc = nullptr;
    NV_ENC_INPUT_PTR in = nullptr;
    NV_ENC_OUTPUT_PTR bs = nullptr;
    NV_ENC_BUFFER_FORMAT fmt = NV_ENC_BUFFER_FORMAT_ARGB;
    int W = 0, H = 0;
};

namespace {
const char* nvErr(NVENCSTATUS s) {
    switch (s) {
    case NV_ENC_SUCCESS: return "ok";
    case NV_ENC_ERR_NO_ENCODE_DEVICE: return "sem encoder";
    case NV_ENC_ERR_UNSUPPORTED_DEVICE: return "placa sem suporte";
    case NV_ENC_ERR_OUT_OF_MEMORY: return "sem memoria";
    case NV_ENC_ERR_INVALID_PARAM: return "parametro invalido";
    case NV_ENC_ERR_INVALID_VERSION: return "versao da API (driver antigo?)";
    case NV_ENC_ERR_UNSUPPORTED_PARAM: return "parametro sem suporte";
    case NV_ENC_ERR_ENCODER_BUSY: return "encoder ocupado";
    default: return "erro";
    }
}
}  // namespace

NvEncoder::~NvEncoder() {
    if (!d) return;
    if (d->cu && d->ctx) d->cu->cuCtxPushCurrent(d->ctx);
    if (d->enc) {
        if (d->in) d->fl.nvEncDestroyInputBuffer(d->enc, d->in);
        if (d->bs) d->fl.nvEncDestroyBitstreamBuffer(d->enc, d->bs);
        d->fl.nvEncDestroyEncoder(d->enc);
    }
    if (d->cu && d->ctx) {
        CUcontext dummy;
        d->cu->cuCtxPopCurrent(&dummy);
        d->cu->cuCtxDestroy(d->ctx);
    }
    if (d->nv) nvenc_free_functions(&d->nv);
    if (d->cu) cuda_free_functions(&d->cu);
    delete d;
}

bool NvEncoder::init(int W, int H, int fps, int quality_, int capKbps, bool rgbaOrder, std::string& err) {
    d = new Impl;
    d->W = W; d->H = H;
    if (cuda_load_functions(&d->cu, nullptr) < 0 || !d->cu) { err = "driver NVIDIA nao encontrado (libcuda)"; return false; }
    if (nvenc_load_functions(&d->nv, nullptr) < 0 || !d->nv) { err = "driver NVIDIA sem NVENC (libnvidia-encode)"; return false; }
    uint32_t maxVer = 0;
    d->nv->NvEncodeAPIGetMaxSupportedVersion(&maxVer);
    uint32_t need = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
    if (maxVer < need) {
        err = "driver NVIDIA antigo pro NVENC (tem " + std::to_string(maxVer >> 4) + "." + std::to_string(maxVer & 15) +
              ", precisa " + std::to_string(NVENCAPI_MAJOR_VERSION) + "." + std::to_string(NVENCAPI_MINOR_VERSION) + ")";
        return false;
    }
    CUdevice dev = 0;
    if (d->cu->cuInit(0) != CUDA_SUCCESS || d->cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS ||
        d->cu->cuCtxCreate(&d->ctx, 0, dev) != CUDA_SUCCESS) {
        err = "CUDA nao iniciou";
        return false;
    }
    char gpu[128] = {};
    d->cu->cuDeviceGetName(gpu, sizeof gpu, dev);
    CUcontext dummy;
    d->cu->cuCtxPopCurrent(&dummy);

    d->fl.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (d->nv->NvEncodeAPICreateInstance(&d->fl) != NV_ENC_SUCCESS) { err = "NVENC nao abriu"; return false; }
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{};
    op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    op.device = d->ctx;
    op.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    op.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS s = d->fl.nvEncOpenEncodeSessionEx(&op, &d->enc);
    if (s != NV_ENC_SUCCESS) { err = std::string("NVENC: sessao recusada (") + nvErr(s) + ")"; d->enc = nullptr; return false; }

    NV_ENC_PRESET_CONFIG pc{};
    pc.version = NV_ENC_PRESET_CONFIG_VER;
    pc.presetCfg.version = NV_ENC_CONFIG_VER;
    s = d->fl.nvEncGetEncodePresetConfigEx(d->enc, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc);
    if (s != NV_ENC_SUCCESS) { err = std::string("NVENC: preset (") + nvErr(s) + ")"; return false; }
    NV_ENC_CONFIG cfg = pc.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
    cfg.gopLength = (uint32_t)fps;
    cfg.frameIntervalP = 1;   // no B-frames: decode order = display order, every frame comes out right away
    // Constant quality with a ceiling: each scene gets the bits it needs, heavy ones are capped.
    quality = quality_;
    cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    cfg.rcParams.averageBitRate = 0;
    cfg.rcParams.maxBitRate = (uint32_t)capKbps * 1000;
    cfg.rcParams.vbvBufferSize = (uint32_t)capKbps * 1000;
    cfg.rcParams.targetQuality = (uint8_t)clampv((int)std::lround(52 - quality_ * 0.41), 1, 51);
    cfg.rcParams.targetQualityLSB = 0;
    auto& h = cfg.encodeCodecConfig.h264Config;
    h.idrPeriod = (uint32_t)fps;
    h.repeatSPSPPS = 1;
    auto& vui = h.h264VUIParameters;
    vui.videoSignalTypePresentFlag = 1;
    vui.videoFormat = (decltype(vui.videoFormat))5;   // unspecified
    vui.videoFullRangeFlag = 0;
    vui.colourDescriptionPresentFlag = 1;
    vui.colourPrimaries = (decltype(vui.colourPrimaries))1;   // BT.709
    vui.transferCharacteristics = (decltype(vui.transferCharacteristics))1;
    vui.colourMatrix = (decltype(vui.colourMatrix))1;

    NV_ENC_INITIALIZE_PARAMS ip{};
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = NV_ENC_CODEC_H264_GUID;
    ip.presetGUID = NV_ENC_PRESET_P5_GUID;
    ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;
    ip.encodeWidth = ip.darWidth = ip.maxEncodeWidth = (uint32_t)W;
    ip.encodeHeight = ip.darHeight = ip.maxEncodeHeight = (uint32_t)H;
    ip.frameRateNum = (uint32_t)fps;
    ip.frameRateDen = 1;
    ip.enablePTD = 1;
    ip.encodeConfig = &cfg;
    s = d->fl.nvEncInitializeEncoder(d->enc, &ip);
    if (s != NV_ENC_SUCCESS) { err = std::string("NVENC recusou a configuracao (") + nvErr(s) + ")"; return false; }

    // 32-bit RGB input in system memory. ARGB = bytes B,G,R,A; ABGR = bytes R,G,B,A.
    d->fmt = rgbaOrder ? NV_ENC_BUFFER_FORMAT_ABGR : NV_ENC_BUFFER_FORMAT_ARGB;
    NV_ENC_CREATE_INPUT_BUFFER cib{};
    cib.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
    cib.width = (uint32_t)W;
    cib.height = (uint32_t)H;
    cib.bufferFmt = d->fmt;
    if ((s = d->fl.nvEncCreateInputBuffer(d->enc, &cib)) != NV_ENC_SUCCESS) { err = std::string("NVENC: buffer de entrada (") + nvErr(s) + ")"; return false; }
    d->in = cib.inputBuffer;
    NV_ENC_CREATE_BITSTREAM_BUFFER cbb{};
    cbb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    if ((s = d->fl.nvEncCreateBitstreamBuffer(d->enc, &cbb)) != NV_ENC_SUCCESS) { err = std::string("NVENC: buffer de saida (") + nvErr(s) + ")"; return false; }
    d->bs = cbb.bitstreamBuffer;

    uint8_t sps[1024];
    uint32_t spsSize = 0;
    NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{};
    sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
    sp.spsppsBuffer = sps;
    sp.inBufferSize = sizeof sps;
    sp.outSPSPPSPayloadSize = &spsSize;
    if (d->fl.nvEncGetSequenceParams(d->enc, &sp) == NV_ENC_SUCCESS) seq.assign(sps, sps + spsSize);
    name = std::string("NVENC H.264 (") + gpu + ")";
    logf("encoder: %s, %dx%d @ %d fps, qualidade %d (cq %d, teto %d kbps), GOP %d frames", name.c_str(), W, H, fps, quality,
         (int)cfg.rcParams.targetQuality, capKbps, fps);
    return true;
}

bool NvEncoder::encode(const std::function<bool(uint8_t*, int)>& fill, long long pts, long long dur, bool forceKey,
                       std::vector<Packet>& out, std::string& err) {
    if (!d || !d->enc) { err = "encoder nao iniciado"; return false; }
    d->cu->cuCtxPushCurrent(d->ctx);
    struct Pop {
        Impl* d;
        ~Pop() { CUcontext c; d->cu->cuCtxPopCurrent(&c); }
    } pop{d};
    NV_ENC_LOCK_INPUT_BUFFER lib{};
    lib.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
    lib.inputBuffer = d->in;
    NVENCSTATUS s = d->fl.nvEncLockInputBuffer(d->enc, &lib);
    if (s != NV_ENC_SUCCESS) { err = std::string("NVENC: travar entrada (") + nvErr(s) + ")"; return false; }
    bool filled = fill((uint8_t*)lib.bufferDataPtr, (int)lib.pitch);
    d->fl.nvEncUnlockInputBuffer(d->enc, d->in);
    if (!filled) return true;   // no image this time

    NV_ENC_PIC_PARAMS pp{};
    pp.version = NV_ENC_PIC_PARAMS_VER;
    pp.inputBuffer = d->in;
    pp.bufferFmt = d->fmt;
    pp.inputWidth = (uint32_t)d->W;
    pp.inputHeight = (uint32_t)d->H;
    pp.inputPitch = lib.pitch;
    pp.outputBitstream = d->bs;
    pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pp.inputTimeStamp = (uint64_t)pts;
    pp.inputDuration = (uint64_t)dur;
    if (forceKey) pp.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    s = d->fl.nvEncEncodePicture(d->enc, &pp);
    if (s == NV_ENC_ERR_NEED_MORE_INPUT) return true;
    if (s != NV_ENC_SUCCESS) { err = std::string("NVENC recusou um frame (") + nvErr(s) + ")"; return false; }
    NV_ENC_LOCK_BITSTREAM lb{};
    lb.version = NV_ENC_LOCK_BITSTREAM_VER;
    lb.outputBitstream = d->bs;
    if ((s = d->fl.nvEncLockBitstream(d->enc, &lb)) != NV_ENC_SUCCESS) { err = std::string("NVENC: saida (") + nvErr(s) + ")"; return false; }
    Packet p;
    p.pts = (long long)lb.outputTimeStamp;
    p.dur = dur;
    p.key = lb.pictureType == NV_ENC_PIC_TYPE_IDR;
    p.data.assign((uint8_t*)lb.bitstreamBufferPtr, (uint8_t*)lb.bitstreamBufferPtr + lb.bitstreamSizeInBytes);
    if (!p.key) p.key = hasIdr(p.data);
    d->fl.nvEncUnlockBitstream(d->enc, d->bs);
    // bitrate for the stats, averaged per second
    if (rateStart < 0) rateStart = p.pts;
    rateBytes += p.data.size();
    if (p.pts - rateStart >= 10000000) {
        double kb = rateBytes * 8.0 / 1000.0 / ((p.pts - rateStart) / 1e7);
        rateKbps = rateKbps > 0 ? 0.5 * rateKbps + 0.5 * kb : kb;
        rateStart = p.pts;
        rateBytes = 0;
    }
    out.push_back(std::move(p));
    return true;
}
