#include "ktm/signature_cache.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <wincrypt.h>
#include <mscat.h>
#include <softpub.h>
#include <wintrust.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ktm {

namespace {

struct WinTrustApi {
    HMODULE mod = nullptr;
    using FnVerifyTrust = LONG(WINAPI*)(HWND, GUID*, LPVOID);
    using FnAcquire2 = BOOL(WINAPI*)(HCATADMIN*, const GUID*, PCWSTR, PCCERT_STRONG_SIGN_PARA, DWORD);
    using FnAcquire1 = BOOL(WINAPI*)(HCATADMIN*, const GUID*, DWORD);
    using FnRelease = BOOL(WINAPI*)(HCATADMIN, DWORD);
    using FnCalcHash2 = BOOL(WINAPI*)(HCATADMIN, HANDLE, DWORD*, BYTE*, DWORD);
    using FnCalcHash1 = BOOL(WINAPI*)(HANDLE, DWORD*, BYTE*, DWORD);
    using FnEnumCat = HCATINFO(WINAPI*)(HCATADMIN, BYTE*, DWORD, DWORD, HCATINFO*);
    using FnCatInfo = BOOL(WINAPI*)(HCATINFO, CATALOG_INFO*, DWORD);
    using FnReleaseCat = BOOL(WINAPI*)(HCATADMIN, HCATINFO, DWORD);

    FnVerifyTrust verify_trust = nullptr;
    FnAcquire2 acquire2 = nullptr;
    FnAcquire1 acquire1 = nullptr;
    FnRelease release = nullptr;
    FnCalcHash2 calc_hash2 = nullptr;
    FnCalcHash1 calc_hash1 = nullptr;
    FnEnumCat enum_cat = nullptr;
    FnCatInfo cat_info = nullptr;
    FnReleaseCat release_cat = nullptr;

    static const WinTrustApi& get() {
        static WinTrustApi api = []() {
            WinTrustApi a{};
            a.mod = ::LoadLibraryW(L"wintrust.dll");
            if (a.mod) {
                a.verify_trust = reinterpret_cast<FnVerifyTrust>(::GetProcAddress(a.mod, "WinVerifyTrust"));
                a.acquire2 = reinterpret_cast<FnAcquire2>(::GetProcAddress(a.mod, "CryptCATAdminAcquireContext2"));
                a.acquire1 = reinterpret_cast<FnAcquire1>(::GetProcAddress(a.mod, "CryptCATAdminAcquireContext"));
                a.release = reinterpret_cast<FnRelease>(::GetProcAddress(a.mod, "CryptCATAdminReleaseContext"));
                a.calc_hash2 = reinterpret_cast<FnCalcHash2>(::GetProcAddress(a.mod, "CryptCATAdminCalcHashFromFileHandle2"));
                a.calc_hash1 = reinterpret_cast<FnCalcHash1>(::GetProcAddress(a.mod, "CryptCATAdminCalcHashFromFileHandle"));
                a.enum_cat = reinterpret_cast<FnEnumCat>(::GetProcAddress(a.mod, "CryptCATAdminEnumCatalogFromHash"));
                a.cat_info = reinterpret_cast<FnCatInfo>(::GetProcAddress(a.mod, "CryptCATCatalogInfoFromContext"));
                a.release_cat = reinterpret_cast<FnReleaseCat>(::GetProcAddress(a.mod, "CryptCATAdminReleaseCatalogContext"));
            }
            return a;
        }();
        return api;
    }
};

struct CatalogContextPair {
    HCATADMIN sha256 = nullptr;
    HCATADMIN sha1 = nullptr;

