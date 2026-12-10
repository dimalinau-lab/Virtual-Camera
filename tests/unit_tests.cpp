#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "config_manager.hpp"
#include "audio_dsp.hpp"
#include "mf_shared_mem.hpp"
#include "mf_vcam_writer.hpp"
#include "d3d11_optics_pipeline.hpp"
#include "dshow_cam.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <wrl/client.h>
#include "update_manager.hpp"
#include "debug_logger.hpp"
#include "tcp_receiver.hpp"
#include "vcam_idle_card.hpp"
#include "win11_vcam.hpp"
#include "stream_crypto.hpp"
#include "gpu_bg_blur.hpp"
#include "frame_overlay_pip.hpp"

#define TEST_CHECK(cond) do { if (!(cond)) { std::cerr << "FAILED: " #cond " at line " << __LINE__ << "\n"; std::abort(); } } while (0)

static void testConfigJsonAndEscaping() {
    std::string raw = "Samsung \"Galaxy\"\\Pro\n";
    std::string escaped = ConfigManager::escapeJsonString(raw);
    TEST_CHECK(escaped == "Samsung \\\"Galaxy\\\"\\\\Pro\\n");

    std::string json = "{\"name\":\"" + escaped + "\",\"fps\":60,\"mirror_enabled\":true,\"zoom\":2.5}";
    TEST_CHECK(ConfigManager::extractString(json, "name", "") == raw);
    TEST_CHECK(ConfigManager::extractInt(json, "fps", 30) == 60);
    TEST_CHECK(ConfigManager::extractBool(json, "mirror_enabled", false) == true);
    TEST_CHECK(std::abs(ConfigManager::extractFloat(json, "zoom", 1.0f) - 2.5f) < 0.001f);
    TEST_CHECK(ConfigManager::extractString(json, "missing", "fallback") == "fallback");
}

static void testConfigAuthTokens() {
    auto& cfg = ConfigManager::instance();
    cfg.setDiskSaveEnabled(false);
    cfg.setRuntimeToken("192.168.1.99", "ephem-tok-123");
    TEST_CHECK(cfg.getTokenForIp("192.168.1.99") == "ephem-tok-123");

    cfg.addPairedDevice("TestPhone", "192.168.1.99", "perm-tok-456");
    TEST_CHECK(cfg.getTokenForIp("192.168.1.99") == "perm-tok-456");
    TEST_CHECK(cfg.getTokenForDevice("192.168.1.150", "TestPhone") == "perm-tok-456");
    TEST_CHECK(cfg.isDeviceAuthorized("192.168.1.99", "perm-tok-456") == true);
    TEST_CHECK(cfg.isDeviceAuthorized("192.168.1.150", "perm-tok-456") == true);
    TEST_CHECK(cfg.getTokenForIp("192.168.1.150") == "perm-tok-456");
    TEST_CHECK(cfg.isDeviceAuthorized("192.168.1.150", "wrong-tok") == false);
    TEST_CHECK(cfg.isDeviceAuthorized("192.168.1.150", "") == false);

    // Проверка дедупликации DHCP-IP по имени устройства
    cfg.addPairedDevice("DhcpPhone", "192.168.1.191", "dhcp-tok-1");
    cfg.addPairedDevice("DhcpPhone", "192.168.1.107", "dhcp-tok-2");
    {
        auto paired = cfg.getPairedDevices();
        int dhcpCount = 0;
        std::string lastIp;
        for (const auto& d : paired) {
            if (d.name == "DhcpPhone") {
                dhcpCount++;
                lastIp = d.ip;
            }
        }
        TEST_CHECK(dhcpCount == 1);
        TEST_CHECK(lastIp == "192.168.1.107");
        TEST_CHECK(cfg.getTokenForIp("192.168.1.191").empty());
        TEST_CHECK(cfg.getTokenForIp("192.168.1.107") == "dhcp-tok-2");
        cfg.removePairedDevice("192.168.1.107");
    }

    cfg.syncPhoneConfig("4k", 30, 8);
    TEST_CHECK(cfg.get().phone_resolution == "4k");
    TEST_CHECK(cfg.get().phone_fps == 30);
    TEST_CHECK(cfg.get().phone_bitrate == 8);

    cfg.updateFromJson("{\"aspect_ratio_mode\":2,\"noise_gate_threshold\":0.04,\"allow_legacy_tcp\":false}");
    TEST_CHECK(cfg.get().aspect_ratio_mode == 2);
    TEST_CHECK(std::abs(cfg.get().noise_gate_threshold - 0.04f) < 0.001f);
    TEST_CHECK(cfg.get().allow_legacy_tcp == false);
    cfg.updateFromJson("{\"allow_legacy_tcp\":true}");
    TEST_CHECK(cfg.get().allow_legacy_tcp == true);

    TEST_CHECK(TcpReceiver::buildAuthHandshakePacket("abc123") == "MCAUTH abc123\n");
    TEST_CHECK(TcpReceiver::buildAuthHandshakePacket("tok\r\n1") == "MCAUTH tok1\n");
    TEST_CHECK(TcpReceiver::buildAuthHandshakePacket("").empty());
    TEST_CHECK(TcpReceiver::isLoopbackAddress("127.0.0.1"));
    TEST_CHECK(!TcpReceiver::isLoopbackAddress("192.168.1.50"));

    cfg.removePairedDevice("192.168.1.150");
    TEST_CHECK(cfg.getTokenForIp("192.168.1.150").empty());
    TEST_CHECK(cfg.isDeviceAuthorized("192.168.1.150", "perm-tok-456") == false);
}

static void testAudioDspProcessor() {
    AudioDSPProcessor dsp(48000.0f);
    dsp.setDeclicker(true);
    dsp.setEq(20.0f, -20.0f, 3.0f);

    dsp.process(nullptr, 0);

    std::vector<float> buf(64, 0.0f);
    buf[10] = 0.95f;
    dsp.process(buf.data(), buf.size());
    TEST_CHECK(buf[10] < 0.95f);

    // Проверка нейросетевого шумодава RNNoise на блоках 480 сэмплов (48 кГц)
    AudioDSPProcessor rnDsp(48000.0f);
    rnDsp.setDeclicker(false);
    rnDsp.setAgc(false);
    rnDsp.setAiNoiseSuppression(true, 1.0f);

    std::vector<float> noiseBuf(480 * 4, 0.0f);
    uint32_t seed = 1337u;
    float inRmsSq = 0.0f;
    for (size_t i = 0; i < noiseBuf.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        float s = ((static_cast<float>(seed >> 8) / 16777216.0f) * 2.0f - 1.0f) * 0.04f;
        noiseBuf[i] = s;
        inRmsSq += s * s;
    }
    for (size_t off = 0; off < noiseBuf.size(); off += 480) {
        rnDsp.process(noiseBuf.data() + off, 480);
    }
    float outRmsSq = 0.0f;
    for (size_t i = 480; i < noiseBuf.size(); ++i) {
        outRmsSq += noiseBuf[i] * noiseBuf[i];
    }
    TEST_CHECK(outRmsSq < inRmsSq * 0.5f);

    (void)Win11VirtualCamManager::isSupported();
}

static void testMuxAndSharedMemInvariants() {
    static_assert(sizeof(MFVirtualCamHeader) == 64, "MFVirtualCamHeader must keep 64-byte cross-bitness ABI");
    static_assert(sizeof(MFAudioSharedHeader) == 20, "MFAudioSharedHeader must keep 20-byte cross-bitness ABI");
    TEST_CHECK(MC_MAGIC_0 == 0x4D);
    TEST_CHECK(MC_MAGIC_1 == 0x43);
    TEST_CHECK(sizeof(MFVirtualCamHeader) == 64);
    TEST_CHECK(sizeof(MFAudioSharedHeader) == 20);

    // Verify TcpReceiver preserves H.264 codec state across P-frames (flags=0x00) and switches back on HEVC VPS
    bool streamIsHevc = true;
    const uint8_t h264Sps[] = { 0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1F };
    const uint8_t h264P[]   = { 0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x01, 0x02 };
    const uint8_t hevcVps[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01 };

    TEST_CHECK(TcpReceiver::resolveStreamCodec(0x01, true, h264Sps, sizeof(h264Sps), streamIsHevc) == false);
    TEST_CHECK(TcpReceiver::resolveStreamCodec(0x00, false, h264P, sizeof(h264P), streamIsHevc) == false);
    TEST_CHECK(TcpReceiver::resolveStreamCodec(0x03, true, hevcVps, sizeof(hevcVps), streamIsHevc) == true);
    TEST_CHECK(TcpReceiver::resolveStreamCodec(0x02, false, hevcVps, sizeof(hevcVps), streamIsHevc) == true);
}

