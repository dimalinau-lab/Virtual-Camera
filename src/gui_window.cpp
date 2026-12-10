#include <WebView2EnvironmentOptions.h>
#include "gui_window.hpp"
#include "config_manager.hpp"
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <iostream>
#include <thread>
#include "httplib.h"

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#include "app_state.hpp"
#include "audio_receiver.hpp"

GuiWindow* g_pWindowInstance = nullptr;

GuiWindow::GuiWindow(HINSTANCE hInstance) : m_hInstance(hInstance) {
    g_pWindowInstance = this;
}

GuiWindow::~GuiWindow() {
    close();
}

void GuiWindow::initTrayIcon(HICON hIcon) {
    if (m_trayAdded || !m_hWnd) return;

    ZeroMemory(&m_nid, sizeof(m_nid));
    m_nid.cbSize = sizeof(NOTIFYICONDATAW);
    m_nid.hWnd = m_hWnd;
    m_nid.uID = 1;
    m_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    m_nid.uCallbackMessage = WM_APP_TRAY;
    m_nid.hIcon = hIcon ? hIcon : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    StringCchCopyW(m_nid.szTip, ARRAYSIZE(m_nid.szTip), L"VirtualCam (Активен)");

    Shell_NotifyIconW(NIM_ADD, &m_nid);
    m_trayAdded = true;
}

void GuiWindow::removeTrayIcon() {
    if (m_trayAdded && m_hWnd) {
        Shell_NotifyIconW(NIM_DELETE, &m_nid);
        m_trayAdded = false;
    }
}

void GuiWindow::registerGlobalHotkeys() {
    // Системный глобальный перехват RegisterHotKey отключен:
    // чтобы не блокировать сочетания клавиш (Ctrl+Shift+T, Ctrl+Shift+B, Ctrl+Shift+P и др.) в браузерах.
    // Хоткеи обрабатываются локально через keydown в активном окне приложения.
}

void GuiWindow::unregisterGlobalHotkeys() {
    if (!m_hWnd) return;
    UnregisterHotKey(m_hWnd, HOTKEY_ID_MIC_MUTE);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_PRIVACY_SHIELD);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_SWITCH_CAMERA);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_TOGGLE_TROLL);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_CAM_1);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_CAM_2);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_TOGGLE_HUD);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_FREEZE_FRAME);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_TOGGLE_PIP);
    UnregisterHotKey(m_hWnd, HOTKEY_ID_GSM_BURST);
}

