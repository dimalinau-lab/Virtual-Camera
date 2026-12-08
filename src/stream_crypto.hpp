#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

// Флаг в McPacketHeader::flags, означающий AES-256-GCM шифрование payload
inline constexpr uint8_t MC_FLAG_ENCRYPTED = 0x04;

// Высокопроизводительный аппаратный AES-256-GCM шифратор/дешифратор на базе Windows CNG (AES-NI)
// Формат зашифрованного payload: [12-byte IV/Nonce] [Ciphertext] [16-byte GCM Auth Tag]
class StreamCrypto {
public:
    static constexpr size_t kNonceSize = 12;
    static constexpr size_t kTagSize = 16;
    static constexpr size_t kOverhead = kNonceSize + kTagSize;

    StreamCrypto() = default;
    ~StreamCrypto() { reset(); }

    StreamCrypto(const StreamCrypto&) = delete;
    StreamCrypto& operator=(const StreamCrypto&) = delete;

    bool isReady() const { return m_keyHandle != nullptr; }

    void reset() {
        if (m_keyHandle) {
            BCryptDestroyKey(m_keyHandle);
            m_keyHandle = nullptr;
        }
        if (m_algHandle) {
            BCryptCloseAlgorithmProvider(m_algHandle, 0);
            m_algHandle = nullptr;
        }
        if (!m_keyObject.empty()) {
            SecureZeroMemory(m_keyObject.data(), m_keyObject.size());
            m_keyObject.clear();
        }
    }

    // Деривация 256-битного ключа из authToken: SHA-256("vcam-aes256gcm-v1:" + authToken)
    static bool deriveKeyFromToken(const std::string& authToken, uint8_t outKey[32]) {
        if (authToken.empty()) return false;
        BCRYPT_ALG_HANDLE hSha = nullptr;
        BCRYPT_HASH_HANDLE hHash = nullptr;
        bool ok = false;

        if (BCryptOpenAlgorithmProvider(&hSha, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
            DWORD objLen = 0, cbRes = 0;
            if (BCryptGetProperty(hSha, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbRes, 0) == 0 && objLen > 0) {
                std::vector<uint8_t> hashObj(objLen);
                if (BCryptCreateHash(hSha, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                    const std::string material = "vcam-aes256gcm-v1:" + authToken;
                    if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(const_cast<char*>(material.data())),
                                       static_cast<ULONG>(material.size()), 0) == 0 &&
                        BCryptFinishHash(hHash, outKey, 32, 0) == 0) {
                        ok = true;
                    }
                    BCryptDestroyHash(hHash);
                }
            }
            BCryptCloseAlgorithmProvider(hSha, 0);
        }
        return ok;
    }

    bool initWithToken(const std::string& authToken) {
        reset();
        uint8_t key[32] = {};
        if (!deriveKeyFromToken(authToken, key)) return false;

        bool ok = false;
        if (BCryptOpenAlgorithmProvider(&m_algHandle, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0) {
            if (BCryptSetProperty(m_algHandle, BCRYPT_CHAINING_MODE,
                                  reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                  sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0) {
                DWORD keyObjLen = 0, cbRes = 0;
                if (BCryptGetProperty(m_algHandle, BCRYPT_OBJECT_LENGTH,
                                      reinterpret_cast<PUCHAR>(&keyObjLen), sizeof(keyObjLen), &cbRes, 0) == 0 && keyObjLen > 0) {
                    m_keyObject.resize(keyObjLen);
                    if (BCryptGenerateSymmetricKey(m_algHandle, &m_keyHandle, m_keyObject.data(), keyObjLen, key, 32, 0) == 0) {
                        ok = true;
                    }
                }
            }
        }
        SecureZeroMemory(key, sizeof(key));
        if (!ok) reset();
        return ok;
    }

    bool encrypt(const uint8_t* plaintext, size_t plaintextLen,
                 const uint8_t* aad, size_t aadLen,
                 std::vector<uint8_t>& outPacket) const {
        if (!m_keyHandle) return false;
        outPacket.resize(kNonceSize + plaintextLen + kTagSize);

        uint8_t* noncePtr = outPacket.data();
        if (BCryptGenRandom(nullptr, noncePtr, static_cast<ULONG>(kNonceSize), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        uint8_t* cipherPtr = outPacket.data() + kNonceSize;
        uint8_t* tagPtr = outPacket.data() + kNonceSize + plaintextLen;

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
        BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
        authInfo.pbNonce = noncePtr;
        authInfo.cbNonce = static_cast<ULONG>(kNonceSize);
        authInfo.pbAuthData = const_cast<PUCHAR>(aad);
        authInfo.cbAuthData = static_cast<ULONG>(aadLen);
        authInfo.pbTag = tagPtr;
        authInfo.cbTag = static_cast<ULONG>(kTagSize);

        ULONG outLen = 0;
        NTSTATUS st = BCryptEncrypt(
            m_keyHandle,
            const_cast<PUCHAR>(plaintext), static_cast<ULONG>(plaintextLen),
            &authInfo,
            nullptr, 0,
            cipherPtr, static_cast<ULONG>(plaintextLen),
            &outLen, 0
        );
        return st == 0 && outLen == plaintextLen;
    }

    bool decrypt(const uint8_t* encrypted, size_t encryptedLen,
                 const uint8_t* aad, size_t aadLen,
                 uint8_t* outPlaintext, size_t* outPlaintextLen) const {
        if (!m_keyHandle || !encrypted || encryptedLen < kOverhead || !outPlaintext) return false;
        const size_t cipherLen = encryptedLen - kOverhead;
        const uint8_t* noncePtr = encrypted;
        const uint8_t* cipherPtr = encrypted + kNonceSize;
        const uint8_t* tagPtr = encrypted + kNonceSize + cipherLen;

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
        BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
        authInfo.pbNonce = const_cast<PUCHAR>(noncePtr);
        authInfo.cbNonce = static_cast<ULONG>(kNonceSize);
        authInfo.pbAuthData = const_cast<PUCHAR>(aad);
        authInfo.cbAuthData = static_cast<ULONG>(aadLen);
        authInfo.pbTag = const_cast<PUCHAR>(tagPtr);
        authInfo.cbTag = static_cast<ULONG>(kTagSize);

        ULONG outLen = 0;
        NTSTATUS st = BCryptDecrypt(
            m_keyHandle,
            const_cast<PUCHAR>(cipherPtr), static_cast<ULONG>(cipherLen),
            &authInfo,
            nullptr, 0,
            outPlaintext, static_cast<ULONG>(cipherLen),
            &outLen, 0
        );
        if (st != 0 || outLen != cipherLen) return false;
        if (outPlaintextLen) *outPlaintextLen = cipherLen;
        return true;
    }

private:
    BCRYPT_ALG_HANDLE m_algHandle = nullptr;
    BCRYPT_KEY_HANDLE m_keyHandle = nullptr;
    std::vector<uint8_t> m_keyObject;
};
