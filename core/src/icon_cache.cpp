#include "ktm/icon_cache.hpp"
#include "ktm/win_utils.hpp"

#include <cstring>
#include <mutex>
#include <unordered_map>

#include <Windows.h>
#include <shellapi.h>
#include <wincodec.h>

namespace ktm {

namespace {

RgbaImagePtr hicon_to_rgba(HICON hicon, int target_dim = 0) {
    if (!hicon) {
        return nullptr;
    }

    ICONINFO icon_info{};
    if (!::GetIconInfo(hicon, &icon_info)) {
        return nullptr;
    }

    BITMAP bm{};
    HBITMAP target_bmp = icon_info.hbmColor ? icon_info.hbmColor : icon_info.hbmMask;
    if (!target_bmp || ::GetObjectW(target_bmp, sizeof(bm), &bm) == 0) {
        if (icon_info.hbmColor) ::DeleteObject(icon_info.hbmColor);
        if (icon_info.hbmMask) ::DeleteObject(icon_info.hbmMask);
        return nullptr;
    }

    const int src_w = bm.bmWidth;
    const int src_h = icon_info.hbmColor ? bm.bmHeight : (bm.bmHeight / 2);
    if (src_w <= 0 || src_h <= 0 || src_w > 256 || src_h > 256) {
        if (icon_info.hbmColor) ::DeleteObject(icon_info.hbmColor);
        if (icon_info.hbmMask) ::DeleteObject(icon_info.hbmMask);
        return nullptr;
    }
    const int width = (target_dim > 0) ? target_dim : src_w;
    const int height = (target_dim > 0) ? target_dim : src_h;

    HDC screen_dc = ::GetDC(nullptr);
    HDC mem_dc = ::CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = ::CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    RgbaImagePtr result;

    if (dib && bits) {
        HGDIOBJ old_obj = ::SelectObject(mem_dc, dib);
        std::memset(bits, 0, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
        ::DrawIconEx(mem_dc, 0, 0, hicon, width, height, 0, nullptr, DI_NORMAL);
        ::SelectObject(mem_dc, old_obj);

        auto img = std::make_shared<RgbaImage>();
        img->width = static_cast<uint32_t>(width);
        img->height = static_cast<uint32_t>(height);
        img->pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);

        const auto* src = static_cast<const uint8_t*>(bits);
        uint8_t* dst = img->pixels.data();
        const std::size_t pixel_count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

        bool has_any_alpha = false;
        for (std::size_t i = 0; i < pixel_count; ++i) {
            // Convert BGRA -> RGBA
            dst[i * 4 + 0] = src[i * 4 + 2];
            dst[i * 4 + 1] = src[i * 4 + 1];
            dst[i * 4 + 2] = src[i * 4 + 0];
            dst[i * 4 + 3] = src[i * 4 + 3];
            if (src[i * 4 + 3] != 0) {
                has_any_alpha = true;
            }
        }

        // Legacy 24-bit icons without alpha channel: force opaque for non-black pixels
        if (!has_any_alpha) {
            for (std::size_t i = 0; i < pixel_count; ++i) {
                if (dst[i * 4 + 0] != 0 || dst[i * 4 + 1] != 0 || dst[i * 4 + 2] != 0) {
                    dst[i * 4 + 3] = 255;
                }
            }
        }
        result = std::move(img);
    }

    if (dib) ::DeleteObject(dib);
    if (mem_dc) ::DeleteDC(mem_dc);
    if (screen_dc) ::ReleaseDC(nullptr, screen_dc);
    if (icon_info.hbmColor) ::DeleteObject(icon_info.hbmColor);
    if (icon_info.hbmMask) ::DeleteObject(icon_info.hbmMask);

    return result;
}

RgbaImagePtr decode_image_wic(const std::wstring& wpath, int target_dim) {
    if (wpath.empty()) return nullptr;
    HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = (co_hr == S_OK || co_hr == S_FALSE);

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory));
    RgbaImagePtr out;
    if (SUCCEEDED(hr) && factory) {
        IWICBitmapDecoder* decoder = nullptr;
        hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder);
        if (SUCCEEDED(hr) && decoder) {
            IWICBitmapFrameDecode* frame = nullptr;
            if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                UINT src_w = 0, src_h = 0;
                frame->GetSize(&src_w, &src_h);
                IWICBitmapSource* source = frame;
                source->AddRef();

                if (target_dim > 0 && (src_w != static_cast<UINT>(target_dim) || src_h != static_cast<UINT>(target_dim))) {
                    IWICBitmapScaler* scaler = nullptr;
                    if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler) {
                        if (SUCCEEDED(scaler->Initialize(source, static_cast<UINT>(target_dim),
                                                         static_cast<UINT>(target_dim),
                                                         WICBitmapInterpolationModeFant))) {
                            source->Release();
                            source = scaler;
                        } else {
                            scaler->Release();
                        }
                    }
                }