    void ensure_open(const WinTrustApi& api) {
        if (!sha256 && api.acquire2) {
            api.acquire2(&sha256, nullptr, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        }
        if (!sha1 && api.acquire1) {
            api.acquire1(&sha1, nullptr, 0);
        }
    }

    void close(const WinTrustApi& api) {
        if (sha256 && api.release) {
            api.release(sha256, 0);
            sha256 = nullptr;
        }
        if (sha1 && api.release) {
            api.release(sha1, 0);
            sha1 = nullptr;
        }
    }
};

// Lightweight PE header sanity check (avoids running WinVerifyTrust on non-PE or unreadable files).
// Returns: 1 = valid PE with non-empty security directory, 0 = valid PE without security directory, -1 = not a PE.
int inspect_pe_header(HANDLE hfile, uint64_t file_size) {
    if (file_size < sizeof(IMAGE_DOS_HEADER)) return -1;

    IMAGE_DOS_HEADER dos{};
    DWORD read = 0;
    LARGE_INTEGER zero{};
    if (!::SetFilePointerEx(hfile, zero, nullptr, FILE_BEGIN)) return -1;
    if (!::ReadFile(hfile, &dos, sizeof(dos), &read, nullptr) || read != sizeof(dos)) return -1;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return -1;
    if (dos.e_lfanew <= 0 || static_cast<uint64_t>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + 2 > file_size) {
        return -1;
    }

    LARGE_INTEGER nt_off{};
    nt_off.QuadPart = dos.e_lfanew;
    if (!::SetFilePointerEx(hfile, nt_off, nullptr, FILE_BEGIN)) return -1;

    uint8_t nt_buf[sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + sizeof(IMAGE_OPTIONAL_HEADER64)]{};
    const DWORD to_read = static_cast<DWORD>(std::min<uint64_t>(
        sizeof(nt_buf), file_size - static_cast<uint64_t>(dos.e_lfanew)));
    if (!::ReadFile(hfile, nt_buf, to_read, &read, nullptr) || read < sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + 2) {
        return -1;
    }

    DWORD pe_sig = 0;
    std::memcpy(&pe_sig, nt_buf, sizeof(DWORD));
    if (pe_sig != IMAGE_NT_SIGNATURE) return -1;

    const uint8_t* opt_ptr = nt_buf + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    const size_t opt_avail = read - (sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER));

    WORD magic = 0;
    std::memcpy(&magic, opt_ptr, sizeof(WORD));

    IMAGE_DATA_DIRECTORY sec_dir{};
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (opt_avail < sizeof(IMAGE_OPTIONAL_HEADER64)) return -1;
        IMAGE_OPTIONAL_HEADER64 opt64{};
        std::memcpy(&opt64, opt_ptr, sizeof(opt64));
        if (opt64.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_SECURITY) {
            sec_dir = opt64.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
        }
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        if (opt_avail < sizeof(IMAGE_OPTIONAL_HEADER32)) return -1;
        IMAGE_OPTIONAL_HEADER32 opt32{};
        std::memcpy(&opt32, opt_ptr, sizeof(opt32));
        if (opt32.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_SECURITY) {
            sec_dir = opt32.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
        }
    } else {
        return -1;
    }

    return (sec_dir.VirtualAddress != 0 && sec_dir.Size != 0) ? 1 : 0;
}

std::wstring bytes_to_upper_hex(const BYTE* data, DWORD len) {
    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.resize(static_cast<size_t>(len) * 2u);
    for (DWORD i = 0; i < len; ++i) {
        out[static_cast<size_t>(i) * 2u]     = kHex[(data[i] >> 4) & 0xFu];
        out[static_cast<size_t>(i) * 2u + 1] = kHex[data[i] & 0xFu];
    }
    return out;
}

// Offline WinVerifyTrust check for an embedded Authenticode signature.
// Returns ERROR_SUCCESS if valid & trusted, TRUST_E_NOSIGNATURE if unsigned, or error code if invalid/forged.
LONG verify_embedded_trust(const WinTrustApi& api, const std::wstring& wpath, HANDLE hfile) {
    if (!api.verify_trust) return TRUST_E_PROVIDER_UNKNOWN;

    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = wpath.c_str();
    file_info.hFile = hfile;
    file_info.pgKnownSubject = nullptr;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA wtd{};
    wtd.cbStruct = sizeof(wtd);
    wtd.dwUIChoice = WTD_UI_NONE;
    wtd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wtd.dwUnionChoice = WTD_CHOICE_FILE;
    wtd.pFile = &file_info;
    wtd.dwStateAction = WTD_STATEACTION_VERIFY;
    wtd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE | WTD_SAFER_FLAG;

    const LONG status = api.verify_trust(nullptr, &action, &wtd);

    wtd.dwStateAction = WTD_STATEACTION_CLOSE;
    api.verify_trust(nullptr, &action, &wtd);
    return status;
}