static void testDShowI420NegotiationAndConversion() {
    const int w = 68;
    const int h = 4;
    const size_t yBytes = static_cast<size_t>(w) * h;
    const size_t chromaBytes = yBytes / 4;
    std::vector<uint8_t> nv12(yBytes + yBytes / 2);
    for (size_t i = 0; i < yBytes; ++i) nv12[i] = static_cast<uint8_t>((i * 3) & 0xFF);
    for (size_t i = 0; i < chromaBytes; ++i) {
        nv12[yBytes + i * 2] = static_cast<uint8_t>((i + 17) & 0xFF);
        nv12[yBytes + i * 2 + 1] = static_cast<uint8_t>((i + 143) & 0xFF);
    }

    std::vector<uint8_t> i420(yBytes + yBytes / 2, 0);
    ConvertNV12toI420(nv12.data(), nv12.data() + yBytes, i420.data(), w, h);

    for (size_t i = 0; i < yBytes; ++i) {
        TEST_CHECK(i420[i] == nv12[i]);
    }
    for (size_t i = 0; i < chromaBytes; ++i) {
        TEST_CHECK(i420[yBytes + i] == static_cast<uint8_t>((i + 17) & 0xFF));
        TEST_CHECK(i420[yBytes + chromaBytes + i] == static_cast<uint8_t>((i + 143) & 0xFF));
    }

    DShowCaptureFilter* filter = new DShowCaptureFilter();
    IPin* pin = nullptr;
    HRESULT hr = filter->FindPin(L"Capture", &pin);
    TEST_CHECK(SUCCEEDED(hr) && pin != nullptr);

    DShowPin* dshowPin = static_cast<DShowPin*>(pin);
    IAMStreamConfig* cfg = nullptr;
    hr = pin->QueryInterface(IID_IAMStreamConfig, reinterpret_cast<void**>(&cfg));
    TEST_CHECK(SUCCEEDED(hr) && cfg != nullptr);

    auto getCapDims = [&](int idx, GUID& outSubtype, int& outW, int& outH) {
        VIDEO_STREAM_CONFIG_CAPS scc{};
        AM_MEDIA_TYPE* pmt = nullptr;
        HRESULT capHr = cfg->GetStreamCaps(idx, &pmt, reinterpret_cast<BYTE*>(&scc));
        TEST_CHECK(capHr == S_OK && pmt != nullptr && pmt->pbFormat != nullptr);
        outSubtype = pmt->subtype;
        auto* vih = reinterpret_cast<VIDEOINFOHEADER*>(pmt->pbFormat);
        outW = vih->bmiHeader.biWidth;
        outH = abs(vih->bmiHeader.biHeight);
        CoTaskMemFree(pmt->pbFormat);
        CoTaskMemFree(pmt);
    };

    int count = 0, size = 0;
    GUID st{};
    int capW = 0, capH = 0;

    dshowPin->SetCapabilityCeilingForTest(1280);
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    TEST_CHECK(SUCCEEDED(hr));
    TEST_CHECK(count == 13);
    TEST_CHECK(size == static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS)));
    getCapDims(0, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_I420_VCAM && capW == 1280 && capH == 720);
    getCapDims(3, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_NV12 && capW == 1280 && capH == 720);
    getCapDims(6, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_YUY2 && capW == 1280 && capH == 720);
    getCapDims(9, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_RGB24 && capW == 1280 && capH == 720);
    getCapDims(11, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_RGB32 && capW == 1280 && capH == 720);

    dshowPin->SetCapabilityCeilingForTest(1920);
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    TEST_CHECK(SUCCEEDED(hr) && count == 18);
    getCapDims(0, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_I420_VCAM && capW == 1920 && capH == 1080);

    dshowPin->SetCapabilityCeilingForTest(3840);
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    TEST_CHECK(SUCCEEDED(hr) && count == 21);
    getCapDims(0, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_I420_VCAM && capW == 3840 && capH == 2160);

    AM_MEDIA_TYPE* pmtDefault = nullptr;
    hr = cfg->GetFormat(&pmtDefault);
    TEST_CHECK(SUCCEEDED(hr) && pmtDefault != nullptr);
    auto* vihDef = reinterpret_cast<VIDEOINFOHEADER*>(pmtDefault->pbFormat);
    TEST_CHECK(vihDef->bmiHeader.biWidth == 3840 && vihDef->bmiHeader.biHeight == 2160);
    CoTaskMemFree(pmtDefault->pbFormat);
    CoTaskMemFree(pmtDefault);

    VIDEO_STREAM_CONFIG_CAPS sccSel{};
    AM_MEDIA_TYPE* pmt1080 = nullptr;
    hr = cfg->GetStreamCaps(1, &pmt1080, reinterpret_cast<BYTE*>(&sccSel));
    TEST_CHECK(hr == S_OK && pmt1080 != nullptr);
    TEST_CHECK(pin->QueryAccept(pmt1080) == S_OK);
    TEST_CHECK(SUCCEEDED(cfg->SetFormat(pmt1080)));
    CoTaskMemFree(pmt1080->pbFormat);
    CoTaskMemFree(pmt1080);

    AM_MEDIA_TYPE* pmtCur = nullptr;
    hr = cfg->GetFormat(&pmtCur);
    TEST_CHECK(SUCCEEDED(hr) && pmtCur != nullptr);
    auto* vihCur = reinterpret_cast<VIDEOINFOHEADER*>(pmtCur->pbFormat);
    TEST_CHECK(vihCur->bmiHeader.biWidth == 1920 && vihCur->bmiHeader.biHeight == 1080);
    CoTaskMemFree(pmtCur->pbFormat);
    CoTaskMemFree(pmtCur);

    std::vector<uint8_t> src720(1280 * 720 * 3 / 2, 200);
    std::vector<uint8_t> dst360(640 * 360 * 3 / 2, 0);
    ScaleNV12(src720.data(), 1280, 720, dst360.data(), 640, 360);
    TEST_CHECK(dst360[0] == 200 && dst360[640 * 360 - 1] == 200 && dst360[640 * 360 + 100] == 200);

    std::vector<uint8_t> dst540(960 * 540 * 3 / 2, 0);
    ScaleNV12(src720.data(), 1280, 720, dst540.data(), 960, 540);
    TEST_CHECK(dst540[0] == 200 && dst540[960 * 540 - 1] == 200 && dst540[960 * 540 + 100] == 200);

    std::vector<uint8_t> src4k(3840ULL * 2160ULL * 3 / 2, 180);
    std::vector<uint8_t> dst1080(1920ULL * 1080ULL * 3 / 2, 0);
    ScaleNV12(src4k.data(), 3840, 2160, dst1080.data(), 1920, 1080);
    TEST_CHECK(dst1080[0] == 180 && dst1080[1920 * 1080 - 1] == 180 && dst1080[1920 * 1080 + 500] == 180);

    cfg->Release();
    pin->Release();
    filter->Release();

    // Verify VcamIdleCardRenderer produces Studio Split (VCAM + QR) frames across landscape & portrait resolutions
    {
        auto verifyIdleRes = [](uint32_t iw, uint32_t ih, bool checkQrHalf) {
            std::vector<uint8_t> idleNv12(iw * ih * 3 / 2, 0);
            std::vector<uint8_t> idleI420(iw * ih * 3 / 2, 0);
            std::vector<uint8_t> idleRgb(iw * ih * 3, 0);
            TEST_CHECK(VcamIdleCardRenderer::instance().copyNv12(idleNv12.data(), iw, ih));
            TEST_CHECK(VcamIdleCardRenderer::instance().copyI420(idleI420.data(), iw, ih));
            TEST_CHECK(VcamIdleCardRenderer::instance().copyRgb24BottomUp(idleRgb.data(), iw, ih));
            TEST_CHECK(memcmp(idleNv12.data(), idleI420.data(), static_cast<size_t>(iw) * ih) == 0);

            bool hasBrightLuma = false;
            bool hasColoredRgb = false;
            bool hasRightQrWhite = false;
            bool hasRightQrDark = false;
            for (uint32_t y = 0; y < ih; ++y) {
                for (uint32_t x = 0; x < iw; ++x) {
                    const uint8_t luma = idleNv12[static_cast<size_t>(y) * iw + x];
                    if (luma > 150) hasBrightLuma = true;
                    if (checkQrHalf && x >= iw / 2 && y >= ih / 4 && y <= (ih * 3) / 4) {
                        if (luma >= 220) hasRightQrWhite = true;
                        if (luma <= 30) hasRightQrDark = true;
                    }
                }
            }
            for (size_t i = 0; i + 2 < idleRgb.size(); i += 3) {
                if (idleRgb[i] > 150 || idleRgb[i + 1] > 150 || idleRgb[i + 2] > 150) { hasColoredRgb = true; break; }
            }
            TEST_CHECK(hasBrightLuma && hasColoredRgb);
            if (checkQrHalf) {
                TEST_CHECK(hasRightQrWhite && hasRightQrDark);
            }
        };
        verifyIdleRes(640, 360, true);
        verifyIdleRes(1280, 720, true);
        verifyIdleRes(720, 1280, false);
    }
}