void GuiWindow::handleHotkeyAction(int hotkeyId) {
    switch (hotkeyId) {
    case HOTKEY_ID_MIC_MUTE: {
        bool newMute = !g_audioMuted.load();
        g_audioMuted.store(newMute);
        AudioReceiver::instance().setMute(newMute);
        if (g_isStreamActive.load()) {
            std::thread([]() {
                std::string phoneHost;
                {
                    std::lock_guard<std::mutex> lock(g_app.targetMutex);
                    phoneHost = (g_targetMode == "usb" || g_targetIp.empty()) ? "127.0.0.1" : g_targetIp;
                }
                httplib::Client cli("http://" + phoneHost + ":8080");
                cli.set_connection_timeout(1, 0);
                cli.set_read_timeout(1, 500000);
                httplib::Headers hdrs;
                std::string tok = ConfigManager::instance().getTokenForIp(phoneHost);
                if (!tok.empty()) hdrs.emplace("X-Auth-Token", tok);
                cli.Post("/api/action?action=toggle_mic_mute", hdrs, "{\"action\":\"toggle_mic_mute\"}", "application/json");
            }).detach();
        }
        notifyWebviewHotkey(newMute ? L"mic_muted" : L"mic_unmuted");
        break;
    }
    case HOTKEY_ID_PRIVACY_SHIELD: {
        bool newShield = !g_privacyShield.load();
        g_privacyShield.store(newShield);
        notifyWebviewHotkey(newShield ? L"privacy_on" : L"privacy_off");
        break;
    }
    case HOTKEY_ID_SWITCH_CAMERA: {
        bool newFront = !g_isFrontCamera.load();
        g_isFrontCamera.store(newFront);
        std::thread([]() {
            std::string phoneHost;
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                phoneHost = (g_targetMode == "usb" || g_targetIp.empty()) ? "127.0.0.1" : g_targetIp;
            }
            httplib::Client cli("http://" + phoneHost + ":8080");
            cli.set_connection_timeout(1, 0);
            cli.set_read_timeout(1, 500000);
            httplib::Headers hdrs;
            std::string tok = ConfigManager::instance().getTokenForIp(phoneHost);
            if (!tok.empty()) hdrs.emplace("X-Auth-Token", tok);
            cli.Post("/api/action?action=switch_camera", hdrs, "{\"action\":\"switch_camera\"}", "application/json");
        }).detach();
        notifyWebviewHotkey(newFront ? L"cam_front" : L"cam_back");
        break;
    }
    case HOTKEY_ID_TOGGLE_TROLL: {
        bool active = g_trollGlitch.load() || g_trollBitcrush.load() || g_trollOverexposure.load();
        if (active) {
            g_trollGlitch.store(false);
            g_trollBitcrush.store(false);
            g_trollOverexposure.store(false);
            g_trollPixelate.store(1);
            g_trollFpsLimit.store(false);
            notifyWebviewHotkey(L"troll_off");
        } else {
            g_trollGlitch.store(true);
            g_trollOverexposure.store(true);
            notifyWebviewHotkey(L"troll_on");
        }
        break;
    }
    case HOTKEY_ID_CAM_1: {
        notifyWebviewHotkey(L"multicam_1");
        break;
    }
    case HOTKEY_ID_CAM_2: {
        notifyWebviewHotkey(L"multicam_2");
        break;
    }
    case HOTKEY_ID_TOGGLE_HUD: {
        notifyWebviewHotkey(L"hud_toggle");
        break;
    }
    case HOTKEY_ID_FREEZE_FRAME: {
        bool frozen = !g_app.isFrozen.load();
        g_app.isFrozen.store(frozen);
        notifyWebviewHotkey(frozen ? L"freeze_on" : L"freeze_off");
        break;
    }
    case HOTKEY_ID_TOGGLE_PIP: {
        static bool s_isPip = false;
        static RECT s_prevRect = { 0, 0, 1240, 760 };
        s_isPip = !s_isPip;
        if (s_isPip) {
            if (m_hWnd) GetWindowRect(m_hWnd, &s_prevRect);
            if (m_hWnd) SetWindowPos(m_hWnd, HWND_TOPMOST, 0, 0, 420, 260, SWP_NOMOVE | SWP_FRAMECHANGED);
            notifyWebviewHotkey(L"pip_on");
        } else {
            int w = s_prevRect.right - s_prevRect.left;
            int h = s_prevRect.bottom - s_prevRect.top;
            if (w < 600 || h < 400) { w = 1240; h = 760; }
            if (m_hWnd) SetWindowPos(m_hWnd, HWND_NOTOPMOST, s_prevRect.left, s_prevRect.top, w, h, SWP_FRAMECHANGED);
            notifyWebviewHotkey(L"pip_off");
        }
        break;
    }
    case HOTKEY_ID_GSM_BURST: {
        AudioReceiver::instance().triggerGsmBurst();
        notifyWebviewHotkey(L"gsm_burst");
        break;
    }
    }
}

void GuiWindow::notifyWebviewHotkey(const std::wstring& action) {
    if (m_webview) {
        std::wstring js = L"if (typeof window.onSystemHotkey === 'function') { window.onSystemHotkey('" + action + L"'); }";
        m_webview->ExecuteScript(js.c_str(), nullptr);
    }
}

void GuiWindow::showWindow() {
    if (m_hWnd) {
        ShowWindow(m_hWnd, SW_RESTORE);
        SetForegroundWindow(m_hWnd);
        if (m_controller) {
            m_controller->put_IsVisible(TRUE);
        }
        onResize();
        if (m_webview) {
            std::wstring js = L"if (typeof window.onWindowRestored === 'function') { window.onWindowRestored(); }";
            m_webview->ExecuteScript(js.c_str(), nullptr);
        }
    }
}

void GuiWindow::hideToTray() {
    if (m_hWnd) {
        ShowWindow(m_hWnd, SW_HIDE);
        if (m_controller) {
            m_controller->put_IsVisible(FALSE);
        }
        if (m_trayAdded) {
            m_nid.uFlags |= NIF_INFO;
            StringCchCopyW(m_nid.szInfoTitle, ARRAYSIZE(m_nid.szInfoTitle), L"VirtualCam");
            StringCchCopyW(m_nid.szInfo, ARRAYSIZE(m_nid.szInfo), L"Приложение работает в трее. Кликните для открытия.");
            m_nid.dwInfoFlags = NIIF_INFO;
            Shell_NotifyIconW(NIM_MODIFY, &m_nid);
            m_nid.uFlags &= ~NIF_INFO;
        }
    }
}

