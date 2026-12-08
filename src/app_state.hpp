#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <string>
#include <mutex>
#include <cstdio>
#include <windows.h>

/**
 * @brief Unified thread-safe application state context (AppState).
 * Encapsulates global state, pipeline configurations, audio DSP flags, and UI parameters.
 */
struct AppState {
    // 1. Application Lifecycle & UI Modes
    std::atomic<bool> isAppRunning{ true };
    std::atomic<bool> isStreamActive{ false };
    std::atomic<bool> closeToTray{ true };
    std::atomic<bool> showConsole{ false };
    std::atomic<bool> connectRequested{ false };

    // 2. Stream Target & Connection
    std::string targetIp{ "127.0.0.1" };
    int targetPort{ 8554 };
    std::string targetMode{ "usb" };
    std::mutex targetMutex;

    // 3. Resolution, FPS & Video Stream
    std::atomic<int>  currentWidth{ 1280 };
    std::atomic<int>  currentHeight{ 720 };
    std::atomic<int>  currentFps{ 60 };
    std::atomic<int>  phoneMaxFps{ 60 };
    std::atomic<bool> fpsChanged{ false };
    std::atomic<bool> resolutionChanged{ false };

    // 4. Orientation & Optical Geometry
    std::atomic<bool> mirrorEnabled{ false };
    std::atomic<bool> flip180{ false };
    std::atomic<bool> blurEnabled{ false };
    std::atomic<bool> isFrontCamera{ false };
    std::atomic<bool> isLandscapeMode{ false };
    std::atomic<int>  streamOrientation{ 90 };        // Phone sensor stream orientation: 0, 90, 180, 270 (MagerCam protocol)
    std::atomic<int>  aspectRatioMode{ 0 };           // 0: 9:16 (Phone Portrait), 1: 4:3 (Classic), 2: 16:9 (Wide)
    std::atomic<bool> streamResetRequested{ false };  // Seamless camera/encoder reset signal

    // 5. Audio DSP Engine
    std::atomic<float> audioVolume{ 1.0f };
    std::atomic<bool>  audioMuted{ false };
    std::atomic<int>   audioDelayMs{ 0 };             // Lip-Sync delay (0 - 500 ms)
    std::atomic<bool>  noiseGateEnabled{ true };      // Studio Noise Gate
    std::atomic<float> noiseGateThreshold{ 0.015f };  // Gate threshold
    std::atomic<bool>  aiNoiseEnabled{ true };         // RNNoise AI denoiser
    std::atomic<bool>  agcEnabled{ true };             // Auto-Gain Control
    std::atomic<bool>  declickerEnabled{ true };       // Mechanical de-clicker
    std::atomic<float> eqLowDb{ 0.0f };                // Low Shelf (120 Hz)
    std::atomic<float> eqMidDb{ 0.0f };                // Mid Peak (2200 Hz)
    std::atomic<float> eqHighDb{ 0.0f };               // High Shelf (7500 Hz)

    // 6. Privacy Shield & Status
    std::atomic<bool>  privacyShield{ false };         // Blackout / Privacy Shield
    std::atomic<bool>  isTallyActive{ false };         // Tally Light: true when OBS/Discord captures virtual camera
    std::atomic<bool>  isFrozen{ false };              // Freeze Frame (Ctrl+Shift+F)
    std::atomic<bool>  isReconnecting{ false };        // Seamless Reconnect active
    std::atomic<bool>  thermalGuardActive{ false };    // Phone Thermal Guard (>42C) active
    std::atomic<int>   phoneBatteryTempC{ 0 };         // Phone battery temperature in tenths of C (e.g. 425 = 42.5C)
    std::atomic<int>   abrCurrentBitrateMbps{ 0 };     // Current ABR bitrate (Mbps)

    std::mutex              connectCvMutex;
    std::condition_variable connectCv;

    void notifyConnect() {
        {
            std::lock_guard<std::mutex> lk(connectCvMutex);
        }
        connectCv.notify_all();
    }

    template <typename Pred>
    void waitConnectFor(int ms, Pred&& pred) {
        std::unique_lock<std::mutex> lk(connectCvMutex);
        connectCv.wait_for(lk, std::chrono::milliseconds(ms), std::forward<Pred>(pred));
    }