static void testD3D11MotionSynthesisPipeline() {
    D3D11OpticsPipeline pipe;
    bool inited = pipe.init(1280, 720);
    TEST_CHECK(inited);

    const int inW = 1280;
    const int inH = 720;
    const size_t ySize = static_cast<size_t>(inW) * inH;
    const size_t uvSize = ySize / 2;
    std::vector<uint8_t> src1(ySize + uvSize, 128);
    std::vector<uint8_t> src2(ySize + uvSize, 128);
    memset(src1.data(), 32, ySize);
    memset(src2.data(), 32, ySize);

    for (int y = 200; y < 520; ++y) {
        memset(src1.data() + y * inW + 300, 220, 60);
        memset(src2.data() + y * inW + 308, 220, 60);
    }

    D3D11ShaderParams params{};
    params.brightness = 0.0f;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.zoom = 1.0f;
    params.canvasWidth = 1280.0f;
    params.canvasHeight = 720.0f;
    params.animAspectHalfWidth = 0.5f;

    std::vector<uint8_t> outCurr(ySize + uvSize, 0);
    std::vector<uint8_t> outInterp(ySize + uvSize, 0);
    bool didSynth = false;

    bool ok1 = pipe.processNv12ToNv12WithSynth(
        src1.data(), inW, src1.data() + ySize, inW, inW, inH,
        outCurr.data(), outInterp.data(), true, &didSynth, params
    );
    TEST_CHECK(ok1);
    TEST_CHECK(!didSynth);

    bool ok2 = pipe.processNv12ToNv12WithSynth(
        src2.data(), inW, src2.data() + ySize, inW, inW, inH,
        outCurr.data(), outInterp.data(), true, &didSynth, params
    );
    TEST_CHECK(ok2);
    TEST_CHECK(didSynth);

    uint8_t midY = outInterp[360 * inW + 334];
    TEST_CHECK(midY > 150);

    ID3D11Device* devBefore = pipe.getDevice();
    TEST_CHECK(pipe.resize(1920, 1080) && pipe.isReady());
    TEST_CHECK(pipe.getDevice() == devBefore);

    std::vector<uint8_t> out1080(1920ULL * 1080ULL * 3 / 2, 0);
    D3D11ShaderParams params1080 = params;
    params1080.canvasWidth = 1920.0f;
    params1080.canvasHeight = 1080.0f;
    TEST_CHECK(pipe.processNv12ToNv12WithSynth(
        src1.data(), inW, src1.data() + ySize, inW, inW, inH,
        out1080.data(), out1080.data(), false, &didSynth, params1080
    ));

    TEST_CHECK(pipe.resize(3840, 2160) && pipe.isReady());
    TEST_CHECK(pipe.getDevice() == devBefore);
    std::vector<uint8_t> out4k(3840ULL * 2160ULL * 3 / 2, 0);
    D3D11ShaderParams params4k = params;
    params4k.canvasWidth = 3840.0f;
    params4k.canvasHeight = 2160.0f;
    TEST_CHECK(pipe.processNv12ToNv12WithSynth(
        src1.data(), inW, src1.data() + ySize, inW, inW, inH,
        out4k.data(), out4k.data(), false, &didSynth, params4k
    ));

    TEST_CHECK(pipe.resize(1280, 720) && pipe.isReady());

    pipe.resetMotionHistory();
    pipe.cleanup();
}