// Offline WinVerifyTrust check against a Windows CatRoot catalog entry.
// Returns Signed if verified, Invalid if a catalog matched but failed trust verification, Unsigned if no catalog matched.
SignatureStatus verify_catalog_trust(
    const WinTrustApi& api,
    CatalogContextPair& cats,
    const std::wstring& wpath,
    HANDLE hfile) {
    if (!api.verify_trust || !api.enum_cat || !api.cat_info || !api.release_cat) {
        return SignatureStatus::Unsigned;
    }
    cats.ensure_open(api);

    auto try_cat = [&](HCATADMIN hcat, BYTE* hash, DWORD hash_len) -> SignatureStatus {
        HCATINFO prev = nullptr;
        bool found_any = false;
        while (HCATINFO info = api.enum_cat(hcat, hash, hash_len, 0, &prev)) {
            found_any = true;
            CATALOG_INFO ci{};
            ci.cbStruct = sizeof(ci);
            LONG vres = TRUST_E_NOSIGNATURE;
            if (api.cat_info(info, &ci, 0)) {
                const std::wstring tag = bytes_to_upper_hex(hash, hash_len);
                WINTRUST_CATALOG_INFO wci{};
                wci.cbStruct = sizeof(wci);
                wci.pcwszCatalogFilePath = ci.wszCatalogFile;
                wci.pcwszMemberTag = tag.c_str();
                wci.pcwszMemberFilePath = wpath.c_str();
                wci.hMemberFile = hfile;
                wci.pbCalculatedFileHash = hash;
                wci.cbCalculatedFileHash = hash_len;

                GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
                WINTRUST_DATA wtd{};
                wtd.cbStruct = sizeof(wtd);
                wtd.dwUIChoice = WTD_UI_NONE;
                wtd.fdwRevocationChecks = WTD_REVOKE_NONE;
                wtd.dwUnionChoice = WTD_CHOICE_CATALOG;
                wtd.pCatalog = &wci;
                wtd.dwStateAction = WTD_STATEACTION_VERIFY;
                wtd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE | WTD_SAFER_FLAG;

                vres = api.verify_trust(nullptr, &action, &wtd);

                wtd.dwStateAction = WTD_STATEACTION_CLOSE;
                api.verify_trust(nullptr, &action, &wtd);
            }
            if (vres == ERROR_SUCCESS) {
                api.release_cat(hcat, info, 0);
                return SignatureStatus::Signed;
            }
            prev = info;
        }
        return found_any ? SignatureStatus::Invalid : SignatureStatus::Unsigned;
    };

    bool saw_invalid = false;

    // 1. SHA-256 catalog lookup (modern Windows 10/11 system binaries)
    if (cats.sha256 && api.calc_hash2) {
        DWORD hash_len = 0;
        api.calc_hash2(cats.sha256, hfile, &hash_len, nullptr, 0);
        if (hash_len > 0 && hash_len <= 128) {
            BYTE hash[128]{};
            if (api.calc_hash2(cats.sha256, hfile, &hash_len, hash, 0)) {
                const SignatureStatus st = try_cat(cats.sha256, hash, hash_len);
                if (st == SignatureStatus::Signed) return SignatureStatus::Signed;
                if (st == SignatureStatus::Invalid) saw_invalid = true;
            }
        }
    }

    // 2. Fallback to SHA-1 catalog lookup (older system components/drivers)
    if (cats.sha1 && api.calc_hash1) {
        DWORD hash_len = 0;
        api.calc_hash1(hfile, &hash_len, nullptr, 0);
        if (hash_len > 0 && hash_len <= 128) {
            BYTE hash[128]{};
            if (api.calc_hash1(hfile, &hash_len, hash, 0)) {
                const SignatureStatus st = try_cat(cats.sha1, hash, hash_len);
                if (st == SignatureStatus::Signed) return SignatureStatus::Signed;
                if (st == SignatureStatus::Invalid) saw_invalid = true;
            }
        }
    }

    return saw_invalid ? SignatureStatus::Invalid : SignatureStatus::Unsigned;
}

