#include "ktm/icon_cache.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <Windows.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>

namespace ktm {

namespace {

void box_scale_straight_rgba(RgbaImage& img, int target_dim) {
    if (target_dim <= 0 ||
        (img.width == static_cast<uint32_t>(target_dim) && img.height == static_cast<uint32_t>(target_dim))) {
        return;
    }
    const int sw = static_cast<int>(img.width);
    const int sh = static_cast<int>(img.height);
    if (sw <= 0 || sh <= 0) return;

    std::vector<uint8_t> out(static_cast<std::size_t>(target_dim) * static_cast<std::size_t>(target_dim) * 4, 0);
    for (int dy = 0; dy < target_dim; ++dy) {
        const int sy0 = dy * sh / target_dim;
        const int sy1 = std::max(sy0 + 1, (dy + 1) * sh / target_dim);
        for (int dx = 0; dx < target_dim; ++dx) {
            const int sx0 = dx * sw / target_dim;
            const int sx1 = std::max(sx0 + 1, (dx + 1) * sw / target_dim);
            uint64_t r = 0, g = 0, b = 0, a = 0;
            uint32_t n = 0;
            for (int sy = sy0; sy < sy1 && sy < sh; ++sy) {
                for (int sx = sx0; sx < sx1 && sx < sw; ++sx) {
                    const std::size_t si = (static_cast<std::size_t>(sy) * sw + sx) * 4;
                    const uint32_t sa = img.pixels[si + 3];
                    r += static_cast<uint64_t>(img.pixels[si + 0]) * sa;
                    g += static_cast<uint64_t>(img.pixels[si + 1]) * sa;
                    b += static_cast<uint64_t>(img.pixels[si + 2]) * sa;
                    a += sa;
                    ++n;
                }
            }
            if (n == 0 || a == 0) continue;
            const std::size_t di = (static_cast<std::size_t>(dy) * target_dim + dx) * 4;
            out[di + 0] = static_cast<uint8_t>(r / a);
            out[di + 1] = static_cast<uint8_t>(g / a);
            out[di + 2] = static_cast<uint8_t>(b / a);
            out[di + 3] = static_cast<uint8_t>(a / n);
        }
    }
    img.width = static_cast<uint32_t>(target_dim);
    img.height = static_cast<uint32_t>(target_dim);
    img.pixels = std::move(out);
}

// Reads the icon's own 32bpp color bitmap. The DIB keeps the straight
// (non-premultiplied) alpha of the icon resource, which is what the shell image list
// and the original Task Manager draw. Rasterizing with DrawIconEx instead composites the
// icon onto the (black) destination, so every semi-transparent edge pixel is pre-multiplied
// and turns into a dark rim once the RGBA is blended again.
RgbaImagePtr icon_bitmap_to_rgba(HBITMAP hbm, int target_dim) {
    if (!hbm) return nullptr;
    BITMAP bm{};
    if (::GetObjectW(hbm, sizeof(bm), &bm) == 0) return nullptr;
    if (bm.bmBitsPixel != 32 || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 512 || bm.bmHeight > 512) {
        return nullptr;
    }

    HDC screen_dc = ::GetDC(nullptr);
    if (!screen_dc) return nullptr;
    HDC mem_dc = ::CreateCompatibleDC(screen_dc);
    if (!mem_dc) {
        ::ReleaseDC(nullptr, screen_dc);
        return nullptr;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = bm.bmWidth;
    bmi.bmiHeader.biHeight = -bm.bmHeight; // Top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> bgra(static_cast<std::size_t>(bm.bmWidth) * static_cast<std::size_t>(bm.bmHeight) * 4);
    const int rows = ::GetDIBits(mem_dc, hbm, 0, static_cast<UINT>(bm.bmHeight), bgra.data(), &bmi, DIB_RGB_COLORS);
    ::DeleteDC(mem_dc);
    ::ReleaseDC(nullptr, screen_dc);
    if (rows != bm.bmHeight) return nullptr;

    const std::size_t pixel_count = static_cast<std::size_t>(bm.bmWidth) * static_cast<std::size_t>(bm.bmHeight);
    bool has_alpha = false;
    for (std::size_t i = 0; i < pixel_count; ++i) {
        if (bgra[i * 4 + 3] != 0) {
            has_alpha = true;
            break;
        }
    }
    if (!has_alpha) return nullptr; // Legacy icon without alpha: use the mask path below.

    auto img = std::make_shared<RgbaImage>();
    img->width = static_cast<uint32_t>(bm.bmWidth);
    img->height = static_cast<uint32_t>(bm.bmHeight);
    img->pixels.resize(pixel_count * 4);
    for (std::size_t i = 0; i < pixel_count; ++i) {
        img->pixels[i * 4 + 0] = bgra[i * 4 + 2];
        img->pixels[i * 4 + 1] = bgra[i * 4 + 1];
        img->pixels[i * 4 + 2] = bgra[i * 4 + 0];
        img->pixels[i * 4 + 3] = bgra[i * 4 + 3];
    }
    box_scale_straight_rgba(*img, target_dim);
    return img;
}

RgbaImagePtr hicon_to_rgba(HICON hicon, int target_dim = 0) {
    if (!hicon) {
        return nullptr;
    }

    ICONINFO icon_info{};
    if (!::GetIconInfo(hicon, &icon_info)) {
        return nullptr;
    }

    if (icon_info.hbmColor) {
        if (auto img = icon_bitmap_to_rgba(icon_info.hbmColor, target_dim)) {
            ::DeleteObject(icon_info.hbmColor);
            if (icon_info.hbmMask) ::DeleteObject(icon_info.hbmMask);
            return img;
        }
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

RgbaImagePtr extract_file_icon_rgba_sized(const std::wstring& wpath, int pixel_size) {
    if (wpath.empty()) {
        return nullptr;
    }
    const int target_dim = std::clamp(pixel_size, 16, 256);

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
    UINT icon_id = 0;
    UINT extracted = ::PrivateExtractIconsW(
        wpath.c_str(), 0, target_dim, target_dim, &hicon, &icon_id, 1, LR_DEFAULTCOLOR);
    if (extracted == 0 || extracted == UINT_MAX || !hicon) {
        hicon = nullptr;
        extracted = (target_dim > 20)
                        ? ::ExtractIconExW(wpath.c_str(), 0, &hicon, nullptr, 1)
                        : ::ExtractIconExW(wpath.c_str(), 0, nullptr, &hicon, 1);
    }
    if (extracted > 0 && hicon) {
        auto img = hicon_to_rgba(hicon, target_dim);
        ::DestroyIcon(hicon);
        if (img) {
            return img;
        }
    }
    return nullptr;
}

RgbaImagePtr extract_file_icon_rgba(const std::wstring& wpath, bool large_icon) {
    const int target_dim = large_icon
        ? std::max(32, ::GetSystemMetrics(SM_CXICON))
        : std::max(16, ::GetSystemMetrics(SM_CXSMICON));
    return extract_file_icon_rgba_sized(wpath, target_dim);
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

std::wstring resolve_package_logo_path(const std::string& package_full_name, const std::string& aumid = {}) {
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
    auto extract_attr_in = [&](std::size_t start, std::size_t end, const char* attr_low) -> std::string {
        const std::size_t p = low.find(attr_low, start);
        if (p == std::string::npos || p >= end) return {};
        const std::size_t q1 = xml.find('"', p + std::strlen(attr_low));
        if (q1 == std::string::npos || q1 >= end) return {};
        const std::size_t q2 = xml.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 > end || q2 <= q1 + 1) return {};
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

    std::vector<std::string> candidates;
    candidates.reserve(5);

    // If AUMID is provided (e.g. "MicrosoftWindows.Client.CBS_cw5n1h2txyewy!CortanaUI"),
    // locate the matching <Application Id="..."> block first so multi-app packages
    // (Client.CBS: SearchHost / CrossDeviceResume / TextInputHost) get their exact app icon.
    if (!aumid.empty()) {
        const std::size_t bang = aumid.rfind('!');
        if (bang != std::string::npos && bang + 1 < aumid.size()) {
            const std::string app_id_low = win::to_lower_ascii(aumid.substr(bang + 1));
            std::size_t pos = 0;
            while ((pos = low.find("<application ", pos)) != std::string::npos) {
                std::size_t end_tag = low.find("</application>", pos);
                if (end_tag == std::string::npos) {
                    end_tag = low.find("/>", pos);
                }
                if (end_tag == std::string::npos) {
                    break;
                }
                const std::size_t gt = low.find('>', pos);
                const std::size_t hdr_end = (gt != std::string::npos && gt < end_tag) ? gt : end_tag;
                const std::string id_val = win::to_lower_ascii(extract_attr_in(pos, hdr_end, "id="));
                if (id_val == app_id_low) {
                    std::string s44 = extract_attr_in(pos, end_tag, "square44x44logo=");
                    std::string s150 = extract_attr_in(pos, end_tag, "square150x150logo=");
                    if (!s44.empty()) candidates.push_back(std::move(s44));
                    if (!s150.empty()) candidates.push_back(std::move(s150));
                    break;
                }
                pos = end_tag + 2;
            }
        }
    }

    candidates.push_back(extract_attr_in(0, xml.size(), "square44x44logo="));
    candidates.push_back(extract_attr_in(0, xml.size(), "square150x150logo="));
    candidates.push_back(extract_tag("<logo>", "</logo>"));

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
    RgbaImagePtr uac_shield_small;
    RgbaImagePtr uac_shield_large;

    // Background icon extraction queue (guarded by async_mutex, independent of the cache mutex)
    std::mutex async_mutex;
    std::condition_variable async_cv;
    std::deque<std::pair<std::string, bool>> async_queue;   // (original path, large_icon)
    std::unordered_set<std::string> async_pending;          // cache keys queued or in flight
    std::function<void()> async_ready_cb;
    std::thread async_worker;
    bool async_stop = false;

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

    RgbaImagePtr get_uac_shield_locked(bool large_icon) {
        auto& slot = large_icon ? uac_shield_large : uac_shield_small;
        if (!slot) {
            const int dim = large_icon
                ? std::max(32, ::GetSystemMetrics(SM_CXICON))
                : std::max(16, ::GetSystemMetrics(SM_CXSMICON));
            SHSTOCKICONINFO sii{};
            sii.cbSize = sizeof(sii);
            const UINT flags = SHGSI_ICON | (large_icon ? SHGSI_LARGEICON : SHGSI_SMALLICON);
            if (SUCCEEDED(::SHGetStockIconInfo(SIID_SHIELD, flags, &sii)) && sii.hIcon) {
                slot = hicon_to_rgba(sii.hIcon, dim);
                ::DestroyIcon(sii.hIcon);
            }
            if (!slot) {
                slot = load_system_dll_icon(L"imageres.dll", 78, dim);
            }
            if (!slot) {
                HICON h = static_cast<HICON>(::LoadImageW(
                    nullptr, IDI_SHIELD, IMAGE_ICON, dim, dim, LR_SHARED));
                if (h) {
                    slot = hicon_to_rgba(h, dim);
                }
            }
        }
        return slot;
    }
};

IconCache::IconCache() : impl_(std::make_unique<Impl>()) {}

IconCache::~IconCache() {
    {
        std::lock_guard<std::mutex> lock(impl_->async_mutex);
        impl_->async_stop = true;
        impl_->async_ready_cb = nullptr;
    }
    impl_->async_cv.notify_all();
    if (impl_->async_worker.joinable()) {
        impl_->async_worker.join();
    }
}

void IconCache::set_async_ready_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(impl_->async_mutex);
    impl_->async_ready_cb = std::move(cb);
}

RgbaImagePtr IconCache::try_get_icon_for_path(const std::string& file_path, bool large_icon) {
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

    std::lock_guard<std::mutex> lock(impl_->async_mutex);
    if (impl_->async_stop || !impl_->async_pending.insert(std::move(key)).second) {
        return nullptr; // already queued / in flight
    }
    impl_->async_queue.emplace_back(file_path, large_icon);

    if (!impl_->async_worker.joinable()) {
        impl_->async_worker = std::thread([this]() {
            ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            using clock = std::chrono::steady_clock;
            auto last_notify = clock::now();
            bool dirty = false;
            for (;;) {
                std::pair<std::string, bool> job;
                std::function<void()> cb;
                {
                    std::unique_lock<std::mutex> lk(impl_->async_mutex);
                    impl_->async_cv.wait(lk, [this]() {
                        return impl_->async_stop || !impl_->async_queue.empty();
                    });
                    if (impl_->async_stop) {
                        return;
                    }
                    job = std::move(impl_->async_queue.front());
                    impl_->async_queue.pop_front();
                }

                get_icon_for_path(job.first, job.second); // extracts + inserts into cache
                dirty = true;

                bool drained = false;
                {
                    std::lock_guard<std::mutex> lk(impl_->async_mutex);
                    impl_->async_pending.erase((job.second ? "L:" : "S:") + win::to_lower_ascii(job.first));
                    drained = impl_->async_queue.empty();
                    const auto now = clock::now();
                    if (dirty && (drained || now - last_notify >= std::chrono::milliseconds(250))) {
                        cb = impl_->async_ready_cb;
                        last_notify = now;
                        dirty = false;
                    }
                }
                if (cb) {
                    cb();
                }
            }
        });
    }
    impl_->async_cv.notify_one();
    return nullptr;
}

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

RgbaImagePtr IconCache::get_icon_for_path_sized(const std::string& file_path, int pixel_size) {
    const int dim = std::clamp(pixel_size, 16, 256);
    if (file_path.empty()) {
        return default_app_icon(dim > 20);
    }

    std::string key = "Z" + std::to_string(dim) + ":" + win::to_lower_ascii(file_path);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    RgbaImagePtr img = extract_file_icon_rgba_sized(win::utf8_to_wide(file_path), dim);

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!img) {
        img = impl_->get_default_locked(dim > 20);
    }
    impl_->cache.emplace(std::move(key), img);
    return img;
}

RgbaImagePtr IconCache::get_icon_for_window(uint64_t hwnd_value, const std::string& fallback_path) {
    if (hwnd_value != 0) {
        const std::string key = "W:" + std::to_string(hwnd_value);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (auto it = impl_->cache.find(key); it != impl_->cache.end()) {
                return it->second;
            }
        }
        HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_value));
        const int sm_dim = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
        RgbaImagePtr img;
        if (hwnd && ::IsWindow(hwnd)) {
            DWORD_PTR icon_res = 0;
            if (::SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 15, &icon_res) && icon_res) {
                img = hicon_to_rgba(reinterpret_cast<HICON>(icon_res), sm_dim);
            }
            if (!img && ::SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 15, &icon_res) && icon_res) {
                img = hicon_to_rgba(reinterpret_cast<HICON>(icon_res), sm_dim);
            }
            if (!img) {
                ULONG_PTR cls_icon = ::GetClassLongPtrW(hwnd, GCLP_HICONSM);
                if (cls_icon) {
                    img = hicon_to_rgba(reinterpret_cast<HICON>(cls_icon), sm_dim);
                }
            }
        }
        if (!img) {
            img = get_icon_for_path(fallback_path, false);
        }
        if (img) {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->cache.emplace(key, img);
        }
        return img;
    }
    return get_icon_for_path(fallback_path, false);
}

