#pragma once

#include <string>
#include <vector>
#include <atomic>
#include <cstdint>
#include <winsock2.h>
#include "mf_shared_mem.hpp"
#include "stream_crypto.hpp"

class TcpReceiver {
public:
    TcpReceiver();
    ~TcpReceiver();

    bool connectToPhone(const std::string& ip, int port, const std::string& authToken = "", bool allowLegacyTcp = true);
    static inline std::string buildAuthHandshakePacket(const std::string& authToken) {
        if (authToken.empty()) return "";
        std::string clean;
        clean.reserve(authToken.size());
        for (char c : authToken) {
            if (c != '\r' && c != '\n') clean.push_back(c);
        }
        if (clean.empty()) return "";
        return "MCAUTH " + clean + "\n";
    }
    static inline bool isLoopbackAddress(const std::string& ip) {
        return ip == "127.0.0.1" || ip == "::1" || ip == "localhost";
    }
    void stop();
    // Вторичный режим (для доп. телефонов): полностью изолирует поток от глобального аудио,
    // ориентации, FPS, термозащиты и состояния камеры основного телефона.
    void setSecondaryMode(bool secondary) { m_isSecondary.store(secondary, std::memory_order_relaxed); }
    bool isSecondaryMode() const { return m_isSecondary.load(std::memory_order_relaxed); }
    int getLocalOrientation() const { return m_localOrientation.load(std::memory_order_relaxed); }
    // Читает следующий NALU кадр (возвращает размер буфера или <=0 при ошибке/таймауте).
    // Автоматически обрабатывает мультиплексированные пакеты аудио/статуса.
    int receiveNalu(std::vector<uint8_t>& outBuffer, int64_t* outPtsUs = nullptr, bool* outIsKeyframe = nullptr, bool* outIsConfig = nullptr, bool* outIsHevc = nullptr);
    bool isConnected() const { return m_isConnected.load(); }
    SOCKET getSocket() const { return m_socket.load(); }

    // Проверка наличия скопившихся данных в системном буфере
    int getPendingBytes() const {
        SOCKET s = m_socket.load();
        if (s == INVALID_SOCKET || !m_isConnected.load()) return 0;
        u_long bytes = 0;
        if (ioctlsocket(s, FIONREAD, &bytes) == 0) {
            return static_cast<int>(bytes);
        }
        return 0;
    }

private:
    bool readExact(SOCKET sock, uint8_t* dst, size_t count, bool allowIdleTimeout = false);

    std::atomic<SOCKET> m_socket{ INVALID_SOCKET };
    std::atomic<bool> m_isConnected{ false };
    std::atomic<bool> m_allowLegacyTcp{ true };
    std::atomic<bool> m_isSecondary{ false };
    std::atomic<int>  m_localOrientation{ -1 };
    bool m_wsaInitialized{ false };
    StreamCrypto m_crypto;
    std::vector<uint8_t> m_encBuf;
    std::vector<uint8_t> m_payloadBuf;
};