#pragma once
// SHA256 pelo Windows (bcrypt). Usado pelo app e pelo instalador.

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "bcrypt.lib")

namespace dfiptv {

class Sha256 {
public:
    Sha256() = default;
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    ~Sha256() {
        if (m_hash) BCryptDestroyHash(m_hash);
        if (m_alg) BCryptCloseAlgorithmProvider(m_alg, 0);
    }
    bool open() {
        if (BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
        return BCryptCreateHash(m_alg, &m_hash, nullptr, 0, nullptr, 0, 0) == 0;
    }
    bool update(const void* p, size_t n) {
        return BCryptHashData(m_hash, static_cast<PUCHAR>(const_cast<void*>(p)), static_cast<ULONG>(n), 0) == 0;
    }
    std::string finish() {   // hexadecimal minúsculo; "" se falhar
        unsigned char d[32]{};
        if (BCryptFinishHash(m_hash, d, sizeof d, 0) != 0) return {};
        std::string hex;
        char b[3];
        for (unsigned char c : d) { std::snprintf(b, sizeof b, "%02x", c); hex += b; }
        return hex;
    }

private:
    BCRYPT_ALG_HANDLE  m_alg  = nullptr;
    BCRYPT_HASH_HANDLE m_hash = nullptr;
};

} // namespace dfiptv