RgbaImagePtr hbitmap_to_rgba(HBITMAP hbm) {
    if (!hbm) {
        return nullptr;
    }
    BITMAP bm{};
    if (::GetObjectW(hbm, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 256 || bm.bmHeight > 256) {
        return nullptr;
    }
    const int width = bm.bmWidth;
    const int height = bm.bmHeight;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    auto img = std::make_shared<RgbaImage>();
    img->width = static_cast<uint32_t>(width);
    img->height = static_cast<uint32_t>(height);
    img->pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);

    HDC screen_dc = ::GetDC(nullptr);
    const int lines = ::GetDIBits(screen_dc, hbm, 0, static_cast<UINT>(height), img->pixels.data(), &bmi, DIB_RGB_COLORS);
    ::ReleaseDC(nullptr, screen_dc);
    if (lines == 0) {
        return nullptr;
    }

    bool any_alpha = false;
    for (std::size_t i = 0; i < img->pixels.size(); i += 4) {
        std::swap(img->pixels[i + 0], img->pixels[i + 2]); // BGRA -> RGBA
        if (img->pixels[i + 3] != 0) {
            any_alpha = true;
        }
    }
    if (!any_alpha) {
        for (std::size_t i = 0; i < img->pixels.size(); i += 4) {
            if (img->pixels[i + 0] != 0 || img->pixels[i + 1] != 0 || img->pixels[i + 2] != 0) {
                img->pixels[i + 3] = 255;
            }
        }
    }
    return img;
}