                IWICFormatConverter* conv = nullptr;
                if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                    if (SUCCEEDED(conv->Initialize(source, GUID_WICPixelFormat32bppRGBA,
                                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                                   WICBitmapPaletteTypeCustom))) {
                        UINT w = 0, h = 0;
                        conv->GetSize(&w, &h);
                        if (w > 0 && h > 0 && w <= 512 && h <= 512) {
                            auto img = std::make_shared<RgbaImage>();
                            img->width = static_cast<int>(w);
                            img->height = static_cast<int>(h);
                            img->pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                            if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4,
                                                           static_cast<UINT>(img->pixels.size()),
                                                           img->pixels.data()))) {
                                out = std::move(img);
                            }
                        }
                    }
                    conv->Release();
                }
                source->Release();
                frame->Release();
            }
            decoder->Release();
        }
        factory->Release();
    }
    if (need_uninit) {
        ::CoUninitialize();
    }
    return out;
}

RgbaImagePtr extract_file_icon_rgba(const std::wstring& wpath, bool large_icon) {
    if (wpath.empty()) {
        return nullptr;
    }
    const int target_dim = large_icon
        ? std::max(32, ::GetSystemMetrics(SM_CXICON))
        : std::max(16, ::GetSystemMetrics(SM_CXSMICON));

    if (wpath.size() >= 4) {
        std::wstring ext = wpath.substr(wpath.size() - 4);
        for (wchar_t& ch : ext) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        if (ext == L".png" || ext == L".jpg" || ext == L".bmp") {
            if (auto wic = decode_image_wic(wpath, target_dim)) {
                return wic;
            }
        }
    }

    HICON hicon = nullptr;
    UINT extracted = large_icon
                         ? ::ExtractIconExW(wpath.c_str(), 0, &hicon, nullptr, 1)
                         : ::ExtractIconExW(wpath.c_str(), 0, nullptr, &hicon, 1);
    if (extracted > 0 && hicon) {
        auto img = hicon_to_rgba(hicon, target_dim);
        ::DestroyIcon(hicon);
        if (img) {
            return img;
        }
    }
    return nullptr;
}

std::wstring find_best_scaled_logo(const std::wstring& full_base_path) {
    if (::GetFileAttributesW(full_base_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return full_base_path;
    }
    const std::size_t dot = full_base_path.rfind(L'.');
    const std::size_t slash = full_base_path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return {};
    }
    const std::wstring dir = (slash != std::wstring::npos) ? full_base_path.substr(0, slash + 1) : L"";
    const std::wstring stem = full_base_path.substr(0, dot);
    const std::wstring ext = full_base_path.substr(dot);
    const std::wstring pattern = stem + L".*" + ext;

    WIN32_FIND_DATAW fd{};
    HANDLE hf = ::FindFirstFileW(pattern.c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::wstring best;
    int best_score = -1000;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring fname = fd.cFileName;
        std::wstring low = fname;
        for (wchar_t& ch : low) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        int score = 0;
        if (low.find(L"contrast-") != std::wstring::npos) score -= 500;
        if (low.find(L"altform-unplated") != std::wstring::npos) score += 100;
        if (low.find(L"targetsize-24") != std::wstring::npos) score += 90;
        else if (low.find(L"targetsize-32") != std::wstring::npos) score += 85;
        else if (low.find(L"targetsize-20") != std::wstring::npos) score += 80;
        else if (low.find(L"targetsize-48") != std::wstring::npos) score += 75;
        else if (low.find(L"scale-150") != std::wstring::npos) score += 70;
        else if (low.find(L"scale-125") != std::wstring::npos) score += 68;
        else if (low.find(L"scale-100") != std::wstring::npos) score += 65;
        else if (low.find(L"scale-200") != std::wstring::npos) score += 60;
        if (score > best_score) {
            best_score = score;
            best = dir + fname;
        }
    } while (::FindNextFileW(hf, &fd));
    ::FindClose(hf);
    return best;
}

