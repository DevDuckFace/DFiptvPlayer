#pragma once
// Layout of the data the packer appends to the setup executable.
//
//   [ setup stub .exe ][ payload ][ footer ]
//
// payload:
//   char     magic[8]   = "DFTSDATA"
//   u32      versionLen;  char version[versionLen]    (UTF-8, e.g. "1.3.0")
//   u32      fileCount
//   u64      totalRawBytes
//   fileCount x entry:
//     u16    pathLen;  char path[pathLen]   (UTF-8, relative, backslashes)
//     u64    rawSize
//     u64    storedSize
//     u8     method      (0 = stored, 1 = LZMS via the Windows Compression API)
//     u32    crc32       (of the raw bytes)
//     byte   data[storedSize]
//
// footer (last 16 bytes of the file):
//   u64      payloadOffset
//   char     magic[8]   = "DFTSPAK1"
//
// Appending instead of embedding as a resource keeps the stub buildable on its
// own and avoids the resource compiler choking on a 100+ MB blob. The stub
// alone (the bytes before payloadOffset) doubles as the uninstaller.

#include <array>
#include <cstdint>
#include <cstddef>

namespace dfiptv::setup {

inline constexpr char kPayloadMagic[8] = {'D', 'F', 'T', 'S', 'D', 'A', 'T', 'A'};
inline constexpr char kFooterMagic[8]  = {'D', 'F', 'T', 'S', 'P', 'A', 'K', '1'};
inline constexpr size_t kFooterSize    = 16;

enum : uint8_t { kStored = 0, kLzms = 1 };

inline uint32_t crc32(const void* data, size_t size, uint32_t crc = 0) {
    // Built once; a function-local static is thread-safe (the packer
    // compresses on several threads).
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

} // namespace dfiptv::setup
