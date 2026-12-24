#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace ktm {

enum class SignatureStatus : uint8_t {
    Unknown  = 0, // Not yet checked, empty path, or inaccessible file
    Signed   = 1, // Valid, trusted embedded Authenticode or Windows Catalog signature
    Unsigned = 2, // Accessible PE binary with no signature (highlight yellow)
    Invalid  = 3  // Forged, tampered, untrusted, or failed signature verification (highlight red)
};

// Lightweight, non-blocking, deduplicated PE binary signature verifier & cache.
// Runs offline WinVerifyTrust (embedded Authenticode + Windows CatRoot catalog verification)
// on a single low-priority background thread (zero network I/O, ~15-30 KB cache footprint).
class BinarySignatureCache {
public:
    BinarySignatureCache();
    ~BinarySignatureCache();

    BinarySignatureCache(const BinarySignatureCache&) = delete;
    BinarySignatureCache& operator=(const BinarySignatureCache&) = delete;

    // Non-blocking lookup: returns cached status immediately, or queues background check
    // and returns SignatureStatus::Unknown until resolved.
    [[nodiscard]] SignatureStatus query_async(const std::string& image_path);

    // Synchronous check for unit tests or explicit inspection.
    [[nodiscard]] static SignatureStatus inspect_file_sync(const std::string& image_path);

private:
    enum class CacheState : uint8_t {
        Pending  = 0,
        Unknown  = 1,
        Signed   = 2,
        Unsigned = 3,
        Invalid  = 4
    };

    void worker_loop();

    std::mutex mutex_;
    std::condition_variable cv_;
    std::unordered_map<std::string, CacheState> cache_;
    std::deque<std::pair<std::string, std::string>> queue_; // (normalized_key, original_path)
    bool stop_ = false;
    std::thread worker_;
};

} // namespace ktm