    // 7. Troll FX
    std::atomic<bool> trollFpsLimit{ false };          // 5 FPS Slideshow
    std::atomic<int>  trollPixelate{ 1 };             // Pixelation factor (1 = off)
    std::atomic<bool> trollGlitch{ false };           // Glitch line displacement
    std::atomic<bool> trollBitcrush{ false };         // 16-bit retro quantization
    std::atomic<bool> trollOverexposure{ false };     // Nuclear flashbang
    std::atomic<bool> trollGsmVoice{ false };         // 2G/GSM Cellphone TDMA buzz on speech
    std::atomic<bool> trollGsmBurstTrigger{ false };  // One-shot incoming call buzz burst
    std::atomic<bool> trollWalkieTalkie{ false };     // Military walkie-talkie + roger beep
    std::atomic<bool> trollRobotVoice{ false };       // Ring-modulated robot voice
    std::atomic<bool> trollCctv{ false };             // 90s Camcorder / CCTV OSD
    std::atomic<bool> trollFakeLag{ false };          // Random packet loss / stutter lag

    // Audio Input Device ("phone", "default", or specific WASAPI endpoint GUID)
    std::mutex audioDeviceMutex;
    std::string audioInputDeviceId{ "phone" };
    std::atomic<bool> audioInputDeviceChanged{ false };

    // Audio Output Device ("vcam_only", "default", or specific WASAPI render GUID)
    std::string audioOutputDeviceId{ "vcam_only" };
    std::atomic<bool> audioOutputDeviceChanged{ false };

    // Singleton accessor
    static AppState& get() {
        static AppState instance;
        return instance;
    }

    // Helper functions for console & tray management
    void setConsoleVisible(bool visible) {
        showConsole.store(visible);
        HWND hConsole = GetConsoleWindow();
        if (visible) {
            if (!hConsole) {
                AllocConsole();
                FILE* fpOut = nullptr;
                FILE* fpErr = nullptr;
                FILE* fpIn = nullptr;
                freopen_s(&fpOut, "CONOUT$", "w", stdout);
                freopen_s(&fpErr, "CONOUT$", "w", stderr);
                freopen_s(&fpIn, "CONIN$", "r", stdin);
                SetConsoleOutputCP(CP_UTF8);
                SetConsoleCP(CP_UTF8);
                SetConsoleTitleW(L"VirtualCamNative - Мониторинг задержек и FPS");

                hConsole = GetConsoleWindow();
                if (hConsole) {
                    HMENU hMenu = GetSystemMenu(hConsole, FALSE);
                    if (hMenu) {
                        EnableMenuItem(hMenu, SC_CLOSE, MF_BYCOMMAND | MF_DISABLED | MF_GRAYED);
                    }
                }

                printf("\n====================================================================================\n");
                printf("   VirtualCamNative Diagnostics & Frame Latency Monitor\n");
                printf("====================================================================================\n");
                printf(" [HOTKEYS] (В активном окне VirtualCamNative):\n");
                printf("           Ctrl+Shift+M: Микрофон | B: Шторка | C: Камера | T: Troll FX\n");
                printf("           Ctrl+Shift+F: Заморозка | P: PiP | H: HUD | G: GSM Звонок\n");
                printf("====================================================================================\n\n");
                fflush(stdout);
            }
            if (hConsole) {
                ShowWindow(hConsole, SW_SHOW);
                ShowWindow(hConsole, SW_RESTORE);
                // Поверх всех окон для гарантированного отображения перед пользователем
                SetWindowPos(hConsole, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetWindowPos(hConsole, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(hConsole);
            }
        } else {
            if (hConsole) {
                ShowWindow(hConsole, SW_HIDE);
            }
        }
    }

    bool isConsoleVisible() const {
        return showConsole.load();
    }

    void setCloseToTray(bool val) {
        closeToTray.store(val);
    }

    bool isCloseToTray() const {
        return closeToTray.load();
    }
};

// Global singleton reference alias
inline AppState& g_app = AppState::get();

// Zero-overhead transparent backward-compatibility aliases
inline std::atomic<bool>& g_isAppRunning = g_app.isAppRunning;
inline std::atomic<bool>& g_isStreamActive = g_app.isStreamActive;
inline std::atomic<bool>& g_closeToTray = g_app.closeToTray;
inline std::atomic<bool>& g_showConsole = g_app.showConsole;
inline std::atomic<bool>& g_connectRequested = g_app.connectRequested;

inline std::string& g_targetIp = g_app.targetIp;
inline int& g_targetPort = g_app.targetPort;
inline std::string& g_targetMode = g_app.targetMode;

inline std::atomic<int>& g_currentWidth = g_app.currentWidth;
inline std::atomic<int>& g_currentHeight = g_app.currentHeight;
inline std::atomic<int>& g_currentFps = g_app.currentFps;
inline std::atomic<int>& g_phoneMaxFps = g_app.phoneMaxFps;
inline std::atomic<bool>& g_fpsChanged = g_app.fpsChanged;
inline std::atomic<bool>& g_resolutionChanged = g_app.resolutionChanged;

inline std::atomic<bool>& g_mirrorEnabled = g_app.mirrorEnabled;
inline std::atomic<bool>& g_flip180 = g_app.flip180;
inline std::atomic<bool>& g_blurEnabled = g_app.blurEnabled;
inline std::atomic<bool>& g_isFrontCamera = g_app.isFrontCamera;
inline std::atomic<bool>& g_isLandscapeMode = g_app.isLandscapeMode;
inline std::atomic<int>&  g_streamOrientation = g_app.streamOrientation;
inline std::atomic<int>&  g_aspectRatioMode = g_app.aspectRatioMode;
inline std::atomic<bool>& g_streamResetRequested = g_app.streamResetRequested;

inline std::atomic<float>& g_audioVolume = g_app.audioVolume;
inline std::atomic<bool>& g_audioMuted = g_app.audioMuted;
inline std::atomic<int>& g_audioDelayMs = g_app.audioDelayMs;
inline std::atomic<bool>& g_noiseGateEnabled = g_app.noiseGateEnabled;
inline std::atomic<float>& g_noiseGateThreshold = g_app.noiseGateThreshold;
inline std::atomic<bool>& g_aiNoiseEnabled = g_app.aiNoiseEnabled;
inline std::atomic<bool>& g_agcEnabled = g_app.agcEnabled;
inline std::atomic<bool>& g_declickerEnabled = g_app.declickerEnabled;
inline std::atomic<float>& g_eqLowDb = g_app.eqLowDb;
inline std::atomic<float>& g_eqMidDb = g_app.eqMidDb;
inline std::atomic<float>& g_eqHighDb = g_app.eqHighDb;

inline std::atomic<bool>& g_privacyShield = g_app.privacyShield;

inline std::atomic<bool>& g_trollFpsLimit = g_app.trollFpsLimit;
inline std::atomic<int>& g_trollPixelate = g_app.trollPixelate;
inline std::atomic<bool>& g_trollGlitch = g_app.trollGlitch;
inline std::atomic<bool>& g_trollBitcrush = g_app.trollBitcrush;
inline std::atomic<bool>& g_trollOverexposure = g_app.trollOverexposure;
inline std::atomic<bool>& g_trollGsmVoice = g_app.trollGsmVoice;
inline std::atomic<bool>& g_trollGsmBurstTrigger = g_app.trollGsmBurstTrigger;
inline std::atomic<bool>& g_trollWalkieTalkie = g_app.trollWalkieTalkie;
inline std::atomic<bool>& g_trollRobotVoice = g_app.trollRobotVoice;
inline std::atomic<bool>& g_trollCctv = g_app.trollCctv;
inline std::atomic<bool>& g_trollFakeLag = g_app.trollFakeLag;

inline std::string& g_audioInputDeviceId = g_app.audioInputDeviceId;
inline std::atomic<bool>& g_audioInputDeviceChanged = g_app.audioInputDeviceChanged;

inline std::string& g_audioOutputDeviceId = g_app.audioOutputDeviceId;
inline std::atomic<bool>& g_audioOutputDeviceChanged = g_app.audioOutputDeviceChanged;

inline std::atomic<bool>& g_isTallyActive = g_app.isTallyActive;
inline std::atomic<bool>& g_isFrozen = g_app.isFrozen;

bool setupAdbForwards();


