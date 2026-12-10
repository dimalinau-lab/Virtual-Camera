#ifndef CPPHTTPLIB_NO_OPENSSL
#define CPPHTTPLIB_NO_OPENSSL
#endif

#include "httplib.h"
#include "http_server.hpp"
#include "udp_discovery.hpp"
#include "studio_optics.hpp"
#include "gpu_bg_blur.hpp"
#include "frame_overlay_pip.hpp"
#include "secondary_cam_capture.hpp"
#include "config_manager.hpp"
#include "gui_window.hpp"
#include "update_manager.hpp"
#include "win11_vcam.hpp"
#include "app_state.hpp"
#include "audio_receiver.hpp"
#include "network_helper.hpp"
#include "adb_helper.hpp"
#include <iostream>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <unordered_map>
#include <ws2tcpip.h>
#include <bcrypt.h>

static inline std::string getPhoneHost() {
    std::lock_guard<std::mutex> lock(g_app.targetMutex);
    if (g_targetMode == "usb" || g_targetIp.empty()) {
        return "127.0.0.1";
    }
    return g_targetIp;
}

static inline bool isValidIPv4(const std::string& ip) {
    if (ip.empty() || ip.size() > 15) return false;
    struct in_addr addr{};
    return inet_pton(AF_INET, ip.c_str(), &addr) == 1;
}

static inline bool isPrivateLanIPv4(const std::string& ip) {
    struct in_addr addr{};
    if (ip.empty() || ip.size() > 15 || inet_pton(AF_INET, ip.c_str(), &addr) != 1) return false;
    const uint32_t h = ntohl(addr.s_addr);
    const uint8_t b0 = static_cast<uint8_t>((h >> 24) & 0xFF);
    const uint8_t b1 = static_cast<uint8_t>((h >> 16) & 0xFF);
    if (b0 == 10) return true;                          // 10.0.0.0/8
    if (b0 == 172 && b1 >= 16 && b1 <= 31) return true; // 172.16.0.0/12
    if (b0 == 192 && b1 == 168) return true;            // 192.168.0.0/16
    return false;
}