static void testDriverUpdateAndVersionCheck() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmpDir = fs::temp_directory_path(ec) / L"vcn_unit_driver_swap";
    fs::remove_all(tmpDir, ec);
    fs::create_directories(tmpDir, ec);

    {
        std::ofstream fOld(tmpDir / L"VirtualCam.dll", std::ios::binary);
        fOld << "old-driver";
    }
    {
        std::ofstream fPend(tmpDir / L"VirtualCam.dll.pending", std::ios::binary);
        fPend << "new-driver";
    }
    {
        std::ofstream fOld32(tmpDir / L"VirtualCam32.dll", std::ios::binary);
        fOld32 << "old-driver32";
    }
    {
        std::ofstream fPend32(tmpDir / L"VirtualCam32.dll.pending", std::ios::binary);
        fPend32 << "new-driver32";
    }
    {
        std::ofstream fLegacy(tmpDir / L"NativeMFVirtualCam.dll", std::ios::binary);
        fLegacy << "legacy-driver";
    }
    {
        std::ofstream fGarbage(tmpDir / L"VirtualCam.dll.999.old", std::ios::binary);
        fGarbage << "stale";
    }

    TEST_CHECK(UpdateManager::applyPendingDriverAndCleanup(tmpDir));
    TEST_CHECK(!fs::exists(tmpDir / L"VirtualCam.dll.pending", ec));
    TEST_CHECK(!fs::exists(tmpDir / L"VirtualCam32.dll.pending", ec));
    TEST_CHECK(!fs::exists(tmpDir / L"NativeMFVirtualCam.dll", ec));
    TEST_CHECK(!fs::exists(tmpDir / L"VirtualCam.dll.999.old", ec));
    TEST_CHECK(fs::exists(tmpDir / L"VirtualCam.dll", ec));
    TEST_CHECK(fs::exists(tmpDir / L"VirtualCam32.dll", ec));

    {
        std::ifstream fNew(tmpDir / L"VirtualCam.dll", std::ios::binary);
        std::string content;
        std::getline(fNew, content);
        TEST_CHECK(content == "new-driver");
    }
    {
        std::ifstream fNew32(tmpDir / L"VirtualCam32.dll", std::ios::binary);
        std::string content32;
        std::getline(fNew32, content32);
        TEST_CHECK(content32 == "new-driver32");
    }
    fs::remove_all(tmpDir, ec);

    wchar_t exePath[MAX_PATH] = {};
    TEST_CHECK(GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0);
    fs::path builtDll = fs::path(exePath).parent_path() / L"VirtualCam.dll";
    TEST_CHECK(fs::exists(builtDll, ec));
    TEST_CHECK(UpdateManager::readInstalledDriverVersion(builtDll) == VIRTUALCAM_VERSION);

    fs::path builtDll32 = fs::path(exePath).parent_path() / L"VirtualCam32.dll";
    TEST_CHECK(fs::exists(builtDll32, ec));
    {
        std::ifstream pe32(builtDll32, std::ios::binary);
        TEST_CHECK(pe32.is_open());
        IMAGE_DOS_HEADER dos{};
        pe32.read(reinterpret_cast<char*>(&dos), sizeof(dos));
        TEST_CHECK(dos.e_magic == IMAGE_DOS_SIGNATURE);
        pe32.seekg(dos.e_lfanew, std::ios::beg);
        DWORD peSig = 0;
        IMAGE_FILE_HEADER fileHdr{};
        pe32.read(reinterpret_cast<char*>(&peSig), sizeof(peSig));
        pe32.read(reinterpret_cast<char*>(&fileHdr), sizeof(fileHdr));
        TEST_CHECK(peSig == IMAGE_NT_SIGNATURE);
        TEST_CHECK(fileHdr.Machine == IMAGE_FILE_MACHINE_I386);
    }
    TEST_CHECK(UpdateManager::unescapeJsonString("line1\\r\\n- \\\"test\\\"") == "line1\n- \"test\"");

    // Verify SHA-256 computation & SHA256SUMS.txt parsing
    {
        fs::path shaTmp = fs::temp_directory_path(ec) / L"vcn_sha256_test.bin";
        {
            std::ofstream f(shaTmp, std::ios::binary | std::ios::trunc);
            f.write("abc", 3);
        }
        std::string digest = UpdateManager::computeFileSha256(shaTmp);
        fs::remove(shaTmp, ec);
        TEST_CHECK(digest == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

        std::string sums =
            "deadbeef00000000000000000000000000000000000000000000000000000000  other.exe\r\n"
            "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD  installer_output/VirtualCam_Update.zip\n";
        TEST_CHECK(UpdateManager::parseSha256Sums(sums, "VirtualCam_Update.zip") ==
                   "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        TEST_CHECK(UpdateManager::parseSha256Sums(sums, "missing.zip").empty());
    }

    // Verify logger resolves outside repo root into LocalAppData/Temp
    {
        fs::path logPath = getVirtualCamLogPath();
        TEST_CHECK(logPath.filename() == L"virtualcam.log");
        logDebug("[TEST] Logger path verification");
        TEST_CHECK(fs::exists(logPath, ec));
    }

    // Verify Web UI shared core & strict TCP/Win11 controls exist next to binary (or in src/web)
    {
        fs::path binDir = fs::path(exePath).parent_path();
        fs::path webDir = fs::exists(binDir / L"web" / L"app_core.js", ec)
            ? (binDir / L"web")
            : (binDir.parent_path() / L"src" / L"web");
        auto readText = [](const fs::path& p) -> std::string {
            std::ifstream in(p, std::ios::binary);
            if (!in.is_open()) return "";
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        };
        std::string coreJs = readText(webDir / L"app_core.js");
        std::string idx2 = readText(webDir / L"index2.html");
        std::string idx3 = readText(webDir / L"index3.html");
        TEST_CHECK(coreJs.find("applyFpsAvailability") != std::string::npos);
        TEST_CHECK(coreJs.find("updateWin11VcamBadge") != std::string::npos);
        TEST_CHECK(coreJs.find("runSmartConnect") != std::string::npos);
        TEST_CHECK(idx2.find("app_core.js") != std::string::npos);
        TEST_CHECK(idx3.find("app_core.js") != std::string::npos);
        TEST_CHECK(idx2.find("runSmartConnect") != std::string::npos);
        TEST_CHECK(idx3.find("runSmartConnect") != std::string::npos);
        TEST_CHECK(idx2.find("btnWifi") == std::string::npos);
        TEST_CHECK(idx3.find("btnWifi") == std::string::npos);
        TEST_CHECK(idx2.find("strictTcpAuthToggle") != std::string::npos);
        TEST_CHECK(idx3.find("strictTcpAuthToggle") != std::string::npos);
        TEST_CHECK(idx2.find("preferredPhoneFps") != std::string::npos);
        TEST_CHECK(idx3.find("preferredPhoneFps") != std::string::npos);
    }
}

static void testStreamCryptoAes256Gcm() {
    StreamCrypto crypto;
    TEST_CHECK(crypto.initWithToken("test-pairing-token-1234567890"));
    TEST_CHECK(crypto.isReady());

    const uint8_t aad[16] = { 'M', 'C', 2, 7, 0, 0, 0, 42, 1, 2, 3, 4, 5, 6, 7, 8 };
    const std::string plain = "Hello VirtualCam AES-256-GCM!";
    std::vector<uint8_t> enc;
    TEST_CHECK(crypto.encrypt(reinterpret_cast<const uint8_t*>(plain.data()), plain.size(), aad, sizeof(aad), enc));
    TEST_CHECK(enc.size() == plain.size() + StreamCrypto::kOverhead);

    std::vector<uint8_t> dec(plain.size());
    size_t decLen = 0;
    TEST_CHECK(crypto.decrypt(enc.data(), enc.size(), aad, sizeof(aad), dec.data(), &decLen));
    TEST_CHECK(decLen == plain.size());
    TEST_CHECK(std::string(reinterpret_cast<const char*>(dec.data()), decLen) == plain);

    // Tamper 1 byte -> decryption must fail
    enc.back() ^= 0xFF;
    TEST_CHECK(!crypto.decrypt(enc.data(), enc.size(), aad, sizeof(aad), dec.data(), &decLen));
}

static void testGpuBlurAndOverlayPip() {
    const int w = 320, h = 180;
    std::vector<uint8_t> nv12(static_cast<size_t>(w) * h * 3 / 2, 128);
    // Pattern for blur verification
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            nv12[static_cast<size_t>(y) * w + x] = ((x + y) & 8) ? 220 : 40;
        }
    }

    auto& blur = GpuBackgroundBlur::instance();
    blur.setStrength(6);
    blur.setEnabled(true);
    blur.applyNv12(nv12.data(), w, h);
    blur.setEnabled(false);

    auto& ov = FrameOverlayPipCompositor::instance();
    std::vector<uint8_t> pipSrc(static_cast<size_t>(160) * 90 * 3 / 2, 200);
    ov.updateSecondaryNv12Frame(pipSrc.data(), 160, 90);
    ov.setPipEnabled(true);
    ov.setBorderEnabled(true);
    ov.setWatermarkText("VirtualCam Pro");
    ov.applyNv12(nv12.data(), w, h);
    TEST_CHECK(nv12[0] == 215); // border top-left pixel
    ov.setBrbMode(true);
    ov.applyNv12(nv12.data(), w, h);
    TEST_CHECK(nv12[0] == 16); // full black slate in BRB mode
    ov.setBrbMode(false);
    ov.setBorderEnabled(false);
    ov.setPipEnabled(false);
    ov.setWatermarkText("");
}

