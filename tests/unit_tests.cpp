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
#include "d3d11_optics_pipeline.hpp"
#include "dshow_cam.hpp"
#include "update_manager.hpp"
#include "debug_logger.hpp"
#include "tcp_receiver.hpp"
#include "vcam_idle_card.hpp"
#include "win11_vcam.hpp"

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
    TEST_CHECK(MC_MAGIC_0 == 0x4D);
    TEST_CHECK(MC_MAGIC_1 == 0x43);
    TEST_CHECK(sizeof(MFVirtualCamHeader) > 0);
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
    TEST_CHECK(count == 8);
    TEST_CHECK(size == static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS)));
    getCapDims(0, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_I420_VCAM && capW == 1280 && capH == 720);
    getCapDims(3, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_NV12 && capW == 1280 && capH == 720);
    getCapDims(6, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_RGB24 && capW == 1280 && capH == 720);

    dshowPin->SetCapabilityCeilingForTest(1920);
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    TEST_CHECK(SUCCEEDED(hr) && count == 11);
    getCapDims(0, st, capW, capH);
    TEST_CHECK(st == MEDIASUBTYPE_I420_VCAM && capW == 1920 && capH == 1080);

    dshowPin->SetCapabilityCeilingForTest(3840);
    hr = cfg->GetNumberOfCapabilities(&count, &size);
    TEST_CHECK(SUCCEEDED(hr) && count == 13);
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
        std::ofstream fLegacy(tmpDir / L"NativeMFVirtualCam.dll", std::ios::binary);
        fLegacy << "legacy-driver";
    }
    {
        std::ofstream fGarbage(tmpDir / L"VirtualCam.dll.999.old", std::ios::binary);
        fGarbage << "stale";
    }

    TEST_CHECK(UpdateManager::applyPendingDriverAndCleanup(tmpDir));
    TEST_CHECK(!fs::exists(tmpDir / L"VirtualCam.dll.pending", ec));
    TEST_CHECK(!fs::exists(tmpDir / L"NativeMFVirtualCam.dll", ec));
    TEST_CHECK(!fs::exists(tmpDir / L"VirtualCam.dll.999.old", ec));
    TEST_CHECK(fs::exists(tmpDir / L"VirtualCam.dll", ec));

    {
        std::ifstream fNew(tmpDir / L"VirtualCam.dll", std::ios::binary);
        std::string content;
        std::getline(fNew, content);
        TEST_CHECK(content == "new-driver");
    }
    fs::remove_all(tmpDir, ec);

    wchar_t exePath[MAX_PATH] = {};
    TEST_CHECK(GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0);
    fs::path builtDll = fs::path(exePath).parent_path() / L"VirtualCam.dll";
    TEST_CHECK(fs::exists(builtDll, ec));
    TEST_CHECK(UpdateManager::readInstalledDriverVersion(builtDll) == VIRTUALCAM_VERSION);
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
    std::cout << "[OK] All VirtualCamTests passed.\n";
    return 0;
}