std::wstring resolve_package_logo_path(const std::string& package_full_name) {
    if (package_full_name.empty()) {
        return {};
    }
    using GetPkgPathFn = LONG(WINAPI*)(PCWSTR, UINT32*, PWSTR);
    static GetPkgPathFn fn = []() -> GetPkgPathFn {
        HMODULE h = ::GetModuleHandleW(L"kernel32.dll");
        return h ? reinterpret_cast<GetPkgPathFn>(::GetProcAddress(h, "GetPackagePathByFullName")) : nullptr;
    }();
    if (!fn) {
        return {};
    }
    const std::wstring wpkg = win::utf8_to_wide(package_full_name);
    UINT32 path_len = 0;
    if (fn(wpkg.c_str(), &path_len, nullptr) != ERROR_INSUFFICIENT_BUFFER || path_len < 2 || path_len > 1024) {
        return {};
    }
    std::wstring pkg_dir(path_len, L'\0');
    if (fn(wpkg.c_str(), &path_len, pkg_dir.data()) != ERROR_SUCCESS) {
        return {};
    }
    while (!pkg_dir.empty() && pkg_dir.back() == L'\0') pkg_dir.pop_back();
    if (pkg_dir.empty()) {
        return {};
    }

    const std::wstring manifest_path = pkg_dir + L"\\AppxManifest.xml";
    HANDLE hf = ::CreateFileW(manifest_path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        return {};
    }
    LARGE_INTEGER sz{};
    std::string xml;
    if (::GetFileSizeEx(hf, &sz) && sz.QuadPart > 0 && sz.QuadPart < 2 * 1024 * 1024) {
        xml.resize(static_cast<std::size_t>(sz.QuadPart));
        DWORD rd = 0;
        if (!::ReadFile(hf, xml.data(), static_cast<DWORD>(xml.size()), &rd, nullptr)) {
            xml.clear();
        } else {
            xml.resize(rd);
        }
    }
    ::CloseHandle(hf);
    if (xml.empty()) {
        return {};
    }

    const std::string low = win::to_lower_ascii(xml);
    auto extract_attr = [&](const char* attr_low) -> std::string {
        const std::size_t p = low.find(attr_low);
        if (p == std::string::npos) return {};
        const std::size_t q1 = xml.find('"', p + std::strlen(attr_low));
        if (q1 == std::string::npos) return {};
        const std::size_t q2 = xml.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 <= q1 + 1) return {};
        return xml.substr(q1 + 1, q2 - q1 - 1);
    };
    auto extract_tag = [&](const char* open_low, const char* close_low) -> std::string {
        const std::size_t p = low.find(open_low);
        if (p == std::string::npos) return {};
        const std::size_t start = p + std::strlen(open_low);
        const std::size_t end = low.find(close_low, start);
        if (end == std::string::npos || end <= start) return {};
        return xml.substr(start, end - start);
    };

    const std::string candidates[] = {
        extract_attr("square44x44logo="),
        extract_attr("square150x150logo="),
        extract_tag("<logo>", "</logo>"),
    };
    for (const auto& rel : candidates) {
        if (rel.empty()) continue;
        std::wstring wrel = win::utf8_to_wide(rel);
        for (wchar_t& ch : wrel) {
            if (ch == L'/') ch = L'\\';
        }
        std::wstring found = find_best_scaled_logo(pkg_dir + L"\\" + wrel);
        if (!found.empty()) {
            return found;
        }
    }
    return {};
}

RgbaImagePtr load_system_dll_icon(const wchar_t* dll_name, WORD res_id, int dim) {
    wchar_t sys_dir[MAX_PATH]{};
    const UINT n = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return nullptr;
    }
    std::wstring path(sys_dir, n);
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    path += dll_name;

    HMODULE hmod = ::LoadLibraryExW(
        path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!hmod) {
        return nullptr;
    }
    RgbaImagePtr img;
    HICON h = static_cast<HICON>(::LoadImageW(
        hmod, MAKEINTRESOURCEW(res_id), IMAGE_ICON, dim, dim, 0));
    if (h) {
        img = hicon_to_rgba(h, dim);
        ::DestroyIcon(h);
    }
    ::FreeLibrary(hmod);
    return img;
}

} // namespace

struct IconCache::Impl {
    mutable std::mutex mutex;
    std::unordered_map<std::string, RgbaImagePtr> cache;
    RgbaImagePtr default_small;
    RgbaImagePtr default_large;
    RgbaImagePtr service_host_small;
    RgbaImagePtr service_host_large;
    RgbaImagePtr service_small;
    RgbaImagePtr service_large;