RgbaImagePtr load_appsfolder_icon(const std::string& aumid, int dim) {
    if (aumid.empty() || dim <= 0) {
        return nullptr;
    }
    const std::wstring waumid = win::utf8_to_wide(aumid);
    if (waumid.empty()) {
        return nullptr;
    }
    const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(co_hr);

    RgbaImagePtr out;
    IShellItemImageFactory* factory = nullptr;
    if (SUCCEEDED(::SHCreateItemInKnownFolder(
            FOLDERID_AppsFolder, 0, waumid.c_str(), IID_PPV_ARGS(&factory))) && factory) {
        SIZE sz{dim, dim};
        HBITMAP hbm = nullptr;
        if (SUCCEEDED(factory->GetImage(sz, SIIGBF_ICONONLY, &hbm)) && hbm) {
            out = hbitmap_to_rgba(hbm);
            ::DeleteObject(hbm);
        }
        factory->Release();
    }

    if (need_uninit) {
        ::CoUninitialize();
    }
    return out;
}

bool package_has_mrt_resources_pri(const std::string& package_full_name) {
    if (package_full_name.empty()) {
        return false;
    }
    using GetPkgPathFn = LONG(WINAPI*)(PCWSTR, UINT32*, PWSTR);
    static GetPkgPathFn s_fn = []() -> GetPkgPathFn {
        HMODULE hm = ::GetModuleHandleW(L"kernelbase.dll");
        if (!hm) hm = ::GetModuleHandleW(L"kernel32.dll");
        return hm ? reinterpret_cast<GetPkgPathFn>(::GetProcAddress(hm, "GetPackagePathByFullName")) : nullptr;
    }();
    if (!s_fn) {
        return true;
    }
    const std::wstring wpkg = win::utf8_to_wide(package_full_name);
    UINT32 len = 0;
    if (s_fn(wpkg.c_str(), &len, nullptr) != ERROR_INSUFFICIENT_BUFFER || len <= 1 || len >= 4096) {
        return false;
    }
    std::wstring dir(len, L'\0');
    if (s_fn(wpkg.c_str(), &len, dir.data()) != ERROR_SUCCESS) {
        return false;
    }
    while (!dir.empty() && dir.back() == L'\0') {
        dir.pop_back();
    }
    const std::wstring pri = dir + L"\\resources.pri";
    const DWORD attrs = ::GetFileAttributesW(pri.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

RgbaImagePtr IconCache::get_icon_for_package(
    const std::string& package_full_name,
    const std::string& fallback_path,
    const std::string& aumid) {
    if (package_full_name.empty()) {
        return get_icon_for_path(fallback_path, false);
    }
    std::string key = "PKG:" + win::to_lower_ascii(package_full_name) + "|" + win::to_lower_ascii(aumid);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    const int sm_dim = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
    RgbaImagePtr img;
    // Exact Win11 Taskmgr TmGetLocalizedLogoPath (0x140031BF0) behavior:
    // Taskmgr initializes MRT ResourceManager (resources.pri) to resolve PKEY_Tile_SmallLogoPath.
    // Packages without resources.pri (e.g. sparse shell-extension packages QQExtension / HRContextMenu)
    // fail MRT resolution and fall back to the host .exe icon.
    if (package_has_mrt_resources_pri(package_full_name)) {
        img = load_appsfolder_icon(aumid, sm_dim);
        if (!img) {
            const std::wstring logo_path = resolve_package_logo_path(package_full_name, aumid);
            if (!logo_path.empty()) {
                img = decode_image_wic(logo_path, sm_dim);
            }
        }
    }
    if (!img) {
        img = get_icon_for_path(fallback_path, false);
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.emplace(std::move(key), img);
    return img;
}

RgbaImagePtr IconCache::get_icon_for_work_unit(
    uint32_t work_unit_kind,
    const std::string& fallback_path,
    bool is_dark) {
    // Exact mapping from EdgeChromiumWorkUnitSubMonitor::AssignIconResourceId @ 0x1400F22B0
    // and WebView2WorkUnitSubMonitor::AssignIconResourceId @ 0x14002FEEC.
    // Light theme icons: 0x781E..0x7827; Dark theme icons: 0x7828..0x7831 (+0x0A).
    UINT res_id = 0;
    switch (work_unit_kind) {
        case 1:   res_id = 0x781E; break; // Browser / Manager
        case 2:   res_id = 0x7826; break; // Tab / Page
        case 3:   res_id = 0x7822; break; // Addon / Omnibox / Copilot
        case 4:   res_id = 0x7820; break; // Extension
        case 5:   res_id = 0x7823; break; // Prerender / Spare Renderer
        case 6:   res_id = 0x7824; break; // Plugin
        case 7:   res_id = 0x7825; break; // Subframe
        case 8:   res_id = 0x7826; break; // Worker
        case 9:   res_id = 0x7821; break; // GPU Process
        case 10:  res_id = 0x7826; break; // Service Worker
        case 11:  res_id = 0x7827; break; // Utility
        case 100: res_id = 0x781F; break; // Crashpad (sub_1400C9870+17B)
        default: break;
    }
    if (res_id == 0) {
        return get_icon_for_path(fallback_path, false);
    }
    if (is_dark) {
        res_id += 0x0A;
    }

    const std::string key = "WU:" + std::to_string(res_id);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    const int sm_dim = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
    RgbaImagePtr img = load_system_dll_icon(L"Taskmgr.exe", res_id, sm_dim);
    if (!img) {
        return get_icon_for_path(fallback_path, false);
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.emplace(key, img);
    return img;
}

RgbaImagePtr IconCache::get_user_picture(const std::string& file_path, int pixel_size) {
    const int dim = std::clamp(pixel_size, 16, 256);
    const std::string key = "P:" + std::to_string(dim) + ":" +
                            win::to_lower_ascii(file_path.empty() ? "__default_user__" : file_path);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->cache.find(key);
        if (it != impl_->cache.end()) {
            return it->second;
        }
    }

    RgbaImagePtr img;
    if (!file_path.empty()) {
        img = decode_image_wic(win::utf8_to_wide(file_path), dim);
    }
    if (!img) {
        // Windows default account tile (the silhouette the shell shows when no picture is set).
        wchar_t program_data[MAX_PATH]{};
        if (::GetEnvironmentVariableW(L"ProgramData", program_data, MAX_PATH) > 0) {
            std::wstring base(program_data);
            if (!base.empty() && base.back() != L'\\') base.push_back(L'\\');
            base += L"Microsoft\\User Account Pictures\\";
            for (const wchar_t* name : {L"user-192.png", L"user-32.png", L"user.png"}) {
                if (auto def = decode_image_wic(base + name, dim)) {
                    img = def;
                    break;
                }
            }
        }
    }
    if (!img) return nullptr;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.emplace(key, img);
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

RgbaImagePtr IconCache::uac_shield_icon(bool large_icon) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->get_uac_shield_locked(large_icon);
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