SignatureStatus inspect_file_with_cats(const std::string& image_path, CatalogContextPair& cats) {
    if (image_path.empty()) return SignatureStatus::Unknown;

    std::wstring wpath = win::utf8_to_wide(image_path);
    if (wpath.empty()) return SignatureStatus::Unknown;

    HANDLE hfile = ::CreateFileW(
        wpath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hfile == INVALID_HANDLE_VALUE) {
        return SignatureStatus::Unknown;
    }

    LARGE_INTEGER fsz{};
    if (!::GetFileSizeEx(hfile, &fsz) || fsz.QuadPart <= 0) {
        ::CloseHandle(hfile);
        return SignatureStatus::Unknown;
    }

    const int pe_res = inspect_pe_header(hfile, static_cast<uint64_t>(fsz.QuadPart));
    if (pe_res < 0) {
        ::CloseHandle(hfile);
        return SignatureStatus::Unknown;
    }

    const auto& api = WinTrustApi::get();
    if (!api.verify_trust) {
        ::CloseHandle(hfile);
        return SignatureStatus::Unknown;
    }

    if (pe_res == 1) {
        // PE declares an embedded Authenticode signature directory: cryptographically verify it!
        const LONG st = verify_embedded_trust(api, wpath, hfile);
        if (st == ERROR_SUCCESS) {
            ::CloseHandle(hfile);
            return SignatureStatus::Signed;
        }
        // Embedded signature present but failed verification (forged, tampered, untrusted root, malformed):
        // check if a valid Windows catalog somehow covers it; otherwise flag as Invalid (red).
        const SignatureStatus cat_st = verify_catalog_trust(api, cats, wpath, hfile);
        ::CloseHandle(hfile);
        return (cat_st == SignatureStatus::Signed) ? SignatureStatus::Signed : SignatureStatus::Invalid;
    }

    // No embedded signature directory: check Windows CatRoot catalog signatures
    const SignatureStatus cat_st = verify_catalog_trust(api, cats, wpath, hfile);
    ::CloseHandle(hfile);
    return cat_st;
}

} // namespace

BinarySignatureCache::BinarySignatureCache()
    : worker_([this]() { worker_loop(); }) {}

BinarySignatureCache::~BinarySignatureCache() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

SignatureStatus BinarySignatureCache::query_async(const std::string& image_path) {
    if (image_path.empty()) return SignatureStatus::Unknown;

    std::string key = win::to_lower_ascii(image_path);
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cache_.find(key);
    if (it != cache_.end()) {
        switch (it->second) {
            case CacheState::Signed:   return SignatureStatus::Signed;
            case CacheState::Unsigned: return SignatureStatus::Unsigned;
            case CacheState::Invalid:  return SignatureStatus::Invalid;
            default:                   return SignatureStatus::Unknown;
        }
    }

    // Bound cache size defensively for long-running sessions
    if (cache_.size() >= 4096) {
        cache_.clear();
    }

    cache_.emplace(key, CacheState::Pending);
    queue_.emplace_back(std::move(key), image_path);
    cv_.notify_one();
    return SignatureStatus::Unknown;
}

SignatureStatus BinarySignatureCache::inspect_file_sync(const std::string& image_path) {
    const auto& api = WinTrustApi::get();
    CatalogContextPair cats{};
    const SignatureStatus st = inspect_file_with_cats(image_path, cats);
    cats.close(api);
    return st;
}

void BinarySignatureCache::worker_loop() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const auto& api = WinTrustApi::get();
    CatalogContextPair cats{};

    for (;;) {
        std::pair<std::string, std::string> job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (queue_.empty() && !stop_) {
                if (!cv_.wait_for(lock, std::chrono::seconds(2), [this]() { return stop_ || !queue_.empty(); })) {
                    lock.unlock();
                    cats.close(api);
                    lock.lock();
                    cv_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
                }
            }
            if (stop_) break;
            if (queue_.empty()) continue;
            job = std::move(queue_.front());
            queue_.pop_front();
        }

        const SignatureStatus res = inspect_file_with_cats(job.second, cats);
        CacheState cs = CacheState::Unknown;
        if (res == SignatureStatus::Signed) cs = CacheState::Signed;
        else if (res == SignatureStatus::Unsigned) cs = CacheState::Unsigned;
        else if (res == SignatureStatus::Invalid) cs = CacheState::Invalid;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = cache_.find(job.first);
            if (it != cache_.end()) {
                it->second = cs;
            }
        }
    }

    cats.close(api);
}

} // namespace ktm