    RgbaImagePtr get_default_locked(bool large_icon) {
        auto& slot = large_icon ? default_large : default_small;
        if (!slot) {
            const int dim = large_icon
                ? std::max(32, ::GetSystemMetrics(SM_CXICON))
                : std::max(16, ::GetSystemMetrics(SM_CXSMICON));
            // Windows 11 SIID_APPLICATION stock icon (imageres.dll resource ID 15) loaded as datafile
            // without pulling in shell32 icon cache.
            slot = load_system_dll_icon(L"imageres.dll", 15, dim);
            if (!slot) {
                HICON h = static_cast<HICON>(::LoadImageW(
                    nullptr, MAKEINTRESOURCEW(32512), IMAGE_ICON, dim, dim, LR_SHARED));
                if (!h) {
                    h = ::LoadIconW(nullptr, IDI_APPLICATION);
                }
                slot = hicon_to_rgba(h, dim);
            }
        }
        return slot;
    }

    RgbaImagePtr get_service_host_locked(bool large_icon) {
        auto& slot = large_icon ? service_host_large : service_host_small;
        if (!slot) {
            const int dim = large_icon
                ? std::max(32, ::GetSystemMetrics(SM_CXICON))
                : std::max(16, ::GetSystemMetrics(SM_CXSMICON));
            slot = load_system_dll_icon(L"Taskmgr.exe", 30654, dim);
            if (!slot) {
                slot = load_system_dll_icon(L"imageres.dll", 68, dim);
            }
            if (!slot) {
                slot = get_default_locked(large_icon);
            }
        }
        return slot;
    }

    RgbaImagePtr get_service_locked(bool large_icon) {
        auto& slot = large_icon ? service_large : service_small;
        if (!slot) {
            const int dim = large_icon
                ? std::max(32, ::GetSystemMetrics(SM_CXICON))
                : std::max(16, ::GetSystemMetrics(SM_CXSMICON));
            slot = load_system_dll_icon(L"filemgmt.dll", 236, dim);
            if (!slot) {
                slot = get_service_host_locked(large_icon);
            }
        }
        return slot;
    }
};

IconCache::IconCache() : impl_(std::make_unique<Impl>()) {}
IconCache::~IconCache() = default;

RgbaImagePtr IconCache::get_icon_for_path(const std::string& file_path, bool large_icon) {
    if (file_path.empty()) {
        return default_app_icon(large_icon);
    }

    std::string key = (large_icon ? "L:" : "S:") + win::to_lower_ascii(file_path);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    RgbaImagePtr img = extract_file_icon_rgba(win::utf8_to_wide(file_path), large_icon);

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!img) {
        img = impl_->get_default_locked(large_icon);
    }
    impl_->cache.emplace(std::move(key), img);
    return img;
}

RgbaImagePtr IconCache::get_icon_for_window(uint64_t hwnd_value, const std::string& fallback_path) {
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_value));
    const int sm_dim = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
    if (hwnd && ::IsWindow(hwnd)) {
        DWORD_PTR icon_res = 0;
        if (::SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 50, &icon_res) && icon_res) {
            if (auto img = hicon_to_rgba(reinterpret_cast<HICON>(icon_res), sm_dim)) {
                return img;
            }
        }
        if (::SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 50, &icon_res) && icon_res) {
            if (auto img = hicon_to_rgba(reinterpret_cast<HICON>(icon_res), sm_dim)) {
                return img;
            }
        }
        ULONG_PTR cls_icon = ::GetClassLongPtrW(hwnd, GCLP_HICONSM);
        if (cls_icon) {
            if (auto img = hicon_to_rgba(reinterpret_cast<HICON>(cls_icon), sm_dim)) {
                return img;
            }
        }
    }
    return get_icon_for_path(fallback_path, false);
}

RgbaImagePtr IconCache::get_icon_for_package(const std::string& package_full_name, const std::string& fallback_path) {
    if (package_full_name.empty()) {
        return get_icon_for_path(fallback_path, false);
    }
    std::string key = "PKG:" + win::to_lower_ascii(package_full_name);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    const int sm_dim = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
    RgbaImagePtr img;
    const std::wstring logo_path = resolve_package_logo_path(package_full_name);
    if (!logo_path.empty()) {
        img = decode_image_wic(logo_path, sm_dim);
    }
    if (!img) {
        img = get_icon_for_path(fallback_path, false);
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.emplace(std::move(key), img);
    return img;
}

RgbaImagePtr IconCache::default_app_icon(bool large_icon) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->get_default_locked(large_icon);
}

RgbaImagePtr IconCache::service_host_icon(bool large_icon) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->get_service_host_locked(large_icon);
}

RgbaImagePtr IconCache::service_icon(bool large_icon) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->get_service_locked(large_icon);
}

void IconCache::clear() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.clear();
}

std::size_t IconCache::cached_count() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->cache.size();
}

} // namespace ktm
