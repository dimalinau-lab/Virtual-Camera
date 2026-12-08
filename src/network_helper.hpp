#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <string>
#include <vector>
#include <stdio.h>
#include <mutex>
#include <chrono>
#include <cwctype>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace NetworkHelper {

inline std::string getPrimaryMacAddress() {
    static std::mutex s_macMtx;
    static std::string s_cachedMac;
    static auto s_lastMacTime = std::chrono::steady_clock::time_point{};

    std::lock_guard<std::mutex> lock(s_macMtx);
    auto now = std::chrono::steady_clock::now();
    if (!s_cachedMac.empty() && (now - s_lastMacTime) < std::chrono::seconds(10)) {
        return s_cachedMac;
    }

    ULONG outBufLen = 15000;
    std::vector<BYTE> buf(outBufLen);
    PIP_ADAPTER_ADDRESSES pAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());

    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    DWORD dwRetVal = GetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen);
    if (dwRetVal == ERROR_BUFFER_OVERFLOW) {
        buf.resize(outBufLen);
        pAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        dwRetVal = GetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen);
    }

    if (dwRetVal == NO_ERROR) {
        for (PIP_ADAPTER_ADDRESSES pCurr = pAddresses; pCurr != NULL; pCurr = pCurr->Next) {
            if (pCurr->OperStatus == IfOperStatusUp && pCurr->PhysicalAddressLength == 6 &&
                pCurr->IfType != IF_TYPE_SOFTWARE_LOOPBACK) {
                if (pCurr->FirstUnicastAddress != nullptr) {
                    char macStr[32] = {0};
                    snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
                        pCurr->PhysicalAddress[0], pCurr->PhysicalAddress[1],
                        pCurr->PhysicalAddress[2], pCurr->PhysicalAddress[3],
                        pCurr->PhysicalAddress[4], pCurr->PhysicalAddress[5]);
                    s_cachedMac = macStr;
                    s_lastMacTime = now;
                    return s_cachedMac;
                }
            }
        }
    }
    return s_cachedMac;
}

inline std::string getPrimaryLocalIp() {
    static std::mutex s_ipMtx;
    static std::string s_cachedIp;
    static auto s_lastIpTime = std::chrono::steady_clock::time_point{};

    std::lock_guard<std::mutex> lock(s_ipMtx);
    auto now = std::chrono::steady_clock::now();
    if (!s_cachedIp.empty() && (now - s_lastIpTime) < std::chrono::seconds(5)) {
        return s_cachedIp;
    }

    auto isVirtualOrTunnel = [](const wchar_t* friendly, const wchar_t* desc) -> bool {
        auto containsCi = [](const wchar_t* hay, const wchar_t* needle) -> bool {
            if (!hay || !needle) return false;
            std::wstring h(hay), n(needle);
            for (auto& c : h) c = static_cast<wchar_t>(towlower(c));
            for (auto& c : n) c = static_cast<wchar_t>(towlower(c));
            return h.find(n) != std::wstring::npos;
        };
        const wchar_t* bad[] = {
            L"vethernet", L"hyper-v", L"wsl", L"virtual", L"vmware", L"vbox",
            L"tun", L"tap", L"wireguard", L"xray", L"sing-box", L"openvpn",
            L"tailscale", L"zerotier", L"hamachi", L"radmin", L"docker"
        };
        for (const wchar_t* kw : bad) {
            if (containsCi(friendly, kw) || containsCi(desc, kw)) return true;
        }
        return false;
    };

    std::string bestIp;
    int bestScore = -1;

    ULONG outBufLen = 32768;
    std::vector<BYTE> buf(outBufLen);
    PIP_ADAPTER_ADDRESSES pAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    DWORD dwRetVal = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &outBufLen);
    if (dwRetVal == ERROR_BUFFER_OVERFLOW) {
        buf.resize(outBufLen);
        pAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        dwRetVal = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &outBufLen);
    }

    if (dwRetVal == NO_ERROR) {
        for (PIP_ADAPTER_ADDRESSES pCurr = pAddresses; pCurr != nullptr; pCurr = pCurr->Next) {
            if (pCurr->OperStatus != IfOperStatusUp) continue;
            if (pCurr->IfType == IF_TYPE_SOFTWARE_LOOPBACK || pCurr->IfType == IF_TYPE_TUNNEL) continue;
            const bool virt = isVirtualOrTunnel(pCurr->FriendlyName, pCurr->Description);
            const bool hasGw = (pCurr->FirstGatewayAddress != nullptr);

            for (PIP_ADAPTER_UNICAST_ADDRESS pUni = pCurr->FirstUnicastAddress; pUni != nullptr; pUni = pUni->Next) {
                if (!pUni->Address.lpSockaddr || pUni->Address.lpSockaddr->sa_family != AF_INET) continue;
                auto* sin = reinterpret_cast<sockaddr_in*>(pUni->Address.lpSockaddr);
                char ipStr[INET_ADDRSTRLEN] = { 0 };
                inet_ntop(AF_INET, &(sin->sin_addr), ipStr, sizeof(ipStr));
                std::string s(ipStr);
                if (s == "127.0.0.1" || s.rfind("169.254.", 0) == 0) continue;

                int score = 10;
                if (!virt) score += 50;
                if (hasGw) score += 30;
                if (pCurr->IfType == IF_TYPE_IEEE80211) score += 25;
                else if (pCurr->IfType == IF_TYPE_ETHERNET_CSMACD) score += 20;
                if (s.rfind("192.168.", 0) == 0) score += 20;
                else if (s.rfind("10.", 0) == 0) score += 10;

                if (score > bestScore) {
                    bestScore = score;
                    bestIp = s;
                }
            }
        }
    }

    if (!bestIp.empty()) {
        s_cachedIp = bestIp;
        s_lastIpTime = now;
        return s_cachedIp;
    }
    if (!s_cachedIp.empty()) return s_cachedIp;
    return "127.0.0.1";
}

} // namespace NetworkHelper