void GuiWindow::exitApp() {
    g_isAppRunning = false;
    g_isStreamActive = false;
    if (m_hWnd) {
        close();
    } else {
        ConfigManager::instance().save();
        PostQuitMessage(0);
    }
}

void GuiWindow::showTrayMenu() {
    if (!m_hWnd) return;

    POINT pt;
    GetCursorPos(&pt);

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, 1, L"Открыть VirtualCam");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    bool muted = g_audioMuted.load();
    AppendMenuW(hMenu, MF_STRING, 2, muted ? L"Включить микрофон (Ctrl+Shift+M)" : L"Заглушить микрофон (Ctrl+Shift+M)");

    bool shield = g_privacyShield.load();
    AppendMenuW(hMenu, MF_STRING, 3, shield ? L"Выключить шторку (Ctrl+Shift+B)" : L"Включить шторку камеры (Ctrl+Shift+B)");

    bool front = g_isFrontCamera.load();
    AppendMenuW(hMenu, MF_STRING, 4, front ? L"Камера: Фронтальная -> Переключить (Ctrl+Shift+C)" : L"Камера: Основная -> Переключить (Ctrl+Shift+C)");

    bool flip180 = g_flip180.load();
    UINT flipFlags = MF_STRING | (flip180 ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(hMenu, flipFlags, 8, L"Поворот 180° (Вверх ногами)");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    bool showCon = g_showConsole.load();
    AppendMenuW(hMenu, MF_STRING, 6, showCon ? L"Скрыть консоль отладки" : L"Показать консоль отладки");

    bool ctt = g_closeToTray.load();
    UINT cttFlags = MF_STRING | (ctt ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(hMenu, cttFlags, 7, L"Сворачивать в трей при закрытии");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, 5, L"Закрыть приложение");

    SetForegroundWindow(m_hWnd);
    int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hWnd, nullptr);
    DestroyMenu(hMenu);

    switch (cmd) {
    case 1:
        showWindow();
        break;
    case 2: {
        handleHotkeyAction(HOTKEY_ID_MIC_MUTE);
        break;
    }
    case 3: {
        bool newShield = !g_privacyShield.load();
        g_privacyShield.store(newShield);
        notifyWebviewHotkey(newShield ? L"privacy_on" : L"privacy_off");
        break;
    }
    case 4: {
        bool newFront = !g_isFrontCamera.load();
        g_isFrontCamera.store(newFront);
        std::thread([]() {
            std::string phoneHost;
            {
                std::lock_guard<std::mutex> lock(g_app.targetMutex);
                phoneHost = (g_targetMode == "usb" || g_targetIp.empty()) ? "127.0.0.1" : g_targetIp;
            }
            httplib::Client cli("http://" + phoneHost + ":8080");
            cli.set_connection_timeout(1, 0);
            cli.set_read_timeout(1, 500000);
            httplib::Headers hdrs;
            std::string tok = ConfigManager::instance().getTokenForIp(phoneHost);
            if (!tok.empty()) hdrs.emplace("X-Auth-Token", tok);
            cli.Post("/api/action?action=switch_camera", hdrs, "{\"action\":\"switch_camera\"}", "application/json");
        }).detach();
        notifyWebviewHotkey(newFront ? L"cam_front" : L"cam_back");
        break;
    }
    case 5:
        exitApp();
        break;
    case 6: {
        bool newShow = !g_showConsole.load();
        g_app.setConsoleVisible(newShow);
        ConfigManager::instance().save();
        notifyWebviewHotkey(newShow ? L"console_shown" : L"console_hidden");
        break;
    }
    case 7: {
        bool newCtt = !g_closeToTray.load();
        g_closeToTray.store(newCtt);
        ConfigManager::instance().save();
        notifyWebviewHotkey(newCtt ? L"tray_close_on" : L"tray_close_off");
        break;
    }
    case 8: {
        bool newFlip = !g_flip180.load();
        g_flip180.store(newFlip);
        ConfigManager::instance().save();
        notifyWebviewHotkey(newFlip ? L"flip180_on" : L"flip180_off");
        break;
    }
    }
}