static inline std::string generateLocalSessionToken() {
    uint8_t raw[24] = {};
    if (BCryptGenRandom(nullptr, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        uint64_t seed = GetTickCount64() ^ (static_cast<uint64_t>(GetCurrentProcessId()) << 32);
        for (size_t i = 0; i < sizeof(raw); ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            raw[i] = static_cast<uint8_t>(seed & 0xFF);
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(raw) * 2);
    for (uint8_t b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

static inline bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

static inline httplib::Headers makePhoneAuthHeaders(const std::string& phoneHost) {
    httplib::Headers hdrs;
    std::string tok = ConfigManager::instance().getTokenForIp(phoneHost);
    if (!tok.empty()) {
        hdrs.emplace("X-Auth-Token", tok);
    }
    return hdrs;
}

static inline std::pair<bool, std::string> sendPhoneZoomRatio(float ratioVal) {
    if (!std::isfinite(ratioVal)) ratioVal = 1.0f;
    const float clamped = (std::clamp)(ratioVal, 0.5f, 100.0f);
    std::ostringstream ratioFmt;
    ratioFmt << clamped;
    const std::string safeRatio = ratioFmt.str();

    if (!g_isStreamActive.load()) {
        return { true, "{\"status\":\"ok\",\"zoom\":" + safeRatio + "}" };
    }
    std::string phoneHost = getPhoneHost();
    httplib::Client cli("http://" + phoneHost + ":8080");
    cli.set_connection_timeout(1, 500000);
    cli.set_read_timeout(1, 500000);

    std::string body = "{\"action\":\"set_zoom\",\"ratio\":" + safeRatio + "}";
    auto pRes = cli.Post("/api/action", makePhoneAuthHeaders(phoneHost), body, "application/json");
    if (pRes) {
        return { true, pRes->body };
    }
    return { false, "{\"status\":\"ok\",\"zoom\":" + safeRatio + "}" };
}

static inline void updateLiveStatusFromPhoneJson(const std::string& body) {
    if (body.empty()) return;
    if (body.find("\"camera\":\"front\"") != std::string::npos) {
        g_isFrontCamera = true;
    } else if (body.find("\"camera\":\"back\"") != std::string::npos) {
        g_isFrontCamera = false;
    }

    size_t oPos = body.find("\"orient\":");
    if (oPos != std::string::npos) {
        int orientVal = std::atoi(body.c_str() + oPos + 9);
        g_streamOrientation.store(orientVal);
        bool isLand = (orientVal == 0 || orientVal == 180);
        g_isLandscapeMode.store(isLand);
    } else if (body.find("\"orientation\":\"vertical\"") != std::string::npos) {
        g_streamOrientation.store(90);
        g_isLandscapeMode.store(false);
    } else if (body.find("\"orientation\":\"horizontal\"") != std::string::npos) {
        g_streamOrientation.store(0);
        g_isLandscapeMode.store(true);
    }

    size_t maxFpsPos = body.find("\"max_fps\":");
    if (maxFpsPos != std::string::npos) {
        int maxFps = std::atoi(body.c_str() + maxFpsPos + 10);
        if (maxFps > 0) g_phoneMaxFps.store(maxFps);
    }

    size_t fpsPos = body.find("\"fps\":");
    if (fpsPos == std::string::npos) {
        fpsPos = body.find("\"current_fps\":");
        if (fpsPos != std::string::npos) fpsPos += 8;
    }
    if (fpsPos != std::string::npos) {
        int streamFps = std::atoi(body.c_str() + fpsPos + 6);
        // Не понижаем целевой FPS пользователя (например 60) из-за временного переключения на 30 FPS aux-сенсор
        if (streamFps >= 60 && g_currentFps.load() < 60) {
            g_currentFps.store(streamFps);
            g_fpsChanged.store(true);
        }
    }
}

static inline void syncPhoneConfigOnConnect(const std::string& phoneHost) {
    if (phoneHost.empty()) return;
    std::thread([phoneHost]() {
        try {
            AppConfig cfg = ConfigManager::instance().get();
            std::string resStr = cfg.phone_resolution.empty() ? "1080p" : cfg.phone_resolution;
            int fps = (cfg.phone_fps > 0) ? cfg.phone_fps : 30;
            int bitrateMbps = (std::clamp)(cfg.phone_bitrate, 1, 12);
            int bitrateBps = bitrateMbps * 1000000;

            httplib::Client cli("http://" + phoneHost + ":8080");
            cli.set_connection_timeout(1, 0);
            cli.set_read_timeout(1, 500000);
            auto hdrs = makePhoneAuthHeaders(phoneHost);
            std::string path = "/api/config?resolution=" + resStr + "&fps=" + std::to_string(fps) + "&bitrate=" + std::to_string(bitrateBps);
            std::string body = "{\"resolution\":\"" + ConfigManager::escapeJsonString(resStr) +
                               "\",\"fps\":" + std::to_string(fps) +
                               ",\"bitrate\":" + std::to_string(bitrateBps) + "}";
            cli.Post(path, hdrs, body, "application/json");
            auto stRes = cli.Get("/api/status", hdrs);
            if (stRes && stRes->status == 200) {
                updateLiveStatusFromPhoneJson(stRes->body);
            }
        } catch (...) {}
    }).detach();
}

static inline bool isLocalOrigin(const std::string& origin) {
    if (origin.empty()) return false;
    return origin == "http://127.0.0.1:8000" ||
           origin == "http://localhost:8000" ||
           origin == "https://127.0.0.1:8000" ||
           origin == "https://localhost:8000";
}

static std::filesystem::path getConfigFilePath() {
    char exePath[MAX_PATH];
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    return std::filesystem::path(exePath).parent_path() / "config.json";
}

HttpServer::HttpServer() {
    m_jpegCodec = nullptr;
    m_pkt = nullptr;
}

HttpServer::~HttpServer() {
    stop();
    if (m_swsRgbaToYuv) {
        sws_freeContext(m_swsRgbaToYuv);
        m_swsRgbaToYuv = nullptr;
    }
    if (m_swsNv12ToYuv) {
        sws_freeContext(m_swsNv12ToYuv);
        m_swsNv12ToYuv = nullptr;
    }
    if (m_pkt) {
        av_packet_free(&m_pkt);
    }
    if (m_yuvFrame) {
        if (m_yuvFrame->data[0]) {
            av_freep(&m_yuvFrame->data[0]);
        }
        av_frame_free(&m_yuvFrame);
    }
    if (m_jpegCtx) {
        avcodec_free_context(&m_jpegCtx);
    }
}

bool HttpServer::encodeJpeg(const uint8_t* rgbaData, int width, int height, std::vector<uint8_t>& outJpeg) {
    if (!rgbaData || width <= 0 || height <= 0 || !m_jpegCodec || !m_pkt) return false;

    std::lock_guard<std::mutex> lock(m_jpegMutex);

    int targetFps = g_currentFps.load();
    if (targetFps <= 0) targetFps = 30;

    int previewWidth = (width > height) ? 854 : 480;
    int previewHeight = (width > height) ? 480 : 854;
    previewWidth &= ~1;
    previewHeight &= ~1;

    if (!m_jpegCtx || m_jpegCtx->width != previewWidth || m_jpegCtx->height != previewHeight) {
        if (m_jpegCtx) {
            avcodec_free_context(&m_jpegCtx);
            m_jpegCtx = nullptr;
        }

        m_jpegCtx = avcodec_alloc_context3(m_jpegCodec);
        if (!m_jpegCtx) return false;

        m_jpegCtx->bit_rate = 1500000;
        m_jpegCtx->width = previewWidth;
        m_jpegCtx->height = previewHeight;
        m_jpegCtx->time_base = AVRational{ 1, 30 };
        m_jpegCtx->framerate = AVRational{ 30, 1 };
        m_jpegCtx->pix_fmt = AV_PIX_FMT_YUVJ420P;
        m_jpegCtx->color_range = AVCOL_RANGE_JPEG;
        m_jpegCtx->flags |= AV_CODEC_FLAG_QSCALE;
        m_jpegCtx->global_quality = FF_QP2LAMBDA * 8;

        if (avcodec_open2(m_jpegCtx, m_jpegCodec, nullptr) < 0) {
            avcodec_free_context(&m_jpegCtx);
            return false;
        }

        if (m_yuvFrame) {
            if (m_yuvFrame->data[0]) av_freep(&m_yuvFrame->data[0]);
            av_frame_free(&m_yuvFrame);
        }

        m_yuvFrame = av_frame_alloc();
        m_yuvFrame->format = m_jpegCtx->pix_fmt;
        m_yuvFrame->color_range = AVCOL_RANGE_JPEG;
        m_yuvFrame->width = previewWidth;
        m_yuvFrame->height = previewHeight;
        av_image_alloc(m_yuvFrame->data, m_yuvFrame->linesize, previewWidth, previewHeight, m_jpegCtx->pix_fmt, 32);

        if (m_swsRgbaToYuv) {
            sws_freeContext(m_swsRgbaToYuv);
            m_swsRgbaToYuv = nullptr;
        }
    }

    if (!m_yuvFrame || !m_yuvFrame->data[0]) return false;

    m_swsRgbaToYuv = sws_getCachedContext(
        m_swsRgbaToYuv,
        width, height, AV_PIX_FMT_BGRA,
        previewWidth, previewHeight, AV_PIX_FMT_YUVJ420P,
        SWS_FAST_BILINEAR, nullptr, nullptr, nullptr
    );

    if (!m_swsRgbaToYuv) return false;

    const uint8_t* srcData[4] = { rgbaData, nullptr, nullptr, nullptr };
    int srcLinesize[4] = { width * 4, 0, 0, 0 };
    sws_scale(m_swsRgbaToYuv, srcData, srcLinesize, 0, height, m_yuvFrame->data, m_yuvFrame->linesize);

    if (avcodec_send_frame(m_jpegCtx, m_yuvFrame) < 0) return false;

    if (avcodec_receive_packet(m_jpegCtx, m_pkt) == 0) {
        outJpeg.assign(m_pkt->data, m_pkt->data + m_pkt->size);
        av_packet_unref(m_pkt);
        return true;
    }

    return false;
}

void HttpServer::updatePreviewFrame(const uint8_t* rgbaData, int width, int height) {
    if (!rgbaData || width <= 0 || height <= 0) return;
    if (m_previewSubscribers.load(std::memory_order_relaxed) <= 0) return;
    if (g_isFrozen.load(std::memory_order_relaxed) && !g_privacyShield.load(std::memory_order_relaxed)) return;

    static auto s_lastPreviewRgbaTime = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_lastPreviewRgbaTime).count();
    if (elapsedMs < 12) return;
    s_lastPreviewRgbaTime = now;

    size_t dataSize = (size_t)width * height * 4;
    {
        std::lock_guard<std::mutex> lock(m_stageMutex);
        if (m_stagedRgba.size() < dataSize) {
            m_stagedRgba.resize(dataSize);
        }
        memcpy(m_stagedRgba.data(), rgbaData, dataSize);
        m_stagedWidth = width;
        m_stagedHeight = height;
        m_stagedIsNv12 = false;
        m_hasStagedFrame = true;
    }
    m_stageCv.notify_one();
}

bool HttpServer::encodeJpegNv12(const uint8_t* nv12Data, int width, int height, std::vector<uint8_t>& outJpeg) {
    if (!nv12Data || width <= 0 || height <= 0 || !m_jpegCodec || !m_pkt) return false;

    std::lock_guard<std::mutex> lock(m_jpegMutex);

    int targetFps = g_currentFps.load();
    if (targetFps <= 0) targetFps = 30;

    int previewWidth = (width > height) ? 854 : 480;
    int previewHeight = (width > height) ? 480 : 854;
    previewWidth &= ~1;
    previewHeight &= ~1;

    if (!m_jpegCtx || m_jpegCtx->width != previewWidth || m_jpegCtx->height != previewHeight) {
        if (m_jpegCtx) {
            avcodec_free_context(&m_jpegCtx);
            m_jpegCtx = nullptr;
        }

        m_jpegCtx = avcodec_alloc_context3(m_jpegCodec);
        if (!m_jpegCtx) return false;

        m_jpegCtx->bit_rate = 1500000;
        m_jpegCtx->width = previewWidth;
        m_jpegCtx->height = previewHeight;
        m_jpegCtx->time_base = AVRational{ 1, 30 };
        m_jpegCtx->framerate = AVRational{ 30, 1 };
        m_jpegCtx->pix_fmt = AV_PIX_FMT_YUVJ420P;
        m_jpegCtx->color_range = AVCOL_RANGE_JPEG;
        m_jpegCtx->flags |= AV_CODEC_FLAG_QSCALE;
        m_jpegCtx->global_quality = FF_QP2LAMBDA * 8;

        if (avcodec_open2(m_jpegCtx, m_jpegCodec, nullptr) < 0) {
            avcodec_free_context(&m_jpegCtx);
            return false;
        }

        if (m_yuvFrame) {
            if (m_yuvFrame->data[0]) av_freep(&m_yuvFrame->data[0]);
            av_frame_free(&m_yuvFrame);
        }

        m_yuvFrame = av_frame_alloc();
        m_yuvFrame->format = m_jpegCtx->pix_fmt;
        m_yuvFrame->color_range = AVCOL_RANGE_JPEG;
        m_yuvFrame->width = previewWidth;
        m_yuvFrame->height = previewHeight;
        av_image_alloc(m_yuvFrame->data, m_yuvFrame->linesize, previewWidth, previewHeight, m_jpegCtx->pix_fmt, 32);

        if (m_swsNv12ToYuv) {
            sws_freeContext(m_swsNv12ToYuv);
            m_swsNv12ToYuv = nullptr;
        }
    }

    if (!m_yuvFrame || !m_yuvFrame->data[0]) return false;

    m_swsNv12ToYuv = sws_getCachedContext(
        m_swsNv12ToYuv,
        width, height, AV_PIX_FMT_NV12,
        previewWidth, previewHeight, AV_PIX_FMT_YUVJ420P,
        SWS_FAST_BILINEAR, nullptr, nullptr, nullptr
    );

    if (!m_swsNv12ToYuv) return false;

    const uint8_t* srcData[4] = { nv12Data, nv12Data + ((size_t)width * height), nullptr, nullptr };
    int srcLinesize[4] = { width, width, 0, 0 };
    sws_scale(m_swsNv12ToYuv, srcData, srcLinesize, 0, height, m_yuvFrame->data, m_yuvFrame->linesize);

    if (avcodec_send_frame(m_jpegCtx, m_yuvFrame) < 0) return false;

    if (avcodec_receive_packet(m_jpegCtx, m_pkt) == 0) {
        outJpeg.assign(m_pkt->data, m_pkt->data + m_pkt->size);
        av_packet_unref(m_pkt);
        return true;
    }

    return false;
}

void HttpServer::updatePreviewFrameNv12(const uint8_t* nv12Data, int width, int height) {
    if (!nv12Data || width <= 0 || height <= 0) return;
    if (m_previewSubscribers.load(std::memory_order_relaxed) <= 0) return;
    if (g_isFrozen.load(std::memory_order_relaxed) && !g_privacyShield.load(std::memory_order_relaxed)) return;

    static auto s_lastPreviewNv12Time = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_lastPreviewNv12Time).count();
    if (elapsedMs < 12) return;
    s_lastPreviewNv12Time = now;

    size_t dataSize = (size_t)width * height * 3 / 2;
    {
        std::lock_guard<std::mutex> lock(m_stageMutex);
        if (m_stagedNv12.size() < dataSize) {
            m_stagedNv12.resize(dataSize);
        }
        memcpy(m_stagedNv12.data(), nv12Data, dataSize);
        m_stagedWidth = width;
        m_stagedHeight = height;
        m_stagedIsNv12 = true;
        m_hasStagedFrame = true;
    }
    m_stageCv.notify_one();
}

void HttpServer::previewWorkerLoop() {
    std::vector<uint8_t> localNv12;
    std::vector<uint8_t> localRgba;
    int localWidth = 0;
    int localHeight = 0;
    bool localIsNv12 = false;
    std::vector<uint8_t> jpeg;

    while (m_isRunning) {
        {
            std::unique_lock<std::mutex> lock(m_stageMutex);
            m_stageCv.wait(lock, [this] {
                return !m_isRunning || m_hasStagedFrame;
            });
            if (!m_isRunning) break;

            localIsNv12 = m_stagedIsNv12;
            localWidth = m_stagedWidth;
            localHeight = m_stagedHeight;
            m_hasStagedFrame = false;

            if (localIsNv12) {
                size_t sz = (size_t)localWidth * localHeight * 3 / 2;
                if (localNv12.size() < sz) localNv12.resize(sz);
                memcpy(localNv12.data(), m_stagedNv12.data(), sz);
            } else {
                size_t sz = (size_t)localWidth * localHeight * 4;
                if (localRgba.size() < sz) localRgba.resize(sz);
                memcpy(localRgba.data(), m_stagedRgba.data(), sz);
            }
        }

        jpeg.clear();
        bool ok = false;
        if (localIsNv12) {
            ok = encodeJpegNv12(localNv12.data(), localWidth, localHeight, jpeg);
        } else {
            ok = encodeJpeg(localRgba.data(), localWidth, localHeight, jpeg);
        }

        if (ok && !jpeg.empty()) {
            auto newPtr = std::make_shared<std::vector<uint8_t>>(std::move(jpeg));
            {
                std::lock_guard<std::mutex> lock(m_frameMutex);
                m_latestJpegPtr = std::move(newPtr);
                m_frameSeq++;
            }
            m_frameCond.notify_all();
        }
    }
}

void HttpServer::updateTelemetry(float fps, const std::string& bitrate, const std::string& codec) {
    std::lock_guard<std::mutex> lock(m_telemetryMutex);
    m_fps = fps;
    m_bitrate = bitrate;
    m_codec = codec;
}

void HttpServer::sendPhoneBitrateAsync(const std::string& phoneIp, int bitrateBps) {
    if (phoneIp.empty() || bitrateBps < 1000000 || bitrateBps > 25000000) return;
    std::thread([phoneIp, bitrateBps]() {
        try {
            httplib::Client cli("http://" + phoneIp + ":8080");
            cli.set_connection_timeout(1, 0);
            cli.set_read_timeout(1, 500000);
            std::string body = "{\"action\":\"set_bitrate\",\"bitrate\":" + std::to_string(bitrateBps) + "}";
            cli.Post("/api/action", makePhoneAuthHeaders(phoneIp), body, "application/json");
        } catch (...) {}
    }).detach();
}

bool HttpServer::start(int port) {
    if (m_isRunning) return true;
    if (!m_jpegCodec) {
        m_jpegCodec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    }
    if (!m_pkt) {
        m_pkt = av_packet_alloc();
    }
    m_isRunning = true;
    m_serverThread = std::thread(&HttpServer::serverWorker, this, port);
    m_previewWorkerThread = std::thread(&HttpServer::previewWorkerLoop, this);
    return true;
}

void HttpServer::stop() {
    m_isRunning = false;
    m_stageCv.notify_all();
    m_frameCond.notify_all();
    {
        std::lock_guard<std::mutex> lock(m_svrMutex);
        if (m_pSvr) {
            m_pSvr->stop();
        }
    }
    if (m_previewWorkerThread.joinable()) {
        m_previewWorkerThread.join();
    }
    if (m_serverThread.joinable()) {
        m_serverThread.join();
    }
}

void HttpServer::serverWorker(int port) {
    httplib::Server svr;
    svr.set_socket_options([](socket_t sock) {
        int opt = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
    });
    svr.new_task_queue = [] { return new httplib::ThreadPool(12); };
    svr.set_exception_handler([](const httplib::Request&, httplib::Response& res, std::exception_ptr ep) {
        try {
            if (ep) std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            std::cerr << "[HTTP] Exception caught in handler: " << e.what() << "\n";
        } catch (...) {
            std::cerr << "[HTTP] Unknown exception caught in handler\n";
        }
        res.status = 500;
    });
    {
        std::lock_guard<std::mutex> lock(m_svrMutex);
        m_pSvr = &svr;
    }

    // Регистрация проверки авторизации для входящих UDP Wake beacons и QR-сопряжения
    DeviceDiscoveryService::instance().setWakeAuthChecker([](const std::string& ip, const std::string& token) {
        return ConfigManager::instance().isDeviceAuthorized(ip, token);
    });
    DeviceDiscoveryService::instance().setQrPairCallback([](const std::string& name, const std::string& ip, const std::string& token) {
        ConfigManager::instance().addPairedDevice(name, ip, token);
        ExtraCameraManager::instance().removeLayersBySource("phone", ip);
        // Отправляем POST /api/connect на телефон, чтобы гарантированно запустить камеру и TCP:8554
        std::thread([ip, token]() {
            if (!isPrivateLanIPv4(ip)) return;
            httplib::Client cli("http://" + ip + ":8080");
            cli.set_connection_timeout(2, 0);
            cli.set_read_timeout(5, 0);

            char compName[MAX_COMPUTERNAME_LENGTH + 1] = {};
            DWORD compSize = sizeof(compName);
            GetComputerNameA(compName, &compSize);
            std::string safeCompName = ConfigManager::escapeJsonString(std::string(compName));
            std::string mac = NetworkHelper::getPrimaryMacAddress();
            std::string localIp = NetworkHelper::getPrimaryLocalIp();
            std::string payload = "{\"mode\":\"wifi\",\"auth_token\":\"" + ConfigManager::escapeJsonString(token) +
                                  "\",\"client_id\":\"pc-" + safeCompName +
                                  "\",\"client_name\":\"" + safeCompName +
                                  "\",\"pc_mac\":\"" + ConfigManager::escapeJsonString(mac) +
                                  "\",\"pc_ip\":\"" + ConfigManager::escapeJsonString(localIp) + "\"}";
            auto pRes = cli.Post("/api/connect", payload, "application/json");
            if (pRes && pRes->status == 200) {
                syncPhoneConfigOnConnect(ip);
            }
            {
                std::lock_guard<std::mutex> tgtLock(g_app.targetMutex);
                g_targetIp = ip;
                g_targetPort = 8554;
                g_targetMode = "wifi";
            }
            g_phoneMaxFps.store(60);
            g_connectRequested = true;
            g_app.notifyConnect();
        }).detach();
    });

    const std::string localApiToken = generateLocalSessionToken();

    // CSRF + per-session X-Local-Token защита для локального API
    svr.set_pre_routing_handler([localApiToken](const httplib::Request& req, httplib::Response& res) {
        if (req.has_header("Sec-Fetch-Site") && req.get_header_value("Sec-Fetch-Site") == "cross-site") {
            res.status = 403;
            res.set_content("{\"status\":\"forbidden\",\"message\":\"Cross-site requests blocked\"}", "application/json");
            return httplib::Server::HandlerResponse::Handled;
        }
        if (req.has_header("Origin") && !isLocalOrigin(req.get_header_value("Origin"))) {
            res.status = 403;
            res.set_content("{\"status\":\"forbidden\",\"message\":\"Invalid Origin\"}", "application/json");
            return httplib::Server::HandlerResponse::Handled;
        }
        if (req.method != "OPTIONS" && req.path.rfind("/api/", 0) == 0 && req.path != "/api/wake") {
            const std::string provided = req.has_header("X-Local-Token") ? req.get_header_value("X-Local-Token") : "";
            if (provided.empty() || !constantTimeEquals(provided, localApiToken)) {
                res.status = 403;
                res.set_content("{\"status\":\"forbidden\",\"message\":\"Missing or invalid local session token\"}", "application/json");
                return httplib::Server::HandlerResponse::Handled;
            }
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });

    // Разрешаем CORS только для локального WebView / localhost:8000 (без wildcard "*") + защитные заголовки
    svr.set_post_routing_handler([](const httplib::Request& req, httplib::Response& res) {
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("X-Frame-Options", "SAMEORIGIN");
        if (req.has_header("Origin")) {
            const std::string origin = req.get_header_value("Origin");
            if (isLocalOrigin(origin)) {
                res.set_header("Access-Control-Allow-Origin", origin);
                res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
                res.set_header("Access-Control-Allow-Headers", "Content-Type, Accept, Authorization, X-Requested-With, X-Auth-Token, X-Local-Token");
            }
        }
    });

    svr.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.status = 204;
    });

    // 0. Отдача статических HTML файлов скинов напрямую из рабочей папки
    wchar_t exePathBuf[MAX_PATH];
    GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
    std::filesystem::path binDirPath = std::filesystem::path(exePathBuf).parent_path();

    struct CachedStaticAsset {
        std::filesystem::path resolvedPath;
        std::filesystem::file_time_type mtime{};
        std::string content;
        bool valid = false;
    };
    auto staticCache = std::make_shared<std::unordered_map<std::string, CachedStaticAsset>>();
    auto staticCacheMtx = std::make_shared<std::mutex>();

    auto loadStaticAsset = [binDirPath, staticCache, staticCacheMtx](const std::string& filename) -> std::string {
        std::error_code ec;
        std::lock_guard<std::mutex> lk(*staticCacheMtx);
        auto it = staticCache->find(filename);
        if (it != staticCache->end() && it->second.valid) {
            auto curMtime = std::filesystem::last_write_time(it->second.resolvedPath, ec);
            if (!ec && curMtime == it->second.mtime) {
                return it->second.content;
            }
        }

        const std::filesystem::path candidates[] = {
            binDirPath / "web" / filename,
            binDirPath / filename,
            binDirPath / ".." / "src" / "web" / filename,
            binDirPath / ".." / "src" / filename
        };
        std::filesystem::path target;
        for (const auto& c : candidates) {
            if (std::filesystem::exists(c, ec)) {
                target = c;
                break;
            }
        }
        if (target.empty()) return {};

        const auto fSize = std::filesystem::file_size(target, ec);
        if (ec) return {};

        std::ifstream file(target, std::ios::binary);
        if (!file.is_open()) return {};

        std::string content(static_cast<size_t>(fSize), '\0');
        if (fSize > 0) {
            file.read(content.data(), static_cast<std::streamsize>(fSize));
            content.resize(static_cast<size_t>(file.gcount()));
        }

        CachedStaticAsset entry;
        entry.resolvedPath = target;
        entry.mtime = std::filesystem::last_write_time(target, ec);
        entry.content = std::move(content);
        entry.valid = true;
        (*staticCache)[filename] = std::move(entry);
        return (*staticCache)[filename].content;
    };

    // Pre-warm static Web UI bundle in RAM before WebView2 finishes booting
    for (const char* assetName : { "index2.html", "index3.html", "index4.html", "tailwind.min.js", "anime.min.js", "translations.js", "app_core.js", "icon.ico" }) {
        loadStaticAsset(assetName);
    }

    auto serveStaticFile = [loadStaticAsset, localApiToken](const std::string& filename, const std::string& mime) {
        return [loadStaticAsset, localApiToken, filename, mime](const httplib::Request&, httplib::Response& res) {
            std::string content = loadStaticAsset(filename);
            if (!content.empty()) {
                if (mime.rfind("text/html", 0) == 0) {
                    const std::string tokenScript =
                        "<script>(function(){const t=\"" + localApiToken + "\";"
                        "const origFetch=window.fetch;"
                        "window.fetch=function(input,init){"
                        "const url=(typeof input==='string')?input:(input&&input.url?input.url:'');"
                        "if(url.startsWith('/api/')||url.startsWith(location.origin+'/api/')){"
                        "init=Object.assign({},init);"
                        "const h=new Headers(init.headers||(input&&input.headers?input.headers:undefined));"
                        "h.set('X-Local-Token',t);init.headers=h;}"
                        "return origFetch.call(this,input,init);};})();</script>";
                    const size_t headPos = content.find("<head>");
                    if (headPos != std::string::npos) {
                        content.insert(headPos + 6, tokenScript);
                    }
                }
                res.set_header("Cache-Control", "no-cache, no-store, must-revalidate");
                res.set_header("Pragma", "no-cache");
                res.set_header("Expires", "0");
                res.set_content(std::move(content), mime);
            } else {
                res.status = 404;
                res.set_content("File not found: " + filename, "text/plain");
            }
        };
    };

    svr.Get("/", [binDirPath, serveStaticFile](const httplib::Request& req, httplib::Response& res) {
        std::string skin = ConfigManager::normalizeUiSkin(ConfigManager::instance().get().ui_skin);
        serveStaticFile(skin, "text/html; charset=utf-8")(req, res);
    });

    svr.Get("/index.html", [](const httplib::Request&, httplib::Response& res) {
        res.set_redirect("/index4.html");
    });
    svr.Get("/index2.html", serveStaticFile("index2.html", "text/html; charset=utf-8"));
    svr.Get("/index3.html", serveStaticFile("index3.html", "text/html; charset=utf-8"));
    svr.Get("/index4.html", serveStaticFile("index4.html", "text/html; charset=utf-8"));
    svr.Get("/tailwind.min.js", serveStaticFile("tailwind.min.js", "application/javascript; charset=utf-8"));
    svr.Get("/anime.min.js", serveStaticFile("anime.min.js", "application/javascript; charset=utf-8"));
    svr.Get("/translations.js", serveStaticFile("translations.js", "application/javascript; charset=utf-8"));
    svr.Get("/app_core.js", serveStaticFile("app_core.js", "application/javascript; charset=utf-8"));

    svr.Get("/icon.ico", serveStaticFile("icon.ico", "image/x-icon"));

    // 1. Поток предпросмотра (MJPEG) с нулевой задержкой и без дубликатов
    svr.Get("/stream", [this](const httplib::Request&, httplib::Response& res) {
        m_previewSubscribers.fetch_add(1, std::memory_order_relaxed);
        res.set_header("Cache-Control", "no-cache, no-store, must-revalidate");
        res.set_header("Pragma", "no-cache");
        res.set_header("Expires", "0");
        res.set_header("X-Accel-Buffering", "no");

        auto pLastSeq = std::make_shared<uint64_t>(0);

        res.set_chunked_content_provider(
            "multipart/x-mixed-replace; boundary=frame",
            [this, pLastSeq](size_t, httplib::DataSink& sink) {
                try {
                    if (!m_isRunning) return false;
                    if (sink.is_writable && !sink.is_writable()) return false;

                    if (!g_isStreamActive.load()) {
                        Sleep(50);
                        return sink.is_writable ? sink.is_writable() : true;
                    }

                    std::shared_ptr<const std::vector<uint8_t>> framePtr;
                    {
                        std::unique_lock<std::mutex> lock(m_frameMutex);
                        bool gotNew = m_frameCond.wait_for(lock, std::chrono::milliseconds(100), [this, pLastSeq] {
                            return !m_isRunning || m_frameSeq > *pLastSeq;
                        });

                        if (!m_isRunning) return false;
                        if (!gotNew || m_frameSeq == *pLastSeq) {
                            return sink.is_writable ? sink.is_writable() : true;
                        }

                        *pLastSeq = m_frameSeq;
                        framePtr = m_latestJpegPtr;
                    }

                    if (framePtr && !framePtr->empty()) {
                        std::string header = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                            std::to_string(framePtr->size()) + "\r\n\r\n";
                        if (!sink.write(header.data(), header.size())) return false;
                        if (!sink.write(reinterpret_cast<const char*>(framePtr->data()), framePtr->size())) return false;
                        if (!sink.write("\r\n", 2)) return false;
                    }
                    return true;
                } catch (...) {
                    return false;
                }
            },
            [this](bool) {
                m_previewSubscribers.fetch_sub(1, std::memory_order_relaxed);
            }
        );
    });

    // 2. Статус телефона
    svr.Get("/api/status", [](const httplib::Request&, httplib::Response& res) {
        if (!g_isStreamActive.load()) {
            std::string mac = NetworkHelper::getPrimaryMacAddress();
            std::string ip = NetworkHelper::getPrimaryLocalIp();
            res.set_content("{\"device_name\":\"\",\"url\":\"\",\"pc_mac\":\"" + mac + "\",\"pc_ip\":\"" + ip + "\"}", "application/json");
            return;
        }
        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(0, 250000);
        cli.set_read_timeout(0, 250000);
        auto phoneRes = cli.Get("/api/status", makePhoneAuthHeaders(phoneHost));
        if (phoneRes && phoneRes->status == 200) {
            updateLiveStatusFromPhoneJson(phoneRes->body);
            res.set_content(phoneRes->body, "application/json");
        }
        else {
            res.set_content("{\"device_name\":\"Connected Phone\",\"url\":\"tcp://" + phoneHost + ":8554\"}", "application/json");
        }
        });

    // 3. Телеметрия
    svr.Get("/api/telemetry", [this](const httplib::Request&, httplib::Response& res) {
        float fps = 0.0f;
        std::string bitrate;
        std::string codec;
        {
            std::lock_guard<std::mutex> lock(m_telemetryMutex);
            fps = m_fps;
            bitrate = m_bitrate;
            codec = m_codec;
        }
        const bool primaryStreaming = g_isStreamActive.load();
        const bool anyCanvasStreaming = primaryStreaming ||
                                        FrameOverlayPipCompositor::instance().hasActiveLayers() ||
                                        FrameOverlayPipCompositor::instance().isBrbMode();
        std::ostringstream ss;
        ss << "{\"fps\":" << fps
           << ",\"bitrate\":\"" << bitrate
           << "\",\"codec\":\"" << codec
           << "\",\"streaming\":" << (primaryStreaming ? "true" : "false")
           << ",\"primary_streaming\":" << (primaryStreaming ? "true" : "false")
           << ",\"canvas_active\":" << (anyCanvasStreaming ? "true" : "false")
           << ",\"mode\":\"" << g_targetMode << "\""
           << ",\"tally\":" << (g_isTallyActive.load() ? "true" : "false")
           << ",\"frozen\":" << (g_isFrozen.load() ? "true" : "false")
           << ",\"privacy\":" << (g_privacyShield.load() ? "true" : "false")
           << ",\"pc_mac\":\"" << NetworkHelper::getPrimaryMacAddress() << "\""
           << ",\"pc_ip\":\"" << NetworkHelper::getPrimaryLocalIp() << "\""
           << ",\"win11_vcam_supported\":" << (Win11VirtualCamManager::isSupported() ? "true" : "false")
           << ",\"win11_vcam_active\":" << (Win11VirtualCamManager::instance().isActive() ? "true" : "false")
           << "}";
        res.set_content(ss.str(), "application/json");
    });

    svr.Post("/api/freeze_frame", [](const httplib::Request& req, httplib::Response& res) {
        bool freezeVal = !g_isFrozen.load();
        if (req.has_param("enabled")) {
            freezeVal = req.get_param_value("enabled") == "true" || req.get_param_value("enabled") == "1";
        }
        g_isFrozen.store(freezeVal);
        res.set_content("{\"status\":\"ok\",\"frozen\":" + std::string(freezeVal ? "true" : "false") + "}", "application/json");
    });

    // 4. Подключение через ADB (USB) — быстрый чек USB устройства, чтобы не тормозить Wi-Fi fallback
    svr.Post("/api/connect_adb", [](const httplib::Request&, httplib::Response& res) {
        if (!hasAttachedAdbUsbDevice()) {
            res.set_content("{\"status\":\"error\",\"message\":\"Телефон не подключён по USB ADB\"}", "application/json");
            return;
        }
        setupAdbForwards();

        httplib::Client cli("http://127.0.0.1:8080");
        cli.set_connection_timeout(0, 150000); // 150 ms на локальный loopback проброс
        cli.set_read_timeout(0, 300000);

        std::string mac = NetworkHelper::getPrimaryMacAddress();
        std::string payload = "{\"mode\":\"usb\",\"pc_mac\":\"" + mac + "\"}";
        auto pRes = cli.Post("/api/connect", payload, "application/json");

        if (pRes && pRes->status == 200) {
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                g_targetIp = "127.0.0.1";
                g_targetPort = 8554;
                g_targetMode = "usb";
            }
            g_phoneMaxFps.store(60);
            g_connectRequested = true;
            g_app.notifyConnect();
            syncPhoneConfigOnConnect("127.0.0.1");
            res.set_content("{\"status\":\"connected\",\"mode\":\"usb\"}", "application/json");
        }
        else {
            res.set_content("{\"status\":\"error\",\"message\":\"Телефон не отвечает по USB (порт 8080)\"}", "application/json");
        }
        });

    // 5. Подключение через Wi-Fi
    svr.Post("/api/connect", [](const httplib::Request& req, httplib::Response& res) {
        std::string phoneIp = ConfigManager::extractString(req.body, "ip", "");
        if (!isPrivateLanIPv4(phoneIp)) {
            res.status = 400;
            res.set_content("{\"status\":\"error\",\"message\":\"Private LAN IPv4 address required\"}", "application/json");
            return;
        }

        std::string devName = phoneIp;
        auto activeDevs = DeviceDiscoveryService::instance().getActiveDevices();
        for (const auto& d : activeDevs) {
            if (d.ip == phoneIp && !d.name.empty()) {
                devName = d.name;
                break;
            }
        }
        std::string authToken = ConfigManager::instance().getTokenForDevice(phoneIp, devName == phoneIp ? "" : devName);
        if (authToken.empty()) {
            authToken = ConfigManager::extractString(req.body, "auth_token", "");
        }

        httplib::Client cli("http://" + phoneIp + ":8080");
        cli.set_connection_timeout(5, 0); // 5 сек на подключение к Wi-Fi
        cli.set_read_timeout(30, 0);           // 30 сек на подтверждение сопряжения на смартфоне

        char compName[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD compSize = sizeof(compName);
        GetComputerNameA(compName, &compSize);
        std::string safeCompName = ConfigManager::escapeJsonString(std::string(compName));
        std::string mac = NetworkHelper::getPrimaryMacAddress();
        std::string localIp = NetworkHelper::getPrimaryLocalIp();
        std::string payload = "{\"mode\":\"wifi\",\"auth_token\":\"" + ConfigManager::escapeJsonString(authToken) +
                              "\",\"client_id\":\"pc-" + safeCompName +
                              "\",\"client_name\":\"" + safeCompName +
                              "\",\"pc_mac\":\"" + ConfigManager::escapeJsonString(mac) +
                              "\",\"pc_ip\":\"" + ConfigManager::escapeJsonString(localIp) + "\"}";
        auto pRes = cli.Post("/api/connect", payload, "application/json");

        if (pRes) {
            if (pRes->status == 200 && pRes->body.find("\"connected\"") != std::string::npos) {
                // Исключаем конфликт сокетов: если этот телефон был добавлен как доп. камера — снимаем дубликат
                ExtraCameraManager::instance().removeLayersBySource("phone", phoneIp);
                {
                    auto remLayers = FrameOverlayPipCompositor::instance().getLayersSnapshot();
                    std::vector<SavedExtraCameraConfig> saved;
                    for (const auto& l : remLayers) {
                        saved.push_back({ l.sourceType, l.sourceId, l.name, l.visible, l.corner, l.scalePct,
                                          l.customPos, l.customPos ? l.posX : l.rectX, l.customPos ? l.posY : l.rectY,
                                          l.customSize, l.customSize ? l.customW : l.rectW, l.customSize ? l.customH : l.rectH });
                    }
                    ConfigManager::instance().setExtraCameras(saved);
                }
                {
                    std::lock_guard<std::mutex> lock(g_app.targetMutex);
                    g_targetIp = phoneIp;
                    g_targetPort = 8554;
                    g_targetMode = "wifi";
                }
                g_phoneMaxFps.store(60);
                g_connectRequested = true;
                g_app.notifyConnect();

                std::string returnedToken = ConfigManager::extractString(pRes->body, "auth_token", "");
                std::string effectiveToken = !returnedToken.empty() ? returnedToken : authToken;
                if (!effectiveToken.empty()) {
                    ConfigManager::instance().addPairedDevice(devName, phoneIp, effectiveToken);
                    if (authToken.empty()) authToken = effectiveToken;
                }
                syncPhoneConfigOnConnect(phoneIp);

                res.set_content("{\"status\":\"connected\",\"mode\":\"wifi\",\"ip\":\"" + ConfigManager::escapeJsonString(phoneIp) + "\"}", "application/json");
            }
            else if (pRes->status == 401) {
                ConfigManager::instance().removePairedDevice(phoneIp);
                res.set_content("{\"status\":\"unauthorized\",\"message\":\"Device rejected token\"}", "application/json");
            }
            else {
                res.set_content(pRes->body, "application/json");
            }
        }
        else {
            res.set_content("{\"status\":\"error\",\"message\":\"Телефон (" + ConfigManager::escapeJsonString(phoneIp) + ") не отвечает по Wi-Fi\"}", "application/json");
        }
        });

    // 6. Отключение
    svr.Post("/api/disconnect", [](const httplib::Request&, httplib::Response& res) {
        g_isStreamActive = false;
        g_connectRequested = false;

        std::string phoneHost = getPhoneHost();
        if (!phoneHost.empty()) {
            httplib::Headers hdrs = makePhoneAuthHeaders(phoneHost);
            std::thread([phoneHost, hdrs]() {
                try {
                    httplib::Client cli("http://" + phoneHost + ":8080");
                    cli.set_connection_timeout(1, 0);
                    cli.set_read_timeout(1, 0);
                    cli.Post("/api/disconnect", hdrs, "{}", "application/json");
                } catch (...) {}
            }).detach();
        }

        res.set_content("{\"status\":\"disconnected\"}", "application/json");
        });

    // 6.1. Информация об устройстве ПК (MAC-адрес, локальный IP, имя хоста)
    auto handleDeviceInfo = [](const httplib::Request&, httplib::Response& res) {
        std::string mac = NetworkHelper::getPrimaryMacAddress();
        std::string ip = NetworkHelper::getPrimaryLocalIp();
        char hostName[256] = {0};
        gethostname(hostName, sizeof(hostName));

        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"mac\":\"" << mac << "\",\"ip\":\"" << ip << "\",\"hostname\":\"" << hostName << "\",\"port\":8000}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Get("/api/device_info", handleDeviceInfo);
    svr.Post("/api/device_info", handleDeviceInfo);

    // 6.2. Пробуждение VirtualCam по запросу со смартфона (USB / Wi-Fi)
    auto handleWake = [](const httplib::Request& req, httplib::Response& res) {
        const bool isLoopback = (req.remote_addr == "127.0.0.1" || req.remote_addr == "::1");
        std::string mode = isLoopback ? "usb" : "wifi";
        std::string phoneIp = isLoopback ? "127.0.0.1" : req.remote_addr;

        // Извлечение auth_token из запроса пробуждения (если передан)
        std::string authToken = ConfigManager::extractString(req.body, "auth_token", "");

        // Проверка авторизации/сопряжения устройства для Wi-Fi (отклоняем посторонние устройства и подмену IP)
        if (!isLoopback) {
            if (!isValidIPv4(phoneIp) || !ConfigManager::instance().isDeviceAuthorized(phoneIp, authToken)) {
                res.status = 401;
                res.set_content("{\"status\":\"unauthorized\",\"message\":\"Device not paired or unauthorized\"}", "application/json");
                return;
            }
        }

        if (mode == "usb") {
            setupAdbForwards();
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                g_targetIp = "127.0.0.1";
                g_targetPort = 8554;
                g_targetMode = "usb";
            }
        } else {
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                g_targetIp = phoneIp;
                g_targetPort = 8554;
                g_targetMode = "wifi";
            }
        }
        g_connectRequested = true;

        // Фоновое пробуждение стрима: окно VirtualCam остается в трее
        // Пользователь может открыть его в любой момент кликом по иконке в трее

        std::string mac = NetworkHelper::getPrimaryMacAddress();
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"message\":\"VirtualCam awakened\",\"mode\":\"" << ConfigManager::escapeJsonString(mode)
           << "\",\"mac\":\"" << ConfigManager::escapeJsonString(mac) << "\"}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Post("/api/wake", handleWake);

    // 7. Конфигурация камеры смартфона
    svr.Post("/api/phone/set_config", [](const httplib::Request& req, httplib::Response& res) {
        AppConfig curCfg = ConfigManager::instance().get();
        int newFps = g_currentFps.load();
        std::regex reFps(R"(\"fps\"\s*:\s*([0-9]+))");
        std::smatch m;
        if (std::regex_search(req.body, m, reFps)) {
            try { newFps = std::stoi(m[1].str()); } catch (...) {}
        }

        if (g_currentFps.load() != newFps && newFps > 0) {
            g_currentFps.store(newFps);
            g_fpsChanged.store(true);
        }

        std::string resStr = curCfg.phone_resolution.empty() ? "1080p" : curCfg.phone_resolution;
        std::regex reRes(R"(\"resolution\"\s*:\s*\"([^\"]+)\")");
        if (std::regex_search(req.body, m, reRes)) {
            resStr = m[1].str();
        }

        int bitrate = (std::clamp)(curCfg.phone_bitrate, 1, 12) * 1000000;
        std::regex reBr(R"(\"bitrate\"\s*:\s*([0-9]+))");
        if (std::regex_search(req.body, m, reBr)) {
            try { bitrate = std::stoi(m[1].str()); } catch (...) {}
        }

        ConfigManager::instance().syncPhoneConfig(resStr, newFps, (std::clamp)(bitrate / 1000000, 1, 12));

        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"ok\",\"phone\":\"offline\"}", "application/json");
            return;
        }

        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 0);
        cli.set_read_timeout(1, 500000);
        std::string path = "/api/config?resolution=" + resStr + "&fps=" + std::to_string(newFps) + "&bitrate=" + std::to_string(bitrate);
        auto pRes = cli.Post(path, makePhoneAuthHeaders(phoneHost), req.body, "application/json");

        if (pRes) {
            res.set_content(pRes->body, "application/json");
        }
        else {
            res.set_content("{\"status\":\"ok\"}", "application/json");
        }
        });

    // 8. Запрос и изменение ориентации (Синхронизация с телефоном + автодатчик)
    auto handleOrientation = [](const httplib::Request& req, httplib::Response& res) {
        std::string reqMode = req.has_param("mode") ? req.get_param_value("mode") : ConfigManager::extractString(req.body, "mode", "");
        if (!reqMode.empty() && g_isStreamActive.load()) {
            if (reqMode == "horizontal" || reqMode == "vertical" || reqMode == "auto") {
                std::string phoneHost = getPhoneHost();
                httplib::Client cli("http://" + phoneHost + ":8080");
                cli.set_connection_timeout(1, 0);
                cli.set_read_timeout(1, 500000);
                auto pRes = cli.Get("/api/orientation?mode=" + reqMode, makePhoneAuthHeaders(phoneHost));
                if (pRes && pRes->status == 200) {
                    res.set_content(pRes->body, "application/json");
                    return;
                }
            }
        }
        int curOrient = g_streamOrientation.load();
        bool isLand = (curOrient == 0 || curOrient == 180);
        res.set_content("{\"status\":\"ok\",\"mode\":\"" + std::string(isLand ? "horizontal" : "vertical") + "\",\"orient\":" + std::to_string(curOrient) + "}", "application/json");
    };
    svr.Post("/api/orientation", handleOrientation);

    // 8.1. Выбор соотношения сторон (0: 9:16, 1: 4:3, 2: 16:9)
    svr.Post("/api/aspect_ratio", [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("mode")) {
            std::string val = req.get_param_value("mode");
            int mode = 0;
            if (val == "9_16" || val == "0" || val == "9:16") mode = 0;
            else if (val == "4_3" || val == "1" || val == "4:3") mode = 1;
            else if (val == "16_9" || val == "2" || val == "16:9") mode = 2;
            else {
                try { mode = std::stoi(val); } catch (...) {}
            }
            g_aspectRatioMode.store(std::clamp(mode, 0, 2));
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"mode\":" + std::to_string(g_aspectRatioMode.load()) + "}", "application/json");
        });

    // 9. Регулировка громкости микрофона
    auto handleAudioVolume = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("val")) {
            try {
                float vol = std::stof(req.get_param_value("val"));
                vol = (std::clamp)(vol, 0.0f, 2.0f);
                g_audioVolume.store(vol);
                AudioReceiver::instance().setVolume(vol);
                ConfigManager::instance().save();
            }
            catch (...) {}
        }
        res.set_content("{\"status\":\"ok\",\"volume\":" + std::to_string(g_audioVolume.load()) + "}", "application/json");
    };
    svr.Post("/api/audio_volume", handleAudioVolume);

    // 9.1. Lip-Sync калибровка задержки звука (0 - 500 мс)
    auto handleAudioDelay = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("val")) {
            try {
                int delay = std::stoi(req.get_param_value("val"));
                delay = (std::clamp)(delay, 0, 500);
                g_audioDelayMs.store(delay);
                AudioReceiver::instance().setDelayMs(delay);
                ConfigManager::instance().save();
            }
            catch (...) {}
        }
        res.set_content("{\"status\":\"ok\",\"delay\":" + std::to_string(g_audioDelayMs.load()) + "}", "application/json");
    };
    svr.Post("/api/audio_delay", handleAudioDelay);

    // 9.2. Студийный Noise Gate
    auto handleNoiseGate = [](const httplib::Request& req, httplib::Response& res) {
        bool changed = false;
        if (req.has_param("enabled")) {
            std::string en = req.get_param_value("enabled");
            g_noiseGateEnabled.store(en == "true" || en == "1");
            changed = true;
        }
        if (req.has_param("threshold")) {
            try {
                float th = std::stof(req.get_param_value("threshold"));
                g_noiseGateThreshold.store((std::clamp)(th, 0.001f, 0.2f));
                changed = true;
            }
            catch (...) {}
        }
        if (changed) {
            AudioReceiver::instance().setNoiseGate(g_noiseGateEnabled.load(), g_noiseGateThreshold.load());
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"enabled\":" + std::string(g_noiseGateEnabled.load() ? "true" : "false") + ",\"threshold\":" + std::to_string(g_noiseGateThreshold.load()) + "}", "application/json");
    };
    svr.Post("/api/audio_noisegate", handleNoiseGate);

    // 9.3. Перечисление и выбор устройств ввода звука (Микрофон ПК / Телефон)
    svr.Get("/api/audio/devices", [](const httplib::Request& req, httplib::Response& res) {
        auto devices = AudioReceiver::instance().getAudioDevices();
        std::string currentId = AudioReceiver::instance().getCurrentAudioDevice();
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < devices.size(); ++i) {
            if (i > 0) ss << ",";
            std::string escapedName;
            for (char c : devices[i].name) {
                if (c == '"' || c == '\\') escapedName += '\\';
                escapedName += c;
            }
            std::string escapedId;
            for (char c : devices[i].id) {
                if (c == '"' || c == '\\') escapedId += '\\';
                escapedId += c;
            }
            bool isSel = (devices[i].id == currentId) || 
                         (currentId.empty() && devices[i].id == "phone");
            ss << "{\"id\":\"" << escapedId << "\",\"name\":\"" << escapedName 
               << "\",\"group\":\"" << devices[i].group
               << "\",\"is_default\":" << (devices[i].isDefault ? "true" : "false")
               << ",\"selected\":" << (isSel ? "true" : "false") << "}";
        }
        ss << "]";
        res.set_content(ss.str(), "application/json");
    });

    auto handleAudioDeviceSelect = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("id")) {
            std::string devId = req.get_param_value("id");
            AudioReceiver::instance().setAudioDevice(devId);
            ConfigManager::instance().save();
        }
        std::string currentId = AudioReceiver::instance().getCurrentAudioDevice();
        res.set_content("{\"status\":\"ok\",\"selected_id\":\"" + currentId + "\"}", "application/json");
    };
    svr.Post("/api/audio/device", handleAudioDeviceSelect);

    // 9.4. Перечисление и выбор устройств вывода звука (DirectShow / Windows Default / VB-Cable / Динамики / Наушники)
    svr.Get("/api/audio/output_devices", [](const httplib::Request& req, httplib::Response& res) {
        auto devices = AudioReceiver::instance().getAudioOutputDevices();
        std::string currentId = AudioReceiver::instance().getCurrentAudioOutputDevice();
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < devices.size(); ++i) {
            if (i > 0) ss << ",";
            std::string escapedName;
            for (char c : devices[i].name) {
                if (c == '"' || c == '\\') escapedName += '\\';
                escapedName += c;
            }
            std::string escapedId;
            for (char c : devices[i].id) {
                if (c == '"' || c == '\\') escapedId += '\\';
                escapedId += c;
            }
            bool isSel = (devices[i].id == currentId) || 
                         (currentId.empty() && devices[i].id == "vcam_only");
            ss << "{\"id\":\"" << escapedId << "\",\"name\":\"" << escapedName 
               << "\",\"group\":\"" << devices[i].group
               << "\",\"is_default\":" << (devices[i].isDefault ? "true" : "false")
               << ",\"selected\":" << (isSel ? "true" : "false") << "}";
        }
        ss << "]";
        res.set_content(ss.str(), "application/json");
    });

    auto handleAudioOutputDeviceSelect = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("id")) {
            std::string devId = req.get_param_value("id");
            AudioReceiver::instance().setAudioOutputDevice(devId);
            ConfigManager::instance().save();
        }
        std::string currentId = AudioReceiver::instance().getCurrentAudioOutputDevice();
        res.set_content("{\"status\":\"ok\",\"selected_id\":\"" + currentId + "\"}", "application/json");
    };
    svr.Post("/api/audio/output_device", handleAudioOutputDeviceSelect);

    // 10. Действия телефона
    svr.Post("/api/phone/action/(.*)", [](const httplib::Request& req, httplib::Response& res) {
        std::string actionName = req.matches[1];
        if (actionName == "switch_camera") {
            g_isFrontCamera = !g_isFrontCamera.load();
            g_phoneMaxFps.store(g_isFrontCamera.load() ? 30 : 60);
        }
        else if (actionName == "set_camera_unit") {
            std::string unitId = ConfigManager::extractString(req.body, "id", "");
            if (unitId == "1" || unitId == "front" || unitId == "0.5x" || unitId == "50" || unitId == "macro") {
                g_phoneMaxFps.store(30);
            } else if (unitId == "0" || unitId == "1x") {
                g_phoneMaxFps.store(60);
            }
        }
        else if (actionName == "toggle_mic_mute") {
            g_audioMuted = !g_audioMuted.load();
            AudioReceiver::instance().setMute(g_audioMuted.load());
        }
        else if (actionName == "toggle_privacy") {
            g_privacyShield = !g_privacyShield.load();
            res.set_content("{\"status\":\"ok\",\"privacy\":" + std::string(g_privacyShield.load() ? "true" : "false") + "}", "application/json");
            return;
        }

        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"offline\"}", "application/json");
            return;
        }

        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);

        std::string body = req.body;
        if (body.empty() || body == "{}") {
            body = "{\"action\":\"" + actionName + "\"}";
        }
        else if (body.find("\"action\"") == std::string::npos) {
            size_t pos = body.find('{');
            if (pos != std::string::npos) {
                body.insert(pos + 1, "\"action\":\"" + actionName + "\",");
            }
        }

        std::string path = "/api/action?action=" + actionName;
        auto pRes = cli.Post(path, makePhoneAuthHeaders(phoneHost), body, "application/json");
        if (pRes) {
            res.set_content(pRes->body, "application/json");
        }
        else {
            res.set_content("{\"status\":\"error\",\"message\":\"Телефон не ответил по адресу " + ConfigManager::escapeJsonString(phoneHost) + "\"}", "application/json");
        }
        });

    // 10.1. Ручная экспозиция камеры
    svr.Post("/api/phone/manual_exposure", [](const httplib::Request& req, httplib::Response& res) {
        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"offline\"}", "application/json");
            return;
        }
        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);
        auto pRes = cli.Post("/api/manual_exposure", makePhoneAuthHeaders(phoneHost), req.body, "application/json");
        if (pRes) res.set_content(pRes->body, "application/json");
        else res.set_content("{\"status\":\"error\"}", "application/json");
        });

    // 10.2. Ручной фокус камеры
    svr.Post("/api/phone/manual_focus", [](const httplib::Request& req, httplib::Response& res) {
        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"offline\"}", "application/json");
            return;
        }
        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);
        auto pRes = cli.Post("/api/manual_focus", makePhoneAuthHeaders(phoneHost), req.body, "application/json");
        if (pRes) res.set_content(pRes->body, "application/json");
        else res.set_content("{\"status\":\"error\"}", "application/json");
        });

    // 10.3. Режим баланса белого AWB
    svr.Post("/api/phone/awb", [](const httplib::Request& req, httplib::Response& res) {
        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"offline\"}", "application/json");
            return;
        }
        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);
        auto pRes = cli.Post("/api/awb", makePhoneAuthHeaders(phoneHost), req.body, "application/json");
        if (pRes) res.set_content(pRes->body, "application/json");
        else res.set_content("{\"status\":\"error\"}", "application/json");
        });

    // 11. Список устройств (Discovery)
    svr.Get("/api/devices", [](const httplib::Request&, httplib::Response& res) {
        DeviceDiscoveryService::instance().sendDiscoveryProbe();
        auto list = DeviceDiscoveryService::instance().getActiveDevices();
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < list.size(); ++i) {
            ss << "{\"id\":\"" << ConfigManager::escapeJsonString(list[i].id) << "\","
                << "\"name\":\"" << ConfigManager::escapeJsonString(list[i].name) << "\","
                << "\"ip\":\"" << ConfigManager::escapeJsonString(list[i].ip) << "\","
                << "\"port\":" << list[i].port << "}";
            if (i + 1 < list.size()) ss << ",";
        }
        ss << "]";
        res.set_content(ss.str(), "application/json");
        });

    // 12. Сопряжение устройства
    svr.Post("/api/pair_device", [](const httplib::Request& req, httplib::Response& res) {
        std::string ip = req.has_param("ip") ? req.get_param_value("ip") : ConfigManager::extractString(req.body, "ip", "");

        if (!isPrivateLanIPv4(ip)) {
            res.status = 400;
            res.set_content("{\"status\":\"error\",\"message\":\"Private LAN IPv4 address required\"}", "application/json");
            return;
        }

        httplib::Client cli("http://" + ip + ":8080");
        cli.set_connection_timeout(3, 0);
        cli.set_read_timeout(30, 0);

        char compName[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD size = sizeof(compName);
        GetComputerNameA(compName, &size);

        std::string safeName = ConfigManager::escapeJsonString(std::string(compName));
        std::string payload = "{\"client_name\":\"" + safeName + "\",\"client_id\":\"pc-" + safeName + "\"}";
        auto pRes = cli.Post("/api/pair", payload, "application/json");

        if (pRes) {
            if (pRes->status == 200 && pRes->body.find("\"paired\"") != std::string::npos) {
                std::string token = ConfigManager::extractString(pRes->body, "auth_token", "");
                std::string devName = ip;
                auto activeDevs = DeviceDiscoveryService::instance().getActiveDevices();
                for (const auto& d : activeDevs) {
                    if (d.ip == ip && !d.name.empty()) {
                        devName = d.name;
                        break;
                    }
                }
                ConfigManager::instance().addPairedDevice(devName, ip, token);
                res.set_content(
                    "{\"status\":\"paired\",\"device_name\":\"" + ConfigManager::escapeJsonString(devName) + "\"}",
                    "application/json"
                );
            } else {
                std::string statusVal = ConfigManager::extractString(pRes->body, "status", "error");
                std::string msgVal = ConfigManager::extractString(pRes->body, "message", "Pairing failed");
                res.status = pRes->status;
                res.set_content(
                    "{\"status\":\"" + ConfigManager::escapeJsonString(statusVal) +
                    "\",\"message\":\"" + ConfigManager::escapeJsonString(msgVal) + "\"}",
                    "application/json"
                );
            }
        }
        else {
            res.set_content("{\"status\":\"error\",\"message\":\"Phone did not respond\"}", "application/json");
        }
        });

    // 13. Сброс авторизации на телефоне (Забыть) - асинхронно без зависания UI
    svr.Post("/api/unpair_device", [](const httplib::Request& req, httplib::Response& res) {
        std::string ip = req.has_param("ip") ? req.get_param_value("ip") : ConfigManager::extractString(req.body, "ip", "");
        std::string token = req.has_param("token") ? req.get_param_value("token") : ConfigManager::extractString(req.body, "token", "");
        if (token.empty() && !ip.empty()) {
            token = ConfigManager::instance().getTokenForIp(ip);
        }

        if (!ip.empty() && isPrivateLanIPv4(ip)) {
            ConfigManager::instance().removePairedDevice(ip);

            char compName[MAX_COMPUTERNAME_LENGTH + 1];
            DWORD size = sizeof(compName);
            GetComputerNameA(compName, &size);
            std::string clientId = "pc-" + std::string(compName);

            std::thread([ip, token, clientId]() {
                try {
                    httplib::Client cli("http://" + ip + ":8080");
                    cli.set_connection_timeout(5, 0); // 5 сек надежный таймаут для выхода смартфона из энергосбережения
                    cli.set_read_timeout(5, 0);
                    httplib::Headers hdrs;
                    if (!token.empty()) hdrs.emplace("X-Auth-Token", token);
                    std::string payload = "{\"token\":\"" + ConfigManager::escapeJsonString(token) +
                                          "\",\"client_id\":\"" + ConfigManager::escapeJsonString(clientId) + "\"}";
                    cli.Post("/api/unpair", hdrs, payload, "application/json");
                } catch (...) {}
            }).detach();
        }
        res.set_content("{\"status\":\"ok\"}", "application/json");
        });

    // 13.2. Генерация одноразового QR-токена для мгновенного сопряжения (vcam://pair?...)
    svr.Get("/api/qr_pair_info", [](const httplib::Request&, httplib::Response& res) {
        std::string pairToken = generateLocalSessionToken().substr(0, 32); // 128-bit token
        DeviceDiscoveryService::instance().setPendingQrToken(pairToken, 180);

        std::string localIp = NetworkHelper::getPrimaryLocalIp();
        char compName[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD compSize = sizeof(compName);
        GetComputerNameA(compName, &compSize);
        std::string pcName = compName[0] ? std::string(compName) : "VirtualCamPC";
        if (pcName.size() > 20) pcName.resize(20);

        std::string uri = "vcam://pair?ip=" + localIp + "&port=8888&token=" + pairToken + "&name=" + pcName;
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"ip\":\"" << ConfigManager::escapeJsonString(localIp)
           << "\",\"port\":8888,\"name\":\"" << ConfigManager::escapeJsonString(pcName)
           << "\",\"ttl\":180,\"uri\":\"" << ConfigManager::escapeJsonString(uri) << "\"}";
        res.set_content(ss.str(), "application/json");
    });

    // 13.1. Список доверенных сопряженных устройств (без раскрытия секретного токена в JS)
    svr.Get("/api/paired_devices", [](const httplib::Request&, httplib::Response& res) {
        auto list = ConfigManager::instance().getPairedDevices();
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < list.size(); ++i) {
            ss << "{\"name\":\"" << ConfigManager::escapeJsonString(list[i].name)
               << "\",\"ip\":\"" << ConfigManager::escapeJsonString(list[i].ip)
               << "\",\"paired\":" << (!list[i].token.empty() ? "true" : "false") << "}";
            if (i + 1 < list.size()) ss << ",";
        }
        ss << "]";
        res.set_content(ss.str(), "application/json");
        });

    // 14. Настройки UI (применение и сохранение в конфиг)
    svr.Post("/api/settings", [](const httplib::Request& req, httplib::Response& res) {
        ConfigManager::instance().updateFromJson(req.body);
        res.set_content("{\"status\":\"ok\",\"vcam_active\":true}", "application/json");
        });

    // 14b. Переворот изображения 180°
    auto handleFlip180 = [](const httplib::Request& req, httplib::Response& res) {
        bool changed = false;
        if (req.has_param("enabled")) {
            std::string v = req.get_param_value("enabled");
            g_flip180 = (v == "1" || v == "true");
            changed = true;
        } else if (req.has_param("toggle")) {
            g_flip180 = !g_flip180.load();
            changed = true;
        } else if (!req.body.empty()) {
            if (req.body.find("\"enabled\":true") != std::string::npos || req.body.find("\"flip180\":true") != std::string::npos || req.body.find("\"flip180\": true") != std::string::npos) {
                g_flip180 = true;
                changed = true;
            } else if (req.body.find("\"enabled\":false") != std::string::npos || req.body.find("\"flip180\":false") != std::string::npos || req.body.find("\"flip180\": false") != std::string::npos) {
                g_flip180 = false;
                changed = true;
            }
        }
        if (changed) {
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"flip180\":" + std::string(g_flip180.load() ? "true" : "false") + "}", "application/json");
    };
    svr.Post("/api/flip180", handleFlip180);

    // 14c. Зеркальное отражение камеры (Mirror / Flip Horizontal)
    auto handleMirror = [](const httplib::Request& req, httplib::Response& res) {
        bool changed = false;
        if (req.has_param("enabled")) {
            std::string v = req.get_param_value("enabled");
            g_mirrorEnabled = (v == "1" || v == "true");
            changed = true;
        } else if (req.has_param("toggle")) {
            g_mirrorEnabled = !g_mirrorEnabled.load();
            changed = true;
        } else if (!req.body.empty()) {
            bool currentVal = g_mirrorEnabled.load();
            bool newVal = ConfigManager::extractBool(req.body, "mirror_enabled",
                          ConfigManager::extractBool(req.body, "enabled",
                          ConfigManager::extractBool(req.body, "mirror", currentVal)));
            if (newVal != currentVal) {
                g_mirrorEnabled = newVal;
                changed = true;
            }
        }
        if (changed) {
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"mirror_enabled\":" + std::string(g_mirrorEnabled.load() ? "true" : "false") + "}", "application/json");
    };
    svr.Post("/api/mirror", handleMirror);

    // 15. Чтение конфига (без раскрытия токенов сопряжения)
    svr.Get("/api/get_config", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(ConfigManager::instance().toPublicJson(), "application/json");
        });

    // 16. Запись конфига
    svr.Post("/api/save_file", [](const httplib::Request& req, httplib::Response& res) {
        ConfigManager::instance().updateFromJson(req.body);
        res.set_content("{\"status\":\"ok\"}", "application/json");
        });

    // 16a. Сброс конфига к значениям по умолчанию
    auto handleResetConfig = [](const httplib::Request&, httplib::Response& res) {
        ConfigManager::instance().resetToDefaults();
        ExtraCameraManager::instance().stopAll();
        FrameOverlayPipCompositor::instance().setMainTransform(false, 0.0f, 0.0f, 1.0f, 1.0f);
        FrameOverlayPipCompositor::instance().setBorderEnabled(false);
        FrameOverlayPipCompositor::instance().setBrbMode(false);
        FrameOverlayPipCompositor::instance().setWatermarkText("");
        FrameOverlayPipCompositor::instance().setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
        GpuBackgroundBlur::instance().setEnabled(false);
        GpuBackgroundBlur::instance().setStrength(4);
        StudioOptics::instance().resetAll();
        sendPhoneZoomRatio(1.0f);
        res.set_content(ConfigManager::instance().toPublicJson(), "application/json");
    };
    svr.Post("/api/reset_config", handleResetConfig);

    // 16c. Навигация скинов интерфейса через C++ хост
    auto handleSkinNavigate = [](const httplib::Request& req, httplib::Response& res) {
        std::string skin = ConfigManager::normalizeUiSkin(req.has_param("skin") ? req.get_param_value("skin") : "index4.html");
        int skinId = (skin == "index4.html") ? 4 : ((skin == "index3.html") ? 3 : 2);
        ConfigManager::instance().updateFromJson("{\"ui_skin\":\"" + skin + "\"}");
        if (g_pWindowInstance && g_pWindowInstance->getHwnd()) {
            PostMessageW(g_pWindowInstance->getHwnd(), WM_APP_NAVIGATE_SKIN, skinId, 0);
        }
        res.set_content("{\"status\":\"ok\",\"skin\":\"" + skin + "\"}", "application/json");
    };
    svr.Post("/api/navigate", handleSkinNavigate);

    // 16b. Параметры приложения: трей и консоль (GET & POST)
    auto handleAppSettings = [](const httplib::Request& req, httplib::Response& res) {
        bool changed = false;
        if (req.has_param("close_to_tray")) {
            std::string v = req.get_param_value("close_to_tray");
            g_closeToTray = (v == "1" || v == "true");
            changed = true;
        }
        if (req.has_param("show_console")) {
            std::string v = req.get_param_value("show_console");
            bool b = (v == "1" || v == "true");
            g_app.setConsoleVisible(b);
            g_showConsole = b;
            changed = true;
        }
        if (req.has_param("flip180")) {
            std::string v = req.get_param_value("flip180");
            g_flip180 = (v == "1" || v == "true");
            changed = true;
        }
        if (req.has_param("show_hud_stats")) {
            std::string v = req.get_param_value("show_hud_stats");
            bool b = (v == "1" || v == "true");
            ConfigManager::instance().setShowHudStats(b);
        }
        if (req.has_param("auto_check_updates")) {
            std::string v = req.get_param_value("auto_check_updates");
            bool b = (v == "1" || v == "true");
            ConfigManager::instance().setAutoCheckUpdates(b);
        }
        if (req.has_param("start_with_windows")) {
            std::string v = req.get_param_value("start_with_windows");
            bool b = (v == "1" || v == "true");
            ConfigManager::instance().setStartWithWindows(b);
            changed = true;
        }
        if (req.has_param("allow_legacy_tcp")) {
            std::string v = req.get_param_value("allow_legacy_tcp");
            bool b = (v == "1" || v == "true");
            ConfigManager::instance().setAllowLegacyTcp(b);
        }
        if (changed) {
            ConfigManager::instance().save();
        }
        auto cfg = ConfigManager::instance().get();
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"close_to_tray\":" << (g_closeToTray.load() ? "true" : "false")
           << ",\"show_console\":" << (g_showConsole.load() ? "true" : "false")
           << ",\"flip180\":" << (g_flip180.load() ? "true" : "false")
           << ",\"show_hud_stats\":" << (cfg.show_hud_stats ? "true" : "false")
           << ",\"auto_check_updates\":" << (cfg.auto_check_updates ? "true" : "false")
           << ",\"start_with_windows\":" << (cfg.start_with_windows ? "true" : "false")
           << ",\"allow_legacy_tcp\":" << (cfg.allow_legacy_tcp ? "true" : "false")
           << ",\"pc_mac\":\"" << NetworkHelper::getPrimaryMacAddress() << "\""
           << ",\"pc_ip\":\"" << NetworkHelper::getPrimaryLocalIp() << "\""
           << ",\"win11_vcam_supported\":" << (Win11VirtualCamManager::isSupported() ? "true" : "false")
           << ",\"win11_vcam_active\":" << (Win11VirtualCamManager::instance().isActive() ? "true" : "false")
           << "}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Get("/api/app_settings", [](const httplib::Request&, httplib::Response& res) {
        auto cfg = ConfigManager::instance().get();
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"close_to_tray\":" << (g_closeToTray.load() ? "true" : "false")
           << ",\"show_console\":" << (g_showConsole.load() ? "true" : "false")
           << ",\"flip180\":" << (g_flip180.load() ? "true" : "false")
           << ",\"show_hud_stats\":" << (cfg.show_hud_stats ? "true" : "false")
           << ",\"auto_check_updates\":" << (cfg.auto_check_updates ? "true" : "false")
           << ",\"start_with_windows\":" << (cfg.start_with_windows ? "true" : "false")
           << ",\"allow_legacy_tcp\":" << (cfg.allow_legacy_tcp ? "true" : "false")
           << ",\"pc_mac\":\"" << NetworkHelper::getPrimaryMacAddress() << "\""
           << ",\"pc_ip\":\"" << NetworkHelper::getPrimaryLocalIp() << "\""
           << ",\"win11_vcam_supported\":" << (Win11VirtualCamManager::isSupported() ? "true" : "false")
           << ",\"win11_vcam_active\":" << (Win11VirtualCamManager::instance().isActive() ? "true" : "false")
           << "}";
        res.set_content(ss.str(), "application/json");
    });
    svr.Post("/api/app_settings", handleAppSettings);

    // 17.1. Мгновенный запуск звука наводки GSM 2G (Входящий вызов)
    svr.Post("/api/troll/gsm_burst", [](const httplib::Request& req, httplib::Response& res) {
        AudioReceiver::instance().triggerGsmBurst();
        res.set_content("{\"status\":\"ok\",\"burst\":true}", "application/json");
    });

    // 17. Эндпоинт приколов (Troll FX) — 5 FPS, пиксели, глитчи, биткраш, пересвет, GSM 2G, рация, робот, CCTV, лаги
    auto handleTroll = [](const httplib::Request& req, httplib::Response& res) {
        bool changed = false;
        if (req.has_param("fps_5")) {
            g_trollFpsLimit = (req.get_param_value("fps_5") == "1");
            changed = true;
        }
        if (req.has_param("pixelate")) {
            try { g_trollPixelate = std::stoi(req.get_param_value("pixelate")); changed = true; } catch (...) {}
        }
        if (req.has_param("glitch")) {
            g_trollGlitch = (req.get_param_value("glitch") == "1");
            changed = true;
        }
        if (req.has_param("bitcrush")) {
            g_trollBitcrush = (req.get_param_value("bitcrush") == "1");
            changed = true;
        }
        if (req.has_param("overexposure")) {
            g_trollOverexposure = (req.get_param_value("overexposure") == "1");
            changed = true;
        }
        if (req.has_param("gsm_voice")) {
            g_trollGsmVoice = (req.get_param_value("gsm_voice") == "1");
            changed = true;
        }
        if (req.has_param("walkie_talkie")) {
            g_trollWalkieTalkie = (req.get_param_value("walkie_talkie") == "1");
            changed = true;
        }
        if (req.has_param("robot_voice")) {
            g_trollRobotVoice = (req.get_param_value("robot_voice") == "1");
            changed = true;
        }
        if (req.has_param("cctv")) {
            g_trollCctv = (req.get_param_value("cctv") == "1");
            changed = true;
        }
        if (req.has_param("fake_lag")) {
            g_trollFakeLag = (req.get_param_value("fake_lag") == "1");
            changed = true;
        }
        if (changed) {
            ConfigManager::instance().save();
        }

        std::ostringstream ss;
        ss << "{\"status\":\"ok\","
           << "\"fps_5\":" << (g_trollFpsLimit.load() ? "1" : "0") << ","
           << "\"pixelate\":" << g_trollPixelate.load() << ","
           << "\"glitch\":" << (g_trollGlitch.load() ? "1" : "0") << ","
           << "\"bitcrush\":" << (g_trollBitcrush.load() ? "1" : "0") << ","
           << "\"overexposure\":" << (g_trollOverexposure.load() ? "1" : "0") << ","
           << "\"gsm_voice\":" << (g_trollGsmVoice.load() ? "1" : "0") << ","
           << "\"walkie_talkie\":" << (g_trollWalkieTalkie.load() ? "1" : "0") << ","
           << "\"robot_voice\":" << (g_trollRobotVoice.load() ? "1" : "0") << ","
           << "\"cctv\":" << (g_trollCctv.load() ? "1" : "0") << ","
           << "\"fake_lag\":" << (g_trollFakeLag.load() ? "1" : "0") << "}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Get("/api/troll", [](const httplib::Request&, httplib::Response& res) {
        std::ostringstream ss;
        ss << "{\"status\":\"ok\","
           << "\"fps_5\":" << (g_trollFpsLimit.load() ? "1" : "0") << ","
           << "\"pixelate\":" << g_trollPixelate.load() << ","
           << "\"glitch\":" << (g_trollGlitch.load() ? "1" : "0") << ","
           << "\"bitcrush\":" << (g_trollBitcrush.load() ? "1" : "0") << ","
           << "\"overexposure\":" << (g_trollOverexposure.load() ? "1" : "0") << ","
           << "\"gsm_voice\":" << (g_trollGsmVoice.load() ? "1" : "0") << ","
           << "\"walkie_talkie\":" << (g_trollWalkieTalkie.load() ? "1" : "0") << ","
           << "\"robot_voice\":" << (g_trollRobotVoice.load() ? "1" : "0") << ","
           << "\"cctv\":" << (g_trollCctv.load() ? "1" : "0") << ","
           << "\"fake_lag\":" << (g_trollFakeLag.load() ? "1" : "0") << "}";
        res.set_content(ss.str(), "application/json");
    });
    svr.Post("/api/troll", handleTroll);

    // 18. Studio Optics: Цветокоррекция & 3D LUT (GET & POST)
    auto handleOpticsColor = [](const httplib::Request& req, httplib::Response& res) {
        auto& optics = StudioOptics::instance();
        if (req.has_param("brightness")) {
            try { optics.setBrightness(std::stoi(req.get_param_value("brightness"))); } catch (...) {}
        }
        if (req.has_param("contrast")) {
            try { optics.setContrast(std::stoi(req.get_param_value("contrast"))); } catch (...) {}
        }
        if (req.has_param("saturation")) {
            try { optics.setSaturation(std::stoi(req.get_param_value("saturation"))); } catch (...) {}
        }
        if (req.has_param("temp")) {
            try { optics.setColorTemp(std::stoi(req.get_param_value("temp"))); } catch (...) {}
        }
        if (req.has_param("preset")) {
            try { optics.setLutPreset(std::stoi(req.get_param_value("preset"))); } catch (...) {}
        }
        ConfigManager::instance().save();
        res.set_content("{\"status\":\"ok\"}", "application/json");
    };
    svr.Post("/api/optics/color", handleOpticsColor);

    // 19. Studio Optics: Digital Zoom & Framing (GET & POST)
    auto handleOpticsZoom = [](const httplib::Request& req, httplib::Response& res) {
        auto& optics = StudioOptics::instance();
        if (req.has_param("zoom")) {
            try { optics.setZoom(std::stof(req.get_param_value("zoom"))); } catch (...) {}
        }
        if (req.has_param("pan_x") && req.has_param("pan_y")) {
            try {
                optics.setPan(std::stof(req.get_param_value("pan_x")), std::stof(req.get_param_value("pan_y")));
            } catch (...) {}
        }
        ConfigManager::instance().save();
        res.set_content("{\"status\":\"ok\"}", "application/json");
    };
    svr.Post("/api/optics/zoom", handleOpticsZoom);

    // 20. Studio Optics: Получение текущего состояния
    svr.Get("/api/optics/get", [](const httplib::Request&, httplib::Response& res) {
        auto& optics = StudioOptics::instance();
        std::ostringstream ss;
        ss << "{"
           << "\"brightness\":" << optics.getBrightness() << ","
           << "\"contrast\":" << optics.getContrast() << ","
           << "\"saturation\":" << optics.getSaturation() << ","
           << "\"temp\":" << optics.getColorTemp() << ","
           << "\"preset\":" << optics.getLutPreset() << ","
           << "\"zoom\":" << optics.getZoom() << ","
           << "\"pan_x\":" << optics.getPanX() << ","
           << "\"pan_y\":" << optics.getPanY()
           << "}";
        res.set_content(ss.str(), "application/json");
        });

    // 21. Studio Optics: Сброс настроек к дефолтным (GET & POST)
    auto handleOpticsReset = [](const httplib::Request&, httplib::Response& res) {
        StudioOptics::instance().resetAll();
        sendPhoneZoomRatio(1.0f);
        res.set_content("{\"status\":\"ok\"}", "application/json");
    };
    svr.Post("/api/optics/reset", handleOpticsReset);

    // 22. Переключение оптической линзы смартфона (0.5x, 1x, 2x/3x) (GET & POST)
    auto handlePhoneLens = [](const httplib::Request& req, httplib::Response& res) {
        std::string lens = req.has_param("lens") ? req.get_param_value("lens") : "1x";
        if (lens == "front" || lens == "0.5x" || lens == "macro") {
            g_phoneMaxFps.store(30);
        } else if (lens == "1x") {
            g_phoneMaxFps.store(60);
        }
        if (!g_isStreamActive.load()) {
            res.set_content("{\"status\":\"ok\",\"lens\":\"" + ConfigManager::escapeJsonString(lens) + "\"}", "application/json");
            return;
        }
        std::string phoneHost = getPhoneHost();
        httplib::Client cli("http://" + phoneHost + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);

        std::string body = "{\"action\":\"set_lens\",\"lens\":\"" + ConfigManager::escapeJsonString(lens) + "\"}";
        auto pRes = cli.Post("/api/action", makePhoneAuthHeaders(phoneHost), body, "application/json");
        if (pRes) {
            res.set_content(pRes->body, "application/json");
        } else {
            res.set_content("{\"status\":\"ok\",\"lens\":\"" + ConfigManager::escapeJsonString(lens) + "\"}", "application/json");
        }
    };
    svr.Post("/api/phone/lens", handlePhoneLens);

    // 22.1. Аппаратный зум камеры смартфона (Camera2 Zoom Ratio до 100x) (GET & POST)
    auto handlePhoneZoom = [](const httplib::Request& req, httplib::Response& res) {
        std::string ratioStr = req.has_param("ratio") ? req.get_param_value("ratio") : "1.0";
        float ratioVal = 1.0f;
        try {
            ratioVal = std::stof(ratioStr);
            if (!std::isfinite(ratioVal)) ratioVal = 1.0f;
        } catch (...) {
            ratioVal = 1.0f;
        }
        auto [ok, body] = sendPhoneZoomRatio(ratioVal);
        (void)ok;
        res.set_content(body, "application/json");
    };
    svr.Post("/api/phone/zoom", handlePhoneZoom);

    // 23. AI Шумоподавление клавиатуры и фона (RNNoise AI)
    auto handleAiNoise = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("enabled")) {
            std::string en = req.get_param_value("enabled");
            g_aiNoiseEnabled.store(en == "true" || en == "1");
            AudioReceiver::instance().setAiNoise(g_aiNoiseEnabled.load());
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"enabled\":" + std::string(g_aiNoiseEnabled.load() ? "true" : "false") + "}", "application/json");
    };
    svr.Post("/api/audio_ai_noise", handleAiNoise);

    // 24. Auto-Gain Control (AGC)
    auto handleAgc = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("enabled")) {
            std::string en = req.get_param_value("enabled");
            g_agcEnabled.store(en == "true" || en == "1");
            AudioReceiver::instance().setAgc(g_agcEnabled.load());
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"enabled\":" + std::string(g_agcEnabled.load() ? "true" : "false") + "}", "application/json");
    };
    svr.Post("/api/audio_agc", handleAgc);

    // 25. Подавление механических щелчков (De-clicker)
    auto handleDeclicker = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("enabled")) {
            std::string en = req.get_param_value("enabled");
            g_declickerEnabled.store(en == "true" || en == "1");
            AudioReceiver::instance().setDeclicker(g_declickerEnabled.load());
            ConfigManager::instance().save();
        }
        res.set_content("{\"status\":\"ok\",\"enabled\":" + std::string(g_declickerEnabled.load() ? "true" : "false") + "}", "application/json");
    };
    svr.Post("/api/audio_declicker", handleDeclicker);

    // 26. 3-полосный параметрический EQ
    auto handleAudioEq = [](const httplib::Request& req, httplib::Response& res) {
        auto parseEqDb = [](const std::string& s, float& out) -> bool {
            try {
                float v = std::stof(s);
                if (!std::isfinite(v)) return false;
                out = (std::clamp)(v, -15.0f, 15.0f);
                return true;
            } catch (...) {
                return false;
            }
        };
        bool changed = false;
        float val = 0.0f;
        if (req.has_param("low") && parseEqDb(req.get_param_value("low"), val)) {
            g_eqLowDb.store(val);
            changed = true;
        }
        if (req.has_param("mid") && parseEqDb(req.get_param_value("mid"), val)) {
            g_eqMidDb.store(val);
            changed = true;
        }
        if (req.has_param("high") && parseEqDb(req.get_param_value("high"), val)) {
            g_eqHighDb.store(val);
            changed = true;
        }
        if (changed) {
            AudioReceiver::instance().setEq(g_eqLowDb.load(), g_eqMidDb.load(), g_eqHighDb.load());
            ConfigManager::instance().save();
        }

        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"low\":" << g_eqLowDb.load()
           << ",\"mid\":" << g_eqMidDb.load()
           << ",\"high\":" << g_eqHighDb.load() << "}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Post("/api/audio_eq", handleAudioEq);

    // 27. GPU Размытие фона (ONNX Runtime DirectML + встроенный Portrait Bokeh)
    svr.Post("/api/bg_blur", [](const httplib::Request& req, httplib::Response& res) {
        auto& blur = GpuBackgroundBlur::instance();
        if (req.has_param("enabled")) {
            std::string en = req.get_param_value("enabled");
            blur.setEnabled(en == "true" || en == "1");
        }
        if (req.has_param("strength")) {
            try { blur.setStrength(std::stoi(req.get_param_value("strength"))); } catch (...) {}
        }
        ConfigManager::instance().setBgBlurConfig(blur.isEnabled(), blur.getStrength());
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"enabled\":" << (blur.isEnabled() ? "true" : "false")
           << ",\"strength\":" << blur.getStrength()
           << ",\"onnx_directml\":" << (blur.isOnnxAvailable() ? "true" : "false") << "}";
        res.set_content(ss.str(), "application/json");
    });

    auto serializeWatermarkTransform = []() -> std::string {
        auto wm = FrameOverlayPipCompositor::instance().getWatermarkTransform();
        std::ostringstream ss;
        ss << "{\"text\":\"" << ConfigManager::escapeJsonString(wm.text)
           << "\",\"custom\":" << (wm.custom ? "true" : "false")
           << ",\"x\":" << wm.actualX
           << ",\"y\":" << wm.actualY
           << ",\"w\":" << wm.actualW
           << ",\"h\":" << wm.actualH
           << ",\"scale\":" << wm.scale << "}";
        return ss.str();
    };

    // 27.1. Оверлеи в кадре (BRB «Скоро вернусь», рамка вебки, водяной знак)
    svr.Post("/api/overlay", [serializeWatermarkTransform](const httplib::Request& req, httplib::Response& res) {
        auto& ov = FrameOverlayPipCompositor::instance();
        bool changedBasicOverlay = false;
        if (req.has_param("brb")) {
            std::string v = req.get_param_value("brb");
            ov.setBrbMode(v == "true" || v == "1");
        }
        if (req.has_param("border")) {
            std::string v = req.get_param_value("border");
            ov.setBorderEnabled(v == "true" || v == "1");
            changedBasicOverlay = true;
        }
        if (req.has_param("text")) {
            ov.setWatermarkText(req.get_param_value("text"));
            changedBasicOverlay = true;
        } else if (!req.body.empty() && req.body.find("\"text\"") != std::string::npos) {
            ov.setWatermarkText(ConfigManager::extractString(req.body, "text", ""));
            changedBasicOverlay = true;
        }
        if (changedBasicOverlay) {
            ConfigManager::instance().setOverlayConfig(ov.isBorderEnabled(), ov.getWatermarkText());
        }
        if (req.has_param("reset_wm") && (req.get_param_value("reset_wm") == "true" || req.get_param_value("reset_wm") == "1")) {
            ov.setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
            ConfigManager::instance().setWatermarkTransform(false, 0.0f, 0.0f, 1.0f);
        } else if (req.has_param("wm_x") || req.has_param("wm_y") || req.has_param("wm_scale")) {
            auto cur = ov.getWatermarkTransform();
            float nx = cur.custom ? cur.x : cur.actualX;
            float ny = cur.custom ? cur.y : cur.actualY;
            float nscale = cur.scale;
            try {
                if (req.has_param("wm_x")) nx = std::stof(req.get_param_value("wm_x"));
                if (req.has_param("wm_y")) ny = std::stof(req.get_param_value("wm_y"));
                if (req.has_param("wm_scale")) nscale = std::stof(req.get_param_value("wm_scale"));
                ov.setWatermarkTransform(true, nx, ny, nscale);
                const bool shouldCommit = !req.has_param("commit") || (req.get_param_value("commit") != "0" && req.get_param_value("commit") != "false");
                if (shouldCommit) {
                    auto updated = ov.getWatermarkTransform();
                    ConfigManager::instance().setWatermarkTransform(updated.custom, updated.x, updated.y, updated.scale);
                }
            } catch (...) {}
        }
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"brb\":" << (ov.isBrbMode() ? "true" : "false")
           << ",\"border\":" << (ov.isBorderEnabled() ? "true" : "false")
           << ",\"text\":\"" << ConfigManager::escapeJsonString(ov.getWatermarkText()) << "\""
           << ",\"watermark\":" << serializeWatermarkTransform() << "}";
        res.set_content(ss.str(), "application/json");
    });

    // 27.2. Хук подключения дополнительного телефона + API неограниченного числа дополнительных камер
    ExtraCameraManager::instance().setPhoneConnectHook(
        [](const std::string& phoneIp, const std::string& devName) -> std::pair<bool, std::string> {
            if (!isPrivateLanIPv4(phoneIp)) return { false, "" };
            std::string authToken = ConfigManager::instance().getTokenForDevice(
                phoneIp, devName == phoneIp ? "" : devName);

            httplib::Client cli("http://" + phoneIp + ":8080");
            cli.set_connection_timeout(1, 500000);
            cli.set_read_timeout(3, 0);

            char compName[MAX_COMPUTERNAME_LENGTH + 1] = {};
            DWORD compSize = sizeof(compName);
            GetComputerNameA(compName, &compSize);
            std::string safeCompName = ConfigManager::escapeJsonString(std::string(compName));
            std::string mac = NetworkHelper::getPrimaryMacAddress();
            std::string localIp = NetworkHelper::getPrimaryLocalIp();
            std::string payload = "{\"mode\":\"wifi\",\"auth_token\":\"" + ConfigManager::escapeJsonString(authToken) +
                                  "\",\"client_id\":\"pc-" + safeCompName +
                                  "\",\"client_name\":\"" + safeCompName +
                                  "\",\"pc_mac\":\"" + ConfigManager::escapeJsonString(mac) +
                                  "\",\"pc_ip\":\"" + ConfigManager::escapeJsonString(localIp) + "\"}";
            auto pRes = cli.Post("/api/connect", payload, "application/json");
            if (pRes && pRes->status == 200 && pRes->body.find("\"connected\"") != std::string::npos) {
                std::string returnedToken = ConfigManager::extractString(pRes->body, "auth_token", "");
                std::string effectiveToken = !returnedToken.empty() ? returnedToken : authToken;
                if (!effectiveToken.empty()) {
                    ConfigManager::instance().addPairedDevice(devName.empty() ? phoneIp : devName, phoneIp, effectiveToken);
                }
                return { true, effectiveToken };
            }
            return { false, "" };
        });

    auto persistExtraCameras = []() {
        auto layers = FrameOverlayPipCompositor::instance().getLayersSnapshot();
        std::vector<SavedExtraCameraConfig> saved;
        saved.reserve(layers.size());
        for (const auto& l : layers) {
            SavedExtraCameraConfig item;
            item.source_type = l.sourceType;
            item.source_id = l.sourceId;
            item.name = l.name;
            item.visible = l.visible;
            item.corner = l.corner;
            item.scale = l.scalePct;
            item.custom_pos = l.customPos;
            item.x = l.customPos ? l.posX : l.rectX;
            item.y = l.customPos ? l.posY : l.rectY;
            item.custom_size = l.customSize;
            item.w = l.customSize ? l.customW : l.rectW;
            item.h = l.customSize ? l.customH : l.rectH;
            saved.push_back(std::move(item));
        }
        ConfigManager::instance().setExtraCameras(saved);
    };

    // Автоматическое восстановление положения основного видеопотока, размытия, оверлеев и доп. камер при запуске
    {
        auto cfgSnap = ConfigManager::instance().get();
        GpuBackgroundBlur::instance().setEnabled(cfgSnap.bg_blur_enabled);
        GpuBackgroundBlur::instance().setStrength(cfgSnap.bg_blur_strength);
        FrameOverlayPipCompositor::instance().setBorderEnabled(cfgSnap.overlay_border);
        if (!cfgSnap.overlay_watermark.empty()) {
            FrameOverlayPipCompositor::instance().setWatermarkText(cfgSnap.overlay_watermark);
        }
        if (cfgSnap.overlay_wm_custom) {
            FrameOverlayPipCompositor::instance().setWatermarkTransform(
                true, cfgSnap.overlay_wm_x, cfgSnap.overlay_wm_y, cfgSnap.overlay_wm_scale);
        }
        if (cfgSnap.main_custom_rect) {
            FrameOverlayPipCompositor::instance().setMainTransform(
                true, cfgSnap.main_x, cfgSnap.main_y, cfgSnap.main_w, cfgSnap.main_h);
        }
        auto savedExtra = ConfigManager::instance().getExtraCameras();
        for (const auto& cam : savedExtra) {
            std::string restoredId = ExtraCameraManager::instance().addLayer(
                cam.source_type, cam.source_id, cam.name, cam.corner, cam.scale);
            if (!restoredId.empty()) {
                FrameOverlayPipCompositor::instance().updateLayerSettings(
                    restoredId,
                    cam.visible ? 1 : 0,
                    -1,
                    -1,
                    -1,
                    cam.custom_pos ? cam.x : -1.0f,
                    cam.custom_pos ? cam.y : -1.0f,
                    cam.custom_size ? cam.w : -1.0f,
                    cam.custom_size ? cam.h : -1.0f);
            }
        }
    }

    auto serializeMainTransform = []() -> std::string {
        auto mt = FrameOverlayPipCompositor::instance().getMainTransform();
        std::ostringstream ss;
        ss << "{\"custom\":" << (mt.custom ? "true" : "false")
           << ",\"x\":" << mt.actualX
           << ",\"y\":" << mt.actualY
           << ",\"w\":" << mt.actualW
           << ",\"h\":" << mt.actualH << "}";
        return ss.str();
    };

    svr.Get("/api/main_transform", [serializeMainTransform](const httplib::Request&, httplib::Response& res) {
        res.set_content("{\"status\":\"ok\",\"main_transform\":" + serializeMainTransform() + "}", "application/json");
    });

    svr.Post("/api/main_transform", [serializeMainTransform](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("reset") && (req.get_param_value("reset") == "true" || req.get_param_value("reset") == "1")) {
            FrameOverlayPipCompositor::instance().setMainTransform(false, 0.0f, 0.0f, 1.0f, 1.0f);
            ConfigManager::instance().setMainTransform(false, 0.0f, 0.0f, 1.0f, 1.0f);
        } else if (req.has_param("x") && req.has_param("y") && req.has_param("w") && req.has_param("h")) {
            try {
                float x = std::stof(req.get_param_value("x"));
                float y = std::stof(req.get_param_value("y"));
                float w = std::stof(req.get_param_value("w"));
                float h = std::stof(req.get_param_value("h"));
                FrameOverlayPipCompositor::instance().setMainTransform(true, x, y, w, h);
                auto mt = FrameOverlayPipCompositor::instance().getMainTransform();
                ConfigManager::instance().setMainTransform(mt.custom, mt.x, mt.y, mt.w, mt.h);
            } catch (...) {}
        }
        res.set_content("{\"status\":\"ok\",\"main_transform\":" + serializeMainTransform() + "}", "application/json");
    });

    auto serializeExtraLayers = []() -> std::string {
        auto layers = FrameOverlayPipCompositor::instance().getLayersSnapshot();
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < layers.size(); ++i) {
            if (i > 0) ss << ",";
            ss << "{\"id\":\"" << ConfigManager::escapeJsonString(layers[i].id)
               << "\",\"source_type\":\"" << ConfigManager::escapeJsonString(layers[i].sourceType)
               << "\",\"source_id\":\"" << ConfigManager::escapeJsonString(layers[i].sourceId)
               << "\",\"name\":\"" << ConfigManager::escapeJsonString(layers[i].name)
               << "\",\"visible\":" << (layers[i].visible ? "true" : "false")
               << ",\"corner\":" << layers[i].corner
               << ",\"scale\":" << layers[i].scalePct
               << ",\"rotation\":" << layers[i].rotation
               << ",\"custom_pos\":" << (layers[i].customPos ? "true" : "false")
               << ",\"x\":" << layers[i].rectX
               << ",\"y\":" << layers[i].rectY
               << ",\"w\":" << layers[i].rectW
               << ",\"h\":" << layers[i].rectH
               << ",\"live\":" << (layers[i].live ? "true" : "false")
               << ",\"status\":\"" << ConfigManager::escapeJsonString(layers[i].status) << "\"}";
        }
        ss << "]";
        return ss.str();
    };

    // Список всех доступных источников для дополнительных камер (телефоны Wi-Fi + камеры ПК)
    svr.Get("/api/extra_cameras/sources", [](const httplib::Request&, httplib::Response& res) {
        auto pcCams = SecondaryCameraCapture::enumerateCameras();
        auto activePhones = DeviceDiscoveryService::instance().getActiveDevices();
        auto pairedPhones = ConfigManager::instance().get().paired_devices;

        std::string primaryIp;
        {
            std::lock_guard<std::mutex> lock(g_app.targetMutex);
            primaryIp = g_targetIp;
        }

        // Объединяем найденные онлайн и сопряжённые телефоны без дубликатов по IP
        struct PhoneSourceItem {
            std::string ip;
            std::string name;
            bool online = false;
            bool isPrimary = false;
        };
        std::vector<PhoneSourceItem> phones;
        for (const auto& d : activePhones) {
            if (d.ip.empty()) continue;
            phones.push_back({ d.ip, d.name.empty() ? d.ip : d.name, true, d.ip == primaryIp });
        }
        for (const auto& p : pairedPhones) {
            if (p.ip.empty()) continue;
            bool exists = false;
            for (const auto& existing : phones) {
                if (existing.ip == p.ip) { exists = true; break; }
            }
            if (!exists) {
                phones.push_back({ p.ip, p.name.empty() ? p.ip : p.name, false, p.ip == primaryIp });
            }
        }

        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"phones\":[";
        for (size_t i = 0; i < phones.size(); ++i) {
            if (i > 0) ss << ",";
            ss << "{\"id\":\"" << ConfigManager::escapeJsonString(phones[i].ip)
               << "\",\"ip\":\"" << ConfigManager::escapeJsonString(phones[i].ip)
               << "\",\"name\":\"" << ConfigManager::escapeJsonString(phones[i].name)
               << "\",\"online\":" << (phones[i].online ? "true" : "false")
               << ",\"is_primary\":" << (phones[i].isPrimary ? "true" : "false") << "}";
        }
        ss << "],\"pc_cameras\":[";
        for (size_t i = 0; i < pcCams.size(); ++i) {
            if (i > 0) ss << ",";
            ss << "{\"id\":\"" << ConfigManager::escapeJsonString(pcCams[i].id)
               << "\",\"name\":\"" << ConfigManager::escapeJsonString(pcCams[i].name) << "\"}";
        }
        ss << "]}";
        res.set_content(ss.str(), "application/json");
    });

    // Текущий список добавленных дополнительных камер + трансформация основного потока
    svr.Get("/api/extra_cameras", [serializeExtraLayers, serializeMainTransform, serializeWatermarkTransform](const httplib::Request&, httplib::Response& res) {
        res.set_content("{\"status\":\"ok\",\"primary_streaming\":" +
                        std::string(g_isStreamActive.load() ? "true" : "false") +
                        ",\"layers\":" + serializeExtraLayers() +
                        ",\"main_transform\":" + serializeMainTransform() +
                        ",\"watermark\":" + serializeWatermarkTransform() + "}", "application/json");
    });

    // Добавить дополнительную камеру (телефон или камеру ПК)
    svr.Post("/api/extra_cameras/add", [serializeExtraLayers, persistExtraCameras](const httplib::Request& req, httplib::Response& res) {
        std::string sourceType = req.has_param("source_type")
            ? req.get_param_value("source_type")
            : ConfigManager::extractString(req.body, "source_type", "pc");
        std::string sourceId = req.has_param("source_id")
            ? req.get_param_value("source_id")
            : ConfigManager::extractString(req.body, "source_id", "");
        std::string name = req.has_param("name")
            ? req.get_param_value("name")
            : ConfigManager::extractString(req.body, "name", "");

        if (sourceType != "pc" && sourceType != "phone") {
            res.status = 400;
            res.set_content("{\"status\":\"error\",\"message\":\"Invalid source_type\"}", "application/json");
            return;
        }
        if (sourceType == "phone") {
            if (!isPrivateLanIPv4(sourceId)) {
                res.status = 400;
                res.set_content("{\"status\":\"error\",\"message\":\"Укажите корректный локальный IP телефона\"}", "application/json");
                return;
            }
            // Проверка конфликта: нельзя подключать тот же телефон дважды по TCP:8554
            std::string activePrimaryIp;
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                activePrimaryIp = g_targetIp;
            }
            if (g_isStreamActive.load() && sourceId == activePrimaryIp) {
                res.status = 409;
                res.set_content("{\"status\":\"error\",\"message\":\"Этот телефон уже подключён как основная камера\"}", "application/json");
                return;
            }
            auto curLayers = FrameOverlayPipCompositor::instance().getLayersSnapshot();
            for (const auto& l : curLayers) {
                if (l.sourceType == "phone" && l.sourceId == sourceId) {
                    res.status = 409;
                    res.set_content("{\"status\":\"error\",\"message\":\"Этот телефон уже добавлен в дополнительные камеры\"}", "application/json");
                    return;
                }
            }
        } else if (sourceType == "pc") {
            auto curLayers = FrameOverlayPipCompositor::instance().getLayersSnapshot();
            for (const auto& l : curLayers) {
                if (l.sourceType == "pc" && l.sourceId == sourceId) {
                    res.status = 409;
                    res.set_content("{\"status\":\"error\",\"message\":\"Эта камера ПК уже добавлена\"}", "application/json");
                    return;
                }
            }
        }
        if (sourceId.empty()) {
            res.status = 400;
            res.set_content("{\"status\":\"error\",\"message\":\"Выберите источник камеры\"}", "application/json");
            return;
        }

        // Автовыбор свободного угла по умолчанию
        auto existing = FrameOverlayPipCompositor::instance().getLayersSnapshot();
        int corner = static_cast<int>(existing.size() % 4);
        int scale = 28;
        if (req.has_param("corner")) {
            try { corner = std::stoi(req.get_param_value("corner")); } catch (...) {}
        }
        if (req.has_param("scale")) {
            try { scale = std::stoi(req.get_param_value("scale")); } catch (...) {}
        }

        std::string newId = ExtraCameraManager::instance().addLayer(sourceType, sourceId, name, corner, scale);
        persistExtraCameras();
        res.set_content("{\"status\":\"ok\",\"id\":\"" + ConfigManager::escapeJsonString(newId) +
                        "\",\"layers\":" + serializeExtraLayers() + "}", "application/json");
    });

    // Обновить параметры слоя (видимость, позиция, масштаб)
    svr.Post("/api/extra_cameras/update", [serializeExtraLayers, persistExtraCameras](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.has_param("id") ? req.get_param_value("id") : ConfigManager::extractString(req.body, "id", "");
        int visOpt = -1, cornerOpt = -1, scaleOpt = -1, rotOpt = -1;
        float posXOpt = -1.0f, posYOpt = -1.0f, wOpt = -1.0f, hOpt = -1.0f;
        if (req.has_param("visible")) {
            std::string v = req.get_param_value("visible");
            visOpt = (v == "true" || v == "1") ? 1 : 0;
        }
        if (req.has_param("corner")) {
            try { cornerOpt = std::stoi(req.get_param_value("corner")); } catch (...) {}
        }
        if (req.has_param("scale")) {
            try { scaleOpt = std::stoi(req.get_param_value("scale")); } catch (...) {}
        }
        if (req.has_param("rotation")) {
            try { rotOpt = std::stoi(req.get_param_value("rotation")); } catch (...) {}
        }
        if (req.has_param("x") && req.has_param("y")) {
            try {
                posXOpt = std::stof(req.get_param_value("x"));
                posYOpt = std::stof(req.get_param_value("y"));
            } catch (...) {}
        }
        if (req.has_param("w") && req.has_param("h")) {
            try {
                wOpt = std::stof(req.get_param_value("w"));
                hOpt = std::stof(req.get_param_value("h"));
            } catch (...) {}
        }
        FrameOverlayPipCompositor::instance().updateLayerSettings(id, visOpt, cornerOpt, scaleOpt, rotOpt, posXOpt, posYOpt, wOpt, hOpt);
        persistExtraCameras();
        res.set_content("{\"status\":\"ok\",\"layers\":" + serializeExtraLayers() + "}", "application/json");
    });

    // Независимое управление конкретным дополнительным телефоном (переключение камеры, вспышка) без влияния на основной
    svr.Post("/api/extra_cameras/phone_action", [](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.has_param("id") ? req.get_param_value("id") : ConfigManager::extractString(req.body, "id", "");
        std::string action = req.has_param("action") ? req.get_param_value("action") : ConfigManager::extractString(req.body, "action", "");
        std::string srcType;
        std::string phoneIp = ExtraCameraManager::instance().getSourceIdForLayer(id, &srcType);
        if (srcType != "phone" || !isPrivateLanIPv4(phoneIp) || action.empty()) {
            res.status = 400;
            res.set_content("{\"status\":\"error\",\"message\":\"Invalid extra phone target\"}", "application/json");
            return;
        }
        httplib::Client cli("http://" + phoneIp + ":8080");
        cli.set_connection_timeout(1, 500000);
        cli.set_read_timeout(1, 500000);
        std::string body = "{\"action\":\"" + ConfigManager::escapeJsonString(action) + "\"}";
        auto pRes = cli.Post("/api/action?action=" + action, makePhoneAuthHeaders(phoneIp), body, "application/json");
        if (pRes) {
            res.set_content(pRes->body, "application/json");
        } else {
            res.set_content("{\"status\":\"error\",\"message\":\"Extra phone offline\"}", "application/json");
        }
    });

    // Удалить дополнительную камеру
    svr.Post("/api/extra_cameras/remove", [serializeExtraLayers, persistExtraCameras](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.has_param("id") ? req.get_param_value("id") : ConfigManager::extractString(req.body, "id", "");
        ExtraCameraManager::instance().removeLayer(id);
        persistExtraCameras();
        res.set_content("{\"status\":\"ok\",\"layers\":" + serializeExtraLayers() + "}", "application/json");
    });

    // Изменить порядок слоёв (Z-order: dir=up / down)
    svr.Post("/api/extra_cameras/reorder", [serializeExtraLayers, persistExtraCameras](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.has_param("id") ? req.get_param_value("id") : ConfigManager::extractString(req.body, "id", "");
        std::string dir = req.has_param("dir") ? req.get_param_value("dir") : ConfigManager::extractString(req.body, "dir", "");
        int delta = (dir == "up") ? 1 : ((dir == "down") ? -1 : 0);
        FrameOverlayPipCompositor::instance().moveLayerOrder(id, delta);
        persistExtraCameras();
        res.set_content("{\"status\":\"ok\",\"layers\":" + serializeExtraLayers() + "}", "application/json");
    });

    // 27.2b. Legacy-совместимость: список камер ПК
    svr.Get("/api/pip/devices", [](const httplib::Request&, httplib::Response& res) {
        auto cams = SecondaryCameraCapture::enumerateCameras();
        std::string activeId = SecondaryCameraCapture::instance().getActiveDeviceId();
        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"active_id\":\"" << ConfigManager::escapeJsonString(activeId) << "\",\"devices\":[";
        for (size_t i = 0; i < cams.size(); ++i) {
            if (i > 0) ss << ",";
            ss << "{\"id\":\"" << ConfigManager::escapeJsonString(cams[i].id)
               << "\",\"name\":\"" << ConfigManager::escapeJsonString(cams[i].name) << "\"}";
        }
        ss << "]}";
        res.set_content(ss.str(), "application/json");
    });

    // 27.3. Режим «Вторая камера» (выбор камеры ПК + положение и масштаб)
    svr.Post("/api/pip_mode", [](const httplib::Request& req, httplib::Response& res) {
        auto& ov = FrameOverlayPipCompositor::instance();
        auto& secCam = SecondaryCameraCapture::instance();
        std::string devId = req.has_param("device_id") ? req.get_param_value("device_id") : ConfigManager::extractString(req.body, "device_id", "");

        if (req.has_param("corner")) {
            try { ov.setPipCorner(std::stoi(req.get_param_value("corner"))); } catch (...) {}
        }
        if (req.has_param("scale")) {
            try { ov.setPipScalePercent(std::stoi(req.get_param_value("scale"))); } catch (...) {}
        }
        if (req.has_param("enabled")) {
            std::string v = req.get_param_value("enabled");
            bool en = (v == "true" || v == "1");
            ov.setPipEnabled(en);
            if (en) {
                if (devId.empty()) devId = secCam.getActiveDeviceId();
                if (devId.empty()) {
                    auto cams = SecondaryCameraCapture::enumerateCameras();
                    if (!cams.empty()) devId = cams[0].id;
                }
                if (!devId.empty() && (!secCam.isRunning() || secCam.getActiveDeviceId() != devId)) {
                    secCam.start(devId);
                }
            } else {
                secCam.stop();
            }
        } else if (!devId.empty() && ov.isPipEnabled()) {
            secCam.start(devId);
        }

        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"enabled\":" << (ov.isPipEnabled() ? "true" : "false")
           << ",\"corner\":" << ov.getPipCorner()
           << ",\"scale\":" << ov.getPipScalePercent()
           << ",\"device_id\":\"" << ConfigManager::escapeJsonString(secCam.getActiveDeviceId()) << "\"}";
        res.set_content(ss.str(), "application/json");
    });

    // 27. AI Background Effects (Legacy compatibility stub)
    auto handleBgEffect = [](const httplib::Request&, httplib::Response& res) {
        res.set_content("{\"status\":\"ok\",\"mode\":0,\"radius\":0}", "application/json");
    };
    svr.Post("/api/bg_effect", handleBgEffect);

    static std::atomic<int> s_multicamChannel{1};
    static std::string s_multicamIp1 = "";
    static std::string s_multicamIp2 = "";

    auto handleMulticam = [](const httplib::Request& req, httplib::Response& res) {
        if (req.has_param("ip1")) {
            std::string ip1 = req.get_param_value("ip1");
            if (ip1.empty() || isValidIPv4(ip1)) s_multicamIp1 = ip1;
        }
        if (req.has_param("ip2")) {
            std::string ip2 = req.get_param_value("ip2");
            if (ip2.empty() || isValidIPv4(ip2)) s_multicamIp2 = ip2;
        }
        if (req.has_param("channel")) {
            try {
                int ch = std::stoi(req.get_param_value("channel"));
                if (ch == 1 || ch == 2) {
                    s_multicamChannel.store(ch);
                    std::string targetIp = (ch == 1) ? s_multicamIp1 : s_multicamIp2;
                    if (!targetIp.empty() && isValidIPv4(targetIp)) {
                        std::lock_guard<std::mutex> lock(g_app.targetMutex);
                        if (targetIp != g_targetIp) {
                            g_targetIp = targetIp;
                            g_targetPort = 8554;
                            g_targetMode = "wifi";
                            g_phoneMaxFps.store(60);
                g_connectRequested = true;
                g_app.notifyConnect();
                g_app.notifyConnect();
                        }
                    }
                }
            } catch (...) {}
        }

        std::ostringstream ss;
        ss << "{\"status\":\"ok\",\"channel\":" << s_multicamChannel.load()
           << ",\"ip1\":\"" << ConfigManager::escapeJsonString(s_multicamIp1) << "\""
           << ",\"ip2\":\"" << ConfigManager::escapeJsonString(s_multicamIp2) << "\"}";
        res.set_content(ss.str(), "application/json");
    };
    svr.Post("/api/multicam", handleMulticam);

    // 28. Автообновление: Проверка обновлений (GET/POST /api/update/check)
    auto handleUpdateCheck = [](const httplib::Request& req, httplib::Response& res) {
        bool force = req.has_param("force") && (req.get_param_value("force") == "1" || req.get_param_value("force") == "true");
        UpdateManager::instance().checkForUpdatesAsync(force);
        res.set_content(UpdateManager::instance().getStatusJson(), "application/json");
    };
    svr.Post("/api/update/check", handleUpdateCheck);

    // 29. Автообновление: Текущий статус и прогресс (GET /api/update/status)
    auto handleUpdateStatus = [](const httplib::Request& req, httplib::Response& res) {
        res.set_content(UpdateManager::instance().getStatusJson(), "application/json");
    };
    svr.Get("/api/update/status", handleUpdateStatus);

    // 30. Автообновление: Старт скачивания (POST /api/update/download)
    auto handleUpdateDownload = [](const httplib::Request& req, httplib::Response& res) {
        bool ok = UpdateManager::instance().startDownloadAsync();
        res.set_content(std::string("{\"status\":\"") + (ok ? "started" : "error") + "\"}", "application/json");
    };
    svr.Post("/api/update/download", handleUpdateDownload);

    // 31. Автообновление: Установка и перезапуск (POST /api/update/install)
    auto handleUpdateInstall = [](const httplib::Request& req, httplib::Response& res) {
        bool ok = UpdateManager::instance().installAndQuit();
        res.set_content(std::string("{\"status\":\"") + (ok ? "launching" : "error") + "\"}", "application/json");
    };
    svr.Post("/api/update/install", handleUpdateInstall);

    // 32. Подтверждение одноразового уведомления после обновления
    auto handleUpdateAck = [](const httplib::Request& req, httplib::Response& res) {
        UpdateManager::instance().ackPostUpdateNotice();
        res.set_content("{\"status\":\"ok\"}", "application/json");
    };
    svr.Post("/api/update/ack_notice", handleUpdateAck);

    for (int retry = 0; retry < 10 && m_isRunning.load(); ++retry) {
        if (svr.listen("127.0.0.1", port)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    {
        std::lock_guard<std::mutex> lock(m_svrMutex);
        m_pSvr = nullptr;
    }
}