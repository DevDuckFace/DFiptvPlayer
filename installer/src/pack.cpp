// dfiptv-pack: builds the setup executable.
//
//   dfiptv-pack <stub.exe> <source dir> <output.exe> <version>
//
// Copies the stub, then appends every file under <source dir> compressed with
// LZMS (Windows Compression API, Cabinet.dll) in the format described in
// Payload.h. Files are compressed in parallel; the output order is fixed
// (sorted paths) so the result does not depend on thread timing.

#include "Payload.h"

#include <windows.h>
#include <compressapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace dfiptv::setup;

namespace {

struct Item {
    fs::path             source;
    std::string          relPath;   // UTF-8, backslashes
    std::vector<uint8_t> raw;
    std::vector<uint8_t> stored;
    uint8_t              method = kStored;
    uint32_t             crc    = 0;
    bool                 failed = false;
};

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// Installers and leftovers from earlier packaging runs never go inside.
bool excluded(const fs::path& rel) {
    const std::wstring name = lower(rel.filename().wstring());
    if (name.size() > 4 && name.ends_with(L".exe") && name.find(L"setup") != std::wstring::npos)
        return true;
    return name == L"uninstall.exe" || name == L"uninstall.dat";
}

bool readFile(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    f.seekg(0, std::ios::beg);
    out.resize((size_t)size);
    if (size > 0) f.read(reinterpret_cast<char*>(out.data()), size);
    return (bool)f || size == 0;
}

void compressItem(Item& it) {
    if (!readFile(it.source, it.raw)) { it.failed = true; return; }
    it.crc = crc32(it.raw.data(), it.raw.size());

    // Tiny files gain nothing and LZMS has a fixed overhead.
    if (it.raw.size() >= 512) {
        COMPRESSOR_HANDLE c = nullptr;
        if (CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &c)) {
            SIZE_T needed = 0;
            Compress(c, it.raw.data(), it.raw.size(), nullptr, 0, &needed);
            if (needed > 0) {
                it.stored.resize(needed);
                SIZE_T got = 0;
                if (Compress(c, it.raw.data(), it.raw.size(), it.stored.data(), needed, &got) &&
                    got < it.raw.size()) {
                    it.stored.resize(got);
                    it.method = kLzms;
                }
            }
            CloseCompressor(c);
        }
    }
    if (it.method == kStored) it.stored = it.raw;
    it.raw.clear();
    it.raw.shrink_to_fit();
}

template <typename T>
void put(std::ofstream& f, const T& v) {
    f.write(reinterpret_cast<const char*>(&v), sizeof(T));
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: dfiptv-pack <stub.exe> <source dir> <output.exe> <version>\n");
        return 2;
    }
    const fs::path    stub    = argv[1];
    const fs::path    srcDir  = argv[2];
    const fs::path    output  = argv[3];
    const std::string version = toUtf8(argv[4]);

    if (!fs::is_regular_file(stub))  { std::fprintf(stderr, "stub not found\n"); return 1; }
    if (!fs::is_directory(srcDir))   { std::fprintf(stderr, "source dir not found\n"); return 1; }

    std::vector<Item> items;
    uint64_t totalRaw = 0;
    for (const auto& e : fs::recursive_directory_iterator(srcDir)) {
        if (!e.is_regular_file()) continue;
        const fs::path rel = fs::relative(e.path(), srcDir);
        if (excluded(rel)) continue;
        std::error_code sameEc;   // never pack the file being written
        if (fs::equivalent(e.path(), output, sameEc)) continue;
        Item it;
        it.source  = e.path();
        it.relPath = toUtf8(rel.wstring());
        std::replace(it.relPath.begin(), it.relPath.end(), '/', '\\');
        totalRaw += (uint64_t)e.file_size();
        items.push_back(std::move(it));
    }
    std::sort(items.begin(), items.end(),
              [](const Item& a, const Item& b) { return a.relPath < b.relPath; });
    if (items.empty()) { std::fprintf(stderr, "nothing to pack\n"); return 1; }

    std::printf("Packing %zu files (%.1f MB)...\n", items.size(), totalRaw / 1048576.0);

    // Compress on every core; each worker takes the next unclaimed item.
    std::atomic<size_t> next{0}, done{0};
    std::mutex printMutex;
    const unsigned workers = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < workers; ++w) {
        pool.emplace_back([&] {
            for (size_t i = next++; i < items.size(); i = next++) {
                compressItem(items[i]);
                const size_t n = ++done;
                if (n % 25 == 0 || n == items.size()) {
                    std::lock_guard<std::mutex> lock(printMutex);
                    std::printf("  %zu / %zu\n", n, items.size());
                }
            }
        });
    }
    for (auto& t : pool) t.join();

    for (const auto& it : items)
        if (it.failed) {
            std::fprintf(stderr, "cannot read %s\n", it.relPath.c_str());
            return 1;
        }

    // --- write: stub, payload, footer ---------------------------------------
    std::error_code ec;
    fs::remove(output, ec);
    if (!fs::copy_file(stub, output, fs::copy_options::overwrite_existing, ec)) {
        std::fprintf(stderr, "cannot create output: %s\n", ec.message().c_str());
        return 1;
    }
    std::ofstream f(output, std::ios::binary | std::ios::app);
    if (!f) { std::fprintf(stderr, "cannot open output\n"); return 1; }

    const uint64_t payloadOffset = (uint64_t)fs::file_size(stub);
    f.write(kPayloadMagic, sizeof(kPayloadMagic));
    put(f, (uint32_t)version.size());
    f.write(version.data(), (std::streamsize)version.size());
    put(f, (uint32_t)items.size());
    put(f, totalRaw);

    uint64_t storedTotal = 0;
    for (const auto& it : items) {
        put(f, (uint16_t)it.relPath.size());
        f.write(it.relPath.data(), (std::streamsize)it.relPath.size());
        // Raw size is recovered from the source for stored files too.
        const uint64_t rawSize = it.method == kStored ? (uint64_t)it.stored.size()
                                                      : (uint64_t)fs::file_size(it.source);
        put(f, rawSize);
        put(f, (uint64_t)it.stored.size());
        put(f, it.method);
        put(f, it.crc);
        f.write(reinterpret_cast<const char*>(it.stored.data()), (std::streamsize)it.stored.size());
        storedTotal += it.stored.size();
    }
    put(f, payloadOffset);
    f.write(kFooterMagic, sizeof(kFooterMagic));
    f.close();
    if (!f) { std::fprintf(stderr, "write failed\n"); return 1; }

    std::printf("Wrote %ls\n  %.1f MB -> %.1f MB\n", output.wstring().c_str(),
                totalRaw / 1048576.0, storedTotal / 1048576.0);
    return 0;
}