bool GuiWindow::create(const std::wstring& title, int width, int height, bool startMinimized) {
    WNDCLASSEXW wcex = {};
    wcex.cbSize = sizeof(WNDCLASSEXW);
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = GuiWindow::WndProc;
    wcex.hInstance = m_hInstance;
    wcex.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wcex.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wcex.lpszClassName = L"VirtualCamWindowClass";

    // Ищем icon.ico рядом с текущим exe файлом приложения
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring iconPath = exePath;
    size_t lastSlash = iconPath.find_last_of(L"\\/");
    if (lastSlash != std::wstring::npos) {
        iconPath = iconPath.substr(0, lastSlash + 1) + L"icon.ico";
    }

    HICON hIcon = (HICON)LoadImageW(
        nullptr,
        iconPath.c_str(),
        IMAGE_ICON,
        0, 0,
        LR_LOADFROMFILE | LR_DEFAULTSIZE | LR_SHARED
    );

    if (hIcon) {
        wcex.hIcon = hIcon;
        wcex.hIconSm = hIcon;
    }

    RegisterClassExW(&wcex);

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int posX = max(0, (screenW - width) / 2);
    int posY = max(0, (screenH - height) / 2);

    m_hWnd = CreateWindowExW(
        0,
        L"VirtualCamWindowClass",
        L"VirtualCam",
        WS_OVERLAPPEDWINDOW,
        posX, posY, width, height,
        nullptr, nullptr, m_hInstance, nullptr
    );

    if (!m_hWnd) return false;

    if (hIcon) {
        SendMessageW(m_hWnd, WM_SETICON, ICON_BIG, (LPARAM)hIcon);
        SendMessageW(m_hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);
    }

    initTrayIcon(hIcon);
    registerGlobalHotkeys();

    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(m_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

    if (startMinimized) {
        ShowWindow(m_hWnd, SW_HIDE);
    } else {
        ShowWindow(m_hWnd, SW_SHOW);
        UpdateWindow(m_hWnd);
    }

    return true;
}

void GuiWindow::navigate(const std::wstring& urlOrPath) {
    std::wstring url = urlOrPath;
    if (url.find(L"://") == std::wstring::npos) {
        std::wstring normalized = url;
        std::replace(normalized.begin(), normalized.end(), L'\\', L'/');
        url = L"file:///" + normalized;
    }
    m_initialUrl = url;
    if (m_webview) {
        m_webview->Navigate(url.c_str());
        return;
    }

    wchar_t localAppData[MAX_PATH];
    std::wstring userDataFolder = L"";

    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, localAppData))) {
        userDataFolder = std::wstring(localAppData) + L"\\VirtualCamNative";
    }

    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options) {
        options->put_AdditionalBrowserArguments(
            L"--disable-background-networking --disable-component-update --disable-features=msSmartScreenProtection --no-first-run --renderer-process-limit=2"
        );
    }

    CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userDataFolder.empty() ? nullptr : userDataFolder.c_str(),
        options.Get(),
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) return result;

                env->CreateCoreWebView2Controller(m_hWnd,
                    Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this](HRESULT res, ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(res) || !controller) return res;

                            m_controller = controller;
                            m_controller->get_CoreWebView2(&m_webview);

                            onResize();

                            ComPtr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(m_webview->get_Settings(&settings))) {
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_AreDevToolsEnabled(TRUE);
                            }

                            EventRegistrationToken token;
                            m_webview->add_DocumentTitleChanged(
                                Microsoft::WRL::Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
                                    [this](ICoreWebView2* sender, IUnknown* args) -> HRESULT {
                                        SetWindowTextW(m_hWnd, L"VirtualCam");
                                        return S_OK;
                                    }).Get(), &token);

                            EventRegistrationToken msgToken;
                            m_webview->add_WebMessageReceived(
                                Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [this](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        LPWSTR msgRaw = nullptr;
                                        if (SUCCEEDED(args->TryGetWebMessageAsString(&msgRaw)) && msgRaw) {
                                            std::wstring msg = msgRaw;
                                            CoTaskMemFree(msgRaw);
                                            const std::wstring prefix = L"navigate:";
                                            if (msg.rfind(prefix, 0) == 0) {
                                                std::wstring targetSkin = msg.substr(prefix.length());
                                                if (targetSkin == L"index2.html" || targetSkin == L"index3.html" || targetSkin == L"index4.html") {
                                                    sender->Navigate((L"http://127.0.0.1:8000/" + targetSkin).c_str());
                                                } else {
                                                    sender->Navigate(L"http://127.0.0.1:8000/index4.html");
                                                }
                                            } else if (msg.rfind(L"hotkey:", 0) == 0) {
                                                std::wstring act = msg.substr(7);
                                                if (act == L"mic_mute") handleHotkeyAction(HOTKEY_ID_MIC_MUTE);
                                                else if (act == L"privacy_shield") handleHotkeyAction(HOTKEY_ID_PRIVACY_SHIELD);
                                                else if (act == L"switch_camera") handleHotkeyAction(HOTKEY_ID_SWITCH_CAMERA);
                                                else if (act == L"toggle_troll") handleHotkeyAction(HOTKEY_ID_TOGGLE_TROLL);
                                                else if (act == L"cam_1") handleHotkeyAction(HOTKEY_ID_CAM_1);
                                                else if (act == L"cam_2") handleHotkeyAction(HOTKEY_ID_CAM_2);
                                                else if (act == L"toggle_hud") handleHotkeyAction(HOTKEY_ID_TOGGLE_HUD);
                                                else if (act == L"freeze_frame") handleHotkeyAction(HOTKEY_ID_FREEZE_FRAME);
                                                else if (act == L"toggle_pip") handleHotkeyAction(HOTKEY_ID_TOGGLE_PIP);
                                                else if (act == L"gsm_burst") handleHotkeyAction(HOTKEY_ID_GSM_BURST);
                                            }
                                        }
                                        return S_OK;
                                    }).Get(), &msgToken);

                            if (!m_initialUrl.empty()) {
                                m_webview->Navigate(m_initialUrl.c_str());
                            }

                            SetWindowTextW(m_hWnd, L"VirtualCam");
                            return S_OK;
                        }).Get());

                return S_OK;
            }).Get());
}