static void testMultiCameraLayersMainTransformAndPersistence() {
    auto& ov = FrameOverlayPipCompositor::instance();
    const int w = 320, h = 180;
    std::vector<uint8_t> canvas(static_cast<size_t>(w) * h * 3 / 2, 16);
    memset(canvas.data() + static_cast<size_t>(w) * h, 128, static_cast<size_t>(w) * h / 2);
    // Simulate a 9:16 vertical main stream in the middle [100..220)
    for (int y = 0; y < h; ++y) {
        for (int x = 100; x < 220; ++x) {
            canvas[static_cast<size_t>(y) * w + x] = 180;
        }
    }

    // 1. Main transform (move + free resize)
    ov.setMainTransform(true, 0.05f, 0.10f, 0.40f, 0.50f);
    TEST_CHECK(ov.hasMainTransform());
    ov.applyNv12(canvas.data(), w, h);
    auto mt = ov.getMainTransform();
    TEST_CHECK(mt.custom);
    TEST_CHECK(std::abs(mt.actualW - 0.40f) < 0.02f);
    TEST_CHECK(std::abs(mt.actualH - 0.50f) < 0.02f);
    // Pixel inside transformed main rect should be bright (180), pixel far right should be black (16)
    TEST_CHECK(canvas[static_cast<size_t>(40) * w + 40] == 180);
    TEST_CHECK(canvas[static_cast<size_t>(40) * w + 300] == 16);

    // 2. Multi-layer extra cameras: auto-orientation + free w/h + Z-order
    ov.addOrUpdateLayer("t_cam1", "phone", "192.168.1.191", "Phone 1", 0, 28, true);
    ov.addOrUpdateLayer("t_cam2", "pc", "usb-cam-1", "PC Webcam", 1, 28, true);
    TEST_CHECK(ov.hasActiveLayers());

    std::vector<uint8_t> src1(static_cast<size_t>(160) * 90 * 3 / 2, 210);
    std::vector<uint8_t> src2(static_cast<size_t>(160) * 90 * 3 / 2, 110);
    ov.updateLayerNv12Frame("t_cam1", src1.data(), 160, 90);
    ov.updateLayerNv12Frame("t_cam2", src2.data(), 160, 90);
    ov.setLayerAutoOrientation("t_cam1", 90);
    ov.updateLayerSettings("t_cam1", 1, -1, -1, -1, 0.50f, 0.20f, 0.30f, 0.40f);

    // Z-order: move t_cam1 above t_cam2
    TEST_CHECK(ov.moveLayerOrder("t_cam1", 1));
    auto snap = ov.getLayersSnapshot();
    TEST_CHECK(snap.size() == 2);
    TEST_CHECK(snap[0].id == "t_cam2" && snap[1].id == "t_cam1");
    TEST_CHECK(snap[1].rotation == 90);
    TEST_CHECK(snap[1].customPos && snap[1].customSize);

    ov.applyNv12(canvas.data(), w, h);
    auto snapAfter = ov.getLayersSnapshot();
    TEST_CHECK(std::abs(snapAfter[1].rectW - 0.30f) < 0.03f);
    TEST_CHECK(std::abs(snapAfter[1].rectH - 0.40f) < 0.03f);

    // Cleanup compositor state
    ov.removeLayer("t_cam1");
    ov.removeLayer("t_cam2");
    ov.setMainTransform(false, 0.0f, 0.0f, 1.0f, 1.0f);
    TEST_CHECK(!ov.hasActiveLayers());
    TEST_CHECK(!ov.hasMainTransform());

    // 2.5. Watermark transform (move + scale + reset + NV12 pixel placement)
    {
        const int wmW = 640, wmH = 360;
        std::vector<uint8_t> wmCanvas(static_cast<size_t>(wmW) * wmH * 3 / 2, 16);
        memset(wmCanvas.data() + static_cast<size_t>(wmW) * wmH, 128, static_cast<size_t>(wmW) * wmH / 2);

        ov.setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
        ov.setWatermarkText("WATERMARK");
        ov.applyNv12(wmCanvas.data(), wmW, wmH, false);
        auto wmDef = ov.getWatermarkTransform();
        TEST_CHECK(!wmDef.custom);
        TEST_CHECK(wmDef.actualW > 0.0f && wmDef.actualH > 0.0f);
        TEST_CHECK(wmDef.actualX > 0.5f && wmDef.actualY < 0.2f);

        std::fill(wmCanvas.begin(), wmCanvas.begin() + static_cast<size_t>(wmW) * wmH, 16);
        ov.setWatermarkTransform(true, 0.10f, 0.75f, 1.8f);
        ov.applyNv12(wmCanvas.data(), wmW, wmH, false);
        auto wmMoved = ov.getWatermarkTransform();
        TEST_CHECK(wmMoved.custom);
        TEST_CHECK(std::abs(wmMoved.scale - 1.8f) < 0.01f);
        TEST_CHECK(wmMoved.actualW > wmDef.actualW);
        TEST_CHECK(wmMoved.actualH > wmDef.actualH);
        TEST_CHECK(std::abs(wmMoved.actualX - 0.10f) < 0.02f);
        TEST_CHECK(std::abs(wmMoved.actualY - 0.75f) < 0.02f);

        // Verify bright pixels exist in moved bottom-left region and NOT in old top-right region
        int brightMoved = 0;
        int brightOldTopRight = 0;
        const int xStart = static_cast<int>(wmMoved.actualX * wmW);
        const int yStart = static_cast<int>(wmMoved.actualY * wmH);
        const int xEnd = (std::min)(wmW, xStart + static_cast<int>(wmMoved.actualW * wmW) + 4);
        const int yEnd = (std::min)(wmH, yStart + static_cast<int>(wmMoved.actualH * wmH) + 4);
        for (int y = yStart; y < yEnd; ++y) {
            for (int x = xStart; x < xEnd; ++x) {
                if (wmCanvas[static_cast<size_t>(y) * wmW + x] > 100) brightMoved++;
            }
        }
        for (int y = 0; y < 60; ++y) {
            for (int x = wmW - 180; x < wmW; ++x) {
                if (wmCanvas[static_cast<size_t>(y) * wmW + x] > 100) brightOldTopRight++;
            }
        }
        TEST_CHECK(brightMoved > 20);
        TEST_CHECK(brightOldTopRight == 0);

        ov.setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
        auto wmReset = ov.getWatermarkTransform();
        TEST_CHECK(!wmReset.custom && std::abs(wmReset.scale - 1.0f) < 0.01f);
        ov.setWatermarkText("");
    }

    // 3. ConfigManager serialization includes extra_cameras, main_custom_rect, bg_blur & overlays
    auto& cm = ConfigManager::instance();
    cm.setDiskSaveEnabled(false);
    cm.setBgBlurConfig(true, 7);
    cm.setOverlayConfig(true, "Studio Cam");
    cm.setWatermarkTransform(true, 0.25f, 0.65f, 1.5f);
    cm.setMainTransform(true, 0.12f, 0.08f, 0.55f, 0.70f);
    cm.setExtraCameras({ { "phone", "192.168.1.192", "Phone 2", true, 2, 30, true, 0.6f, 0.5f, true, 0.25f, 0.35f } });
    std::string serialized = cm.toPublicJson();
    TEST_CHECK(serialized.find("\"bg_blur_enabled\": true") != std::string::npos);
    TEST_CHECK(serialized.find("\"overlay_watermark\": \"Studio Cam\"") != std::string::npos);
    TEST_CHECK(serialized.find("\"overlay_wm_custom\": true") != std::string::npos);
    TEST_CHECK(serialized.find("\"overlay_wm_scale\": 1.5") != std::string::npos);
    TEST_CHECK(ConfigManager::extractBool(serialized, "overlay_wm_custom", false) == true);
    TEST_CHECK(std::abs(ConfigManager::extractFloat(serialized, "overlay_wm_x", 0.0f) - 0.25f) < 0.01f);
    TEST_CHECK(std::abs(ConfigManager::extractFloat(serialized, "overlay_wm_y", 0.0f) - 0.65f) < 0.01f);
    TEST_CHECK(std::abs(ConfigManager::extractFloat(serialized, "overlay_wm_scale", 1.0f) - 1.5f) < 0.01f);
    TEST_CHECK(serialized.find("\"main_custom_rect\": true") != std::string::npos);
    TEST_CHECK(serialized.find("\"extra_cameras\": [") != std::string::npos);
    TEST_CHECK(serialized.find("\"192.168.1.192\"") != std::string::npos);
    // Verify scientific-notation float parsing doesn't truncate 1.5e-05 to 1.5
    TEST_CHECK(std::abs(ConfigManager::extractFloat("{\"x\": 1.5e-05}", "x", 99.0f) - 0.000015f) < 1e-6f);
    cm.setExtraCameras({});
    cm.setMainTransform(false, 0.0f, 0.0f, 1.0f, 1.0f);
    cm.setBgBlurConfig(false, 4);
    cm.setOverlayConfig(false, "");
    cm.setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
}

class MockMediaSample : public IMediaSample {
public:
    MockMediaSample(long capacity) : m_buf(static_cast<size_t>(capacity), 0), m_capacity(capacity) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMediaSample) {
            *ppv = static_cast<IMediaSample*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP GetPointer(BYTE** ppBuffer) override { if (!ppBuffer) return E_POINTER; *ppBuffer = m_buf.data(); return S_OK; }
    STDMETHODIMP_(long) GetSize(void) override { return m_capacity; }
    STDMETHODIMP GetTime(REFERENCE_TIME* pTimeStart, REFERENCE_TIME* pTimeEnd) override {
        if (pTimeStart) *pTimeStart = m_tStart;
        if (pTimeEnd) *pTimeEnd = m_tEnd;
        return S_OK;
    }
    STDMETHODIMP SetTime(REFERENCE_TIME* pTimeStart, REFERENCE_TIME* pTimeEnd) override {
        if (pTimeStart) m_tStart = *pTimeStart;
        if (pTimeEnd) m_tEnd = *pTimeEnd;
        return S_OK;
    }
    STDMETHODIMP IsSyncPoint(void) override { return m_sync ? S_OK : S_FALSE; }
    STDMETHODIMP SetSyncPoint(BOOL bIsSyncPoint) override { m_sync = bIsSyncPoint; return S_OK; }
    STDMETHODIMP IsPreroll(void) override { return m_preroll ? S_OK : S_FALSE; }
    STDMETHODIMP SetPreroll(BOOL bIsPreroll) override { m_preroll = bIsPreroll; return S_OK; }
    STDMETHODIMP_(long) GetActualDataLength(void) override { return m_actual; }
    STDMETHODIMP SetActualDataLength(long lLen) override { m_actual = lLen; return S_OK; }
    STDMETHODIMP GetMediaType(AM_MEDIA_TYPE** ppMediaType) override { (void)ppMediaType; return S_FALSE; }
    STDMETHODIMP SetMediaType(AM_MEDIA_TYPE* pMediaType) override { (void)pMediaType; return S_OK; }
    STDMETHODIMP IsDiscontinuity(void) override { return S_FALSE; }
    STDMETHODIMP SetDiscontinuity(BOOL bDiscontinuity) override { (void)bDiscontinuity; return S_OK; }
    STDMETHODIMP GetMediaTime(LONGLONG* pTimeStart, LONGLONG* pTimeEnd) override { (void)pTimeStart; (void)pTimeEnd; return E_NOTIMPL; }
    STDMETHODIMP SetMediaTime(LONGLONG* pTimeStart, LONGLONG* pTimeEnd) override { (void)pTimeStart; (void)pTimeEnd; return E_NOTIMPL; }
private:
    long m_ref = 1;
    std::vector<BYTE> m_buf;
    long m_capacity = 0;
    long m_actual = 0;
    REFERENCE_TIME m_tStart = 0;
    REFERENCE_TIME m_tEnd = 0;
    BOOL m_sync = TRUE;
    BOOL m_preroll = FALSE;
};

class MockDownstreamAllocator : public IMemAllocator {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMemAllocator) {
            *ppv = static_cast<IMemAllocator*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP SetProperties(ALLOCATOR_PROPERTIES* pRequest, ALLOCATOR_PROPERTIES* pActual) override {
        if (!pRequest || !pActual) return E_POINTER;
        requestedAlign = pRequest->cbAlign;
        m_props = *pRequest;
        if (m_props.cbAlign < 1) m_props.cbAlign = 1;
        if (m_props.cBuffers < 1) m_props.cBuffers = 1;
        *pActual = m_props;
        return S_OK;
    }
    STDMETHODIMP GetProperties(ALLOCATOR_PROPERTIES* pProps) override {
        if (!pProps) return E_POINTER;
        *pProps = m_props;
        return S_OK;
    }
    STDMETHODIMP Commit() override { m_committed = true; return S_OK; }
    STDMETHODIMP Decommit() override { m_committed = false; decommitCount++; return S_OK; }
    STDMETHODIMP GetBuffer(IMediaSample** ppBuffer, REFERENCE_TIME*, REFERENCE_TIME*, DWORD) override {
        if (!ppBuffer) return E_POINTER;
        if (!m_committed) return VFW_E_NOT_COMMITTED;
        *ppBuffer = new MockMediaSample(m_props.cbBuffer);
        return S_OK;
    }
    STDMETHODIMP ReleaseBuffer(IMediaSample* pBuffer) override {
        if (pBuffer) pBuffer->Release();
        return S_OK;
    }
    long requestedAlign = -1;
    std::atomic<int> decommitCount{ 0 };
private:
    long m_ref = 1;
    ALLOCATOR_PROPERTIES m_props{};
    std::atomic<bool> m_committed{ false };
};

class MockDownstreamPin : public IPin, public IMemInputPin {
public:
    MockDownstreamPin(MockDownstreamAllocator* alloc) : m_alloc(alloc) {
        if (m_alloc) m_alloc->AddRef();
        m_flushEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~MockDownstreamPin() {
        if (m_alloc) m_alloc->Release();
        if (m_flushEvt) CloseHandle(m_flushEvt);
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPin) {
            *ppv = static_cast<IPin*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IMemInputPin) {
            *ppv = static_cast<IMemInputPin*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP Connect(IPin*, const AM_MEDIA_TYPE*) override { return E_NOTIMPL; }
    STDMETHODIMP ReceiveConnection(IPin*, const AM_MEDIA_TYPE* pmt) override {
        if (!pmt) return E_POINTER;
        lastSubtype = pmt->subtype;
        return S_OK;
    }
    STDMETHODIMP Disconnect() override { return S_OK; }
    STDMETHODIMP ConnectedTo(IPin** pPin) override { (void)pPin; return VFW_E_NOT_CONNECTED; }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryPinInfo(PIN_INFO*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir) override { if (!pPinDir) return E_POINTER; *pPinDir = PINDIR_INPUT; return S_OK; }
    STDMETHODIMP QueryId(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE*) override { return S_OK; }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes**) override { return E_NOTIMPL; }
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override {
        beginFlushCount++;
        m_flushing = true;
        if (m_flushEvt) SetEvent(m_flushEvt);
        return S_OK;
    }
    STDMETHODIMP EndFlush() override {
        endFlushCount++;
        m_flushing = false;
        if (m_flushEvt) ResetEvent(m_flushEvt);
        return S_OK;
    }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    STDMETHODIMP GetAllocator(IMemAllocator** ppAllocator) override {
        if (!ppAllocator || !m_alloc) return E_POINTER;
        *ppAllocator = m_alloc;
        m_alloc->AddRef();
        return S_OK;
    }
    STDMETHODIMP NotifyAllocator(IMemAllocator*, BOOL) override { return S_OK; }
    STDMETHODIMP GetAllocatorRequirements(ALLOCATOR_PROPERTIES*) override { return E_NOTIMPL; }
    STDMETHODIMP Receive(IMediaSample* pSample) override {
        receiveCount++;
        if (blockOnReceive && !m_flushing.load() && m_flushEvt) {
            WaitForSingleObject(m_flushEvt, 3000);
            return m_flushing.load() ? S_FALSE : S_OK;
        }
        (void)pSample;
        return S_OK;
    }
    STDMETHODIMP ReceiveMultiple(IMediaSample** pSamples, long nSamples, long* nSamplesProcessed) override {
        (void)pSamples; (void)nSamples;
        if (nSamplesProcessed) *nSamplesProcessed = 0;
        return S_OK;
    }
    STDMETHODIMP ReceiveCanBlock() override { return S_OK; }

    GUID lastSubtype{};
    std::atomic<int> beginFlushCount{ 0 };
    std::atomic<int> endFlushCount{ 0 };
    std::atomic<int> receiveCount{ 0 };
    bool blockOnReceive = false;
private:
    long m_ref = 1;
    MockDownstreamAllocator* m_alloc = nullptr;
    HANDLE m_flushEvt = nullptr;
    std::atomic<bool> m_flushing{ false };
};

static void testDShowHardeningAndWin11Mf() {
    // 1. Pixel conversions: YUY2 and RGB32
    {
        const int w = 32, h = 4;
        std::vector<uint8_t> nv12(static_cast<size_t>(w) * h * 3 / 2, 0);
        for (int i = 0; i < w * h; ++i) nv12[i] = 180;
        for (int i = 0; i < (w * h) / 4; ++i) {
            nv12[w * h + i * 2] = 64;
            nv12[w * h + i * 2 + 1] = 200;
        }
        std::vector<uint8_t> yuy2(static_cast<size_t>(w) * h * 2, 0);
        ConvertNV12toYUY2(nv12.data(), nv12.data() + w * h, yuy2.data(), w, h);
        TEST_CHECK(yuy2[0] == 180 && yuy2[1] == 64 && yuy2[2] == 180 && yuy2[3] == 200);

        std::vector<uint8_t> rgb32(static_cast<size_t>(w) * h * 4, 0);
        ConvertNV12toRGB32(nv12.data(), nv12.data() + w * h, rgb32.data(), w, h);
        TEST_CHECK(rgb32[3] == 255);
        TEST_CHECK(rgb32[2] > rgb32[0]); // high V (200) -> reddish
    }

    const std::string testShmName = "Local\\MFVirtualCam_TestSHM_" + std::to_string(GetCurrentProcessId());
    const std::string testEvtName = "Local\\MFVirtualCam_TestEVT_" + std::to_string(GetCurrentProcessId());

    // 2. Portrait SHM ceiling (720x1280 -> longEdge 1280)
    {
        MfVirtualCamWriter writer;
        TEST_CHECK(writer.start(720, 1280, 30, testShmName.c_str(), testEvtName.c_str()));
        DShowCaptureFilter* f = new DShowCaptureFilter();
        IPin* p = nullptr;
        TEST_CHECK(SUCCEEDED(f->FindPin(L"Capture", &p)));
        auto* dpin = static_cast<DShowPin*>(p);
        dpin->SetSharedMemNamesForTest(testShmName.c_str(), testEvtName.c_str());
        TEST_CHECK(dpin->GetActiveMaxWidth() == 1280);
        p->Release();
        f->Release();
        writer.stop();
    }

    // 2b. Writer self-heals SHM header dimensions/strides if externally corrupted
    {
        MfVirtualCamWriter writer;
        TEST_CHECK(writer.start(1920, 1080, 30, testShmName.c_str(), testEvtName.c_str()));

        HANDLE hMap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, testShmName.c_str());
        TEST_CHECK(hMap != nullptr);
        uint8_t* pBuf = static_cast<uint8_t*>(MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, 0));
        TEST_CHECK(pBuf != nullptr);
        auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(pBuf);