void GuiWindow::onResize() {
    if (m_controller && m_hWnd) {
        RECT bounds;
        GetClientRect(m_hWnd, &bounds);
        m_controller->put_Bounds(bounds);
    }
}

void GuiWindow::runMessageLoop() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void GuiWindow::close() {
    unregisterGlobalHotkeys();
    removeTrayIcon();

    if (m_controller) {
        m_controller->Close();
        m_controller = nullptr;
    }
    m_webview = nullptr;
    if (m_hWnd) {
        DestroyWindow(m_hWnd);
        m_hWnd = nullptr;
    }
}

LRESULT CALLBACK GuiWindow::WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_SIZE:
        if (g_pWindowInstance) {
            g_pWindowInstance->onResize();
        }
        break;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        if (mmi) {
            int dpi = 96;
            if (hWnd) {
                HDC hdc = GetDC(hWnd);
                if (hdc) {
                    dpi = GetDeviceCaps(hdc, LOGPIXELSX);
                    ReleaseDC(hWnd, hdc);
                }
            }
            if (dpi < 96) dpi = 96;
            mmi->ptMinTrackSize.x = MulDiv(760, dpi, 96);
            mmi->ptMinTrackSize.y = MulDiv(520, dpi, 96);
        }
        return 0;
    }

    case WM_SETTEXT:
        return DefWindowProcW(hWnd, message, wParam, (LPARAM)L"VirtualCam");

    case WM_HOTKEY:
        if (g_pWindowInstance) {
            g_pWindowInstance->handleHotkeyAction(static_cast<int>(wParam));
        }
        return 0;

    case WM_APP_TRAY:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            if (g_pWindowInstance) {
                g_pWindowInstance->showWindow();
            }
        }
        else if (lParam == WM_RBUTTONUP) {
            if (g_pWindowInstance) {
                g_pWindowInstance->showTrayMenu();
            }
        }
        return 0;

    case WM_APP_NAVIGATE_SKIN:
        if (g_pWindowInstance) {
            std::wstring skinFile = (wParam == 4) ? L"index4.html" : ((wParam == 3) ? L"index3.html" : L"index2.html");
            g_pWindowInstance->navigate(L"http://127.0.0.1:8000/" + skinFile);
        }
        return 0;

    case WM_CLOSE:
        if (g_pWindowInstance) {
            if (g_closeToTray.load()) {
                g_pWindowInstance->hideToTray();
            } else {
                g_pWindowInstance->exitApp();
            }
        }
        return 0;

    case WM_DESTROY:
        ConfigManager::instance().save();
        g_isAppRunning = false;
        g_isStreamActive = false;
        if (g_pWindowInstance) {
            g_pWindowInstance->removeTrayIcon();
            g_pWindowInstance->unregisterGlobalHotkeys();
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}