        // Simulate external clobbering to 720x1280
        hdr->width = 720;
        hdr->height = 1280;
        hdr->strideY = 720;
        hdr->strideUV = 720;
        hdr->frameSize = 720U * 1280U * 3U / 2U;

        const size_t expectedFrameSize = 1920ULL * 1080ULL * 3 / 2;
        std::vector<uint8_t> frame1080(expectedFrameSize, 16);
        memset(frame1080.data() + 1920ULL * 1080ULL, 128, 1920ULL * 1080ULL / 2);

        writer.writeFrameNV12(frame1080.data());

        TEST_CHECK(hdr->magic == 0x4D465643);
        TEST_CHECK(hdr->width == 1920);
        TEST_CHECK(hdr->height == 1080);
        TEST_CHECK(hdr->strideY == 1920);
        TEST_CHECK(hdr->strideUV == 1920);
        TEST_CHECK(hdr->frameSize == expectedFrameSize);
        TEST_CHECK(pBuf[sizeof(MFVirtualCamHeader) + 1920ULL * 1080ULL] == 128);

        UnmapViewOfFile(pBuf);
        CloseHandle(hMap);
        writer.stop();
    }

    // 3. Connect (VIDEOINFOHEADER2, partial subtype, invalid subtype), SetFormat while connected-stopped, Flush on Stop
    {
        DShowCaptureFilter* filter = new DShowCaptureFilter();
        IPin* pin = nullptr;
        TEST_CHECK(SUCCEEDED(filter->FindPin(L"Capture", &pin)));
        auto* dpin = static_cast<DShowPin*>(pin);
        dpin->SetSharedMemNamesForTest(testShmName.c_str(), testEvtName.c_str());
        IAMStreamConfig* cfg = nullptr;
        TEST_CHECK(SUCCEEDED(pin->QueryInterface(IID_IAMStreamConfig, reinterpret_cast<void**>(&cfg))));

        auto* alloc = new MockDownstreamAllocator();
        auto* dsPin = new MockDownstreamPin(alloc);

        // Reject unsupported subtype
        AM_MEDIA_TYPE badMt{};
        badMt.majortype = MEDIATYPE_Video;
        badMt.subtype = { 0x12345678, 0x1111, 0x2222, { 1,2,3,4,5,6,7,8 } };
        badMt.formattype = FORMAT_None;
        TEST_CHECK(pin->Connect(dsPin, &badMt) == VFW_E_TYPE_NOT_ACCEPTED);

        // Partial AM_MEDIA_TYPE (subtype == GUID_NULL) with VIDEOINFOHEADER2
        VIDEOINFOHEADER2 vih2{};
        vih2.AvgTimePerFrame = 333333;
        vih2.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        vih2.bmiHeader.biWidth = 640;
        vih2.bmiHeader.biHeight = 360;
        AM_MEDIA_TYPE partialMt{};
        partialMt.majortype = MEDIATYPE_Video;
        partialMt.subtype = GUID_NULL;
        partialMt.formattype = FORMAT_VideoInfo2;
        partialMt.cbFormat = sizeof(vih2);
        partialMt.pbFormat = reinterpret_cast<BYTE*>(&vih2);
        TEST_CHECK(SUCCEEDED(pin->Connect(dsPin, &partialMt)));
        TEST_CHECK(alloc->requestedAlign == 1);

        // SetFormat succeeds when connected-and-stopped
        AM_MEDIA_TYPE yuy2Mt{};
        dpin->FillMediaTypeSpec(&yuy2Mt, 640, 360, 333333, 2);
        TEST_CHECK(SUCCEEDED(cfg->SetFormat(&yuy2Mt)));
        CoTaskMemFree(yuy2Mt.pbFormat);

        // Pause -> GetState returns VFW_S_CANT_CUE
        TEST_CHECK(SUCCEEDED(filter->Pause()));
        FILTER_STATE st{};
        TEST_CHECK(filter->GetState(0, &st) == VFW_S_CANT_CUE && st == State_Paused);

        // Run with blocking Receive -> Stop must unblock via BeginFlush/EndFlush without deadlock
        dsPin->blockOnReceive = true;
        TEST_CHECK(SUCCEEDED(filter->Run(0)));
        for (int i = 0; i < 100 && dsPin->receiveCount.load() == 0; ++i) {
            Sleep(10);
        }
        TEST_CHECK(dsPin->receiveCount.load() >= 1);
        TEST_CHECK(SUCCEEDED(filter->Stop()));
        TEST_CHECK(dsPin->beginFlushCount.load() >= 1);
        TEST_CHECK(dsPin->endFlushCount.load() >= 1);

        pin->Disconnect();
        cfg->Release();
        pin->Release();
        filter->Release();
        dsPin->Release();
        alloc->Release();
    }

    // 4. Load built VirtualCam.dll and verify COM factories & Windows 11 MF MediaSourceEx pipeline
    {
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HRESULT hrMf = MFStartup(MF_VERSION);
        TEST_CHECK(SUCCEEDED(hrMf));

        wchar_t exePath[MAX_PATH] = {};
        TEST_CHECK(GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0);
        std::filesystem::path dllPath = std::filesystem::path(exePath).parent_path() / L"VirtualCam.dll";
        HMODULE hMod = LoadLibraryW(dllPath.c_str());
        TEST_CHECK(hMod != nullptr);

        using DllGetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
        auto fnGetClassObject = reinterpret_cast<DllGetClassObjectFn>(GetProcAddress(hMod, "DllGetClassObject"));
        TEST_CHECK(fnGetClassObject != nullptr);

        // DirectShow CLSID -> IBaseFilter
        {
            Microsoft::WRL::ComPtr<IClassFactory> dsFactory;
            TEST_CHECK(SUCCEEDED(fnGetClassObject(CLSID_NativeVirtualCam, IID_PPV_ARGS(&dsFactory))));
            Microsoft::WRL::ComPtr<IBaseFilter> dsFilter;
            TEST_CHECK(SUCCEEDED(dsFactory->CreateInstance(nullptr, IID_PPV_ARGS(&dsFilter))));
        }

        // Win11 MF CLSID -> IMFActivate -> IMFMediaSourceEx -> IMFMediaStream2 -> RequestSample
        {
            Microsoft::WRL::ComPtr<IClassFactory> mfFactory;
            TEST_CHECK(SUCCEEDED(fnGetClassObject(CLSID_Win11MFVirtualCam, IID_PPV_ARGS(&mfFactory))));

            Microsoft::WRL::ComPtr<IMFActivate> activate;
            TEST_CHECK(SUCCEEDED(mfFactory->CreateInstance(nullptr, IID_PPV_ARGS(&activate))));
            Microsoft::WRL::ComPtr<IMFAttributes> activateAttrs;
            TEST_CHECK(SUCCEEDED(activate.As(&activateAttrs)));

            Microsoft::WRL::ComPtr<IMFMediaSourceEx> sourceEx;
            TEST_CHECK(SUCCEEDED(activate->ActivateObject(IID_PPV_ARGS(&sourceEx))));
            Microsoft::WRL::ComPtr<IMFMediaSource> baseSource;
            TEST_CHECK(SUCCEEDED(sourceEx.As(&baseSource)));
            Microsoft::WRL::ComPtr<IMFMediaEventGenerator> sourceEvGen;
            TEST_CHECK(SUCCEEDED(sourceEx.As(&sourceEvGen)));

            Microsoft::WRL::ComPtr<IKsControl> ksCtrl;
            TEST_CHECK(SUCCEEDED(sourceEx.As(&ksCtrl)));
            Microsoft::WRL::ComPtr<IMFGetService> getSvc;
            TEST_CHECK(SUCCEEDED(sourceEx.As(&getSvc)));

            Microsoft::WRL::ComPtr<IMFAttributes> srcAttrs;
            TEST_CHECK(SUCCEEDED(sourceEx->GetSourceAttributes(&srcAttrs)));

            Microsoft::WRL::ComPtr<IMFAttributes> streamAttrs;
            TEST_CHECK(SUCCEEDED(sourceEx->GetStreamAttributes(0, &streamAttrs)));
            UINT32 sharedFlag = 0, fsTypes = 0;
            GUID catGuid{};
            TEST_CHECK(SUCCEEDED(streamAttrs->GetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, &sharedFlag)) && sharedFlag == 1);
            TEST_CHECK(SUCCEEDED(streamAttrs->GetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, &catGuid)) && catGuid == PINNAME_VIDEO_CAPTURE);
            TEST_CHECK(SUCCEEDED(streamAttrs->GetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, &fsTypes)) && fsTypes == MFFrameSourceTypes_Color);

            Microsoft::WRL::ComPtr<IMFPresentationDescriptor> pd;
            TEST_CHECK(SUCCEEDED(sourceEx->CreatePresentationDescriptor(&pd)));
            BOOL selected = FALSE;
            Microsoft::WRL::ComPtr<IMFStreamDescriptor> sd;
            TEST_CHECK(SUCCEEDED(pd->GetStreamDescriptorByIndex(0, &selected, &sd)) && selected);
            Microsoft::WRL::ComPtr<IMFMediaTypeHandler> typeHandler;
            TEST_CHECK(SUCCEEDED(sd->GetMediaTypeHandler(&typeHandler)));

            // Select 640x360 media type (last in list) and verify Start honors it
            DWORD typeCount = 0;
            TEST_CHECK(SUCCEEDED(typeHandler->GetMediaTypeCount(&typeCount)) && typeCount >= 5);
            Microsoft::WRL::ComPtr<IMFMediaType> type360;
            TEST_CHECK(SUCCEEDED(typeHandler->GetMediaTypeByIndex(4, &type360)));
            TEST_CHECK(SUCCEEDED(typeHandler->SetCurrentMediaType(type360.Get())));

            TEST_CHECK(SUCCEEDED(sourceEx->Start(pd.Get(), nullptr, nullptr)));

            Microsoft::WRL::ComPtr<IMFMediaStream> stream;
            bool gotStream = false;
            for (int i = 0; i < 10; ++i) {
                Microsoft::WRL::ComPtr<IMFMediaEvent> evt;
                TEST_CHECK(SUCCEEDED(sourceEx->GetEvent(0, &evt)));
                MediaEventType met = MEUnknown;
                TEST_CHECK(SUCCEEDED(evt->GetType(&met)));
                if (met == MENewStream || met == MEUpdatedStream) {
                    PROPVARIANT val{};
                    PropVariantInit(&val);
                    if (SUCCEEDED(evt->GetValue(&val)) && val.vt == VT_UNKNOWN && val.punkVal) {
                        gotStream = SUCCEEDED(val.punkVal->QueryInterface(IID_PPV_ARGS(&stream)));
                    }
                    PropVariantClear(&val);
                    if (gotStream) break;
                }
            }
            TEST_CHECK(gotStream && stream != nullptr);
            Microsoft::WRL::ComPtr<IMFMediaStream2> stream2;
            TEST_CHECK(SUCCEEDED(stream.As(&stream2)));
            Microsoft::WRL::ComPtr<IKsControl> streamKs;
            TEST_CHECK(SUCCEEDED(stream.As(&streamKs)));

            TEST_CHECK(SUCCEEDED(stream->RequestSample(nullptr)));
            bool gotSample = false;
            for (int i = 0; i < 10; ++i) {
                Microsoft::WRL::ComPtr<IMFMediaEvent> evt;
                TEST_CHECK(SUCCEEDED(stream->GetEvent(0, &evt)));
                MediaEventType met = MEUnknown;
                TEST_CHECK(SUCCEEDED(evt->GetType(&met)));
                if (met == MEMediaSample) {
                    PROPVARIANT val{};
                    PropVariantInit(&val);
                    if (SUCCEEDED(evt->GetValue(&val)) && val.vt == VT_UNKNOWN && val.punkVal) {
                        Microsoft::WRL::ComPtr<IMFSample> sample;
                        if (SUCCEEDED(val.punkVal->QueryInterface(IID_PPV_ARGS(&sample))) && sample) {
                            DWORD totalLen = 0;
                            TEST_CHECK(SUCCEEDED(sample->GetTotalLength(&totalLen)));
                            TEST_CHECK(totalLen == 640u * 360u * 3u / 2u);
                            gotSample = true;
                        }
                    }
                    PropVariantClear(&val);
                    if (gotSample) break;
                }
            }
            TEST_CHECK(gotSample);

            TEST_CHECK(SUCCEEDED(sourceEx->Stop()));
            TEST_CHECK(SUCCEEDED(activate->ShutdownObject()));
        }

        FreeLibrary(hMod);
        MFShutdown();
        if (SUCCEEDED(hrCo)) CoUninitialize();
    }
}

int main() {
    std::cout << "[1] testConfigJsonAndEscaping...\n" << std::flush;
    testConfigJsonAndEscaping();
    std::cout << "[2] testConfigAuthTokens...\n" << std::flush;
    testConfigAuthTokens();
    std::cout << "[3] testAudioDspProcessor...\n" << std::flush;
    testAudioDspProcessor();
    std::cout << "[4] testMuxAndSharedMemInvariants...\n" << std::flush;
    testMuxAndSharedMemInvariants();
    std::cout << "[5] testDShowI420NegotiationAndConversion...\n" << std::flush;
    testDShowI420NegotiationAndConversion();
    std::cout << "[6] testD3D11MotionSynthesisPipeline...\n" << std::flush;
    testD3D11MotionSynthesisPipeline();
    std::cout << "[7] testDriverUpdateAndVersionCheck...\n" << std::flush;
    testDriverUpdateAndVersionCheck();
    std::cout << "[8] testStreamCryptoAes256Gcm...\n" << std::flush;
    testStreamCryptoAes256Gcm();
    std::cout << "[9] testGpuBlurAndOverlayPip...\n" << std::flush;
    testGpuBlurAndOverlayPip();
    std::cout << "[10] testMultiCameraLayersMainTransformAndPersistence...\n" << std::flush;
    testMultiCameraLayersMainTransformAndPersistence();
    std::cout << "[11] testDShowHardeningAndWin11Mf...\n" << std::flush;
    testDShowHardeningAndWin11Mf();
    std::cout << "[OK] All VirtualCamTests passed.\n";
    return 0;
}
