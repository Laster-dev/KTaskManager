#include "ktm/performance_collector.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winternl.h>
#include <Psapi.h>
#include <TlHelp32.h>
#include <d3dkmthk.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <d3d11.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <powerbase.h>
#include <SetupAPI.h>
#include <devguid.h>
#include <batclass.h>
#include <winioctl.h>
#include <emi.h>
#include <wlanapi.h>
#include <bluetoothapis.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace ktm {

namespace {

void query_cpu_p_e_cores(CpuPerformance& cpu) {
    ULONG len = 0;
    ::GetSystemCpuSetInformation(nullptr, 0, &len, ::GetCurrentProcess(), 0);
    if (len == 0) return;
    std::vector<uint8_t> buf(len);
    if (!::GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()),
                                      len, &len, ::GetCurrentProcess(), 0)) {
        return;
    }
    std::map<BYTE, std::unordered_set<uint32_t>> class_to_cores;
    uint32_t max_logical_idx = 0;
    std::vector<std::pair<uint32_t, BYTE>> logical_classes;
    // Compute per-group global logical processor base offsets for >64 CPU systems
    std::vector<uint32_t> group_base;
    const WORD grp_cnt = ::GetActiveProcessorGroupCount();
    group_base.reserve(grp_cnt);
    uint32_t running_base = 0;
    for (WORD g = 0; g < grp_cnt; ++g) {
        group_base.push_back(running_base);
        running_base += ::GetActiveProcessorCount(g);
    }
    ULONG offset = 0;
    while (offset < len) {
        const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buf.data() + offset);
        if (info->Size == 0) break;
        if (info->Type == CpuSetInformation) {
            const uint32_t grp = info->CpuSet.Group;
            const uint32_t core_key = (grp << 8) | static_cast<uint32_t>(info->CpuSet.CoreIndex);
            class_to_cores[info->CpuSet.EfficiencyClass].insert(core_key);
            const uint32_t base = (grp < group_base.size()) ? group_base[grp] : (grp * 64u);
            const uint32_t lp = base + info->CpuSet.LogicalProcessorIndex;
            if (lp < 1024) {
                logical_classes.emplace_back(lp, info->CpuSet.EfficiencyClass);
                if (lp > max_logical_idx) max_logical_idx = lp;
            }
        }
        offset += info->Size;
    }
    if (class_to_cores.size() >= 2) {
        // Higher EfficiencyClass = Performance cores (P-Core), lower = Efficiency cores (E-Core)
        auto it_low = class_to_cores.begin();
        auto it_high = std::prev(class_to_cores.end());
        cpu.e_cores = static_cast<uint32_t>(it_low->second.size());
        cpu.p_cores = static_cast<uint32_t>(it_high->second.size());
        const BYTE p_class = it_high->first;
        cpu.logical_is_p_core.assign(static_cast<size_t>(max_logical_idx) + 1, 0);
        for (const auto& [lp, eff_class] : logical_classes) {
            if (eff_class == p_class) {
                cpu.logical_is_p_core[lp] = 1;
            }
        }
    }
}

double query_disk_temperature_c(uint32_t disk_index) {
    wchar_t path[64]{};
    std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", disk_index);
    HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1.0;

    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceTemperatureProperty;
    q.QueryType = PropertyStandardQuery;

    uint8_t out_buf[512]{};
    DWORD bytes = 0;
    double temp = -1.0;
    if (::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                          out_buf, sizeof(out_buf), &bytes, nullptr) &&
        bytes >= sizeof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR)) {
        const auto* td = reinterpret_cast<const STORAGE_TEMPERATURE_DATA_DESCRIPTOR*>(out_buf);
        if (td->InfoCount > 0 && td->TemperatureInfo[0].Temperature > -50 && td->TemperatureInfo[0].Temperature < 150) {
            temp = static_cast<double>(td->TemperatureInfo[0].Temperature);
        }
    }
    ::CloseHandle(h);
    return temp;
}

std::unordered_map<uint64_t, std::string> query_gpu_directx_versions(const std::vector<LUID>& luids) {
    std::unordered_map<uint64_t, std::string> out;
    if (luids.empty()) return out;

    HMODULE h_dxgi = ::LoadLibraryW(L"dxgi.dll");
    if (!h_dxgi) return out;
    using CreateDXGIFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
    auto pCreateDXGIFactory1 = reinterpret_cast<CreateDXGIFactory1Fn>(
        ::GetProcAddress(h_dxgi, "CreateDXGIFactory1"));
    if (!pCreateDXGIFactory1) {
        ::FreeLibrary(h_dxgi);
        return out;
    }

    IDXGIFactory1* factory = nullptr;
    if (FAILED(pCreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        ::FreeLibrary(h_dxgi);
        return out;
    }

    HMODULE h_d3d12 = ::LoadLibraryW(L"d3d12.dll");
    using D3D12CreateDeviceFn = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    auto pD3D12CreateDevice = h_d3d12
        ? reinterpret_cast<D3D12CreateDeviceFn>(::GetProcAddress(h_d3d12, "D3D12CreateDevice"))
        : nullptr;

    HMODULE h_d3d11 = ::LoadLibraryW(L"d3d11.dll");
    using D3D11CreateDeviceFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
        const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    auto pD3D11CreateDevice = h_d3d11
        ? reinterpret_cast<D3D11CreateDeviceFn>(::GetProcAddress(h_d3d11, "D3D11CreateDevice"))
        : nullptr;

    auto fmt_fl = [](D3D_FEATURE_LEVEL fl) -> const char* {
        switch (fl) {
            case static_cast<D3D_FEATURE_LEVEL>(0xc200): return "12.2"; // D3D_FEATURE_LEVEL_12_2
            case D3D_FEATURE_LEVEL_12_1: return "12.1";
            case D3D_FEATURE_LEVEL_12_0: return "12.0";
            case D3D_FEATURE_LEVEL_11_1: return "11.1";
            case D3D_FEATURE_LEVEL_11_0: return "11.0";
            case D3D_FEATURE_LEVEL_10_1: return "10.1";
            case D3D_FEATURE_LEVEL_10_0: return "10.0";
            case D3D_FEATURE_LEVEL_9_3:  return "9.3";
            case D3D_FEATURE_LEVEL_9_2:  return "9.2";
            case D3D_FEATURE_LEVEL_9_1:  return "9.1";
            default: return nullptr;
        }
    };

    std::unordered_set<uint64_t> wanted;
    for (const auto& l : luids) {
        wanted.insert((static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) |
                      static_cast<uint64_t>(l.LowPart));
    }

    IDXGIAdapter1* adapter = nullptr;
    for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                                 static_cast<uint64_t>(desc.AdapterLuid.LowPart);
            if (wanted.count(key) > 0) {
                std::string ver;
                if (pD3D12CreateDevice) {
                    ID3D12Device* dev12 = nullptr;
                    if (SUCCEEDED(pD3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0,
                                                     __uuidof(ID3D12Device), reinterpret_cast<void**>(&dev12))) && dev12) {
                        static constexpr D3D_FEATURE_LEVEL kLevels[] = {
                            static_cast<D3D_FEATURE_LEVEL>(0xc200), // 12_2
                            D3D_FEATURE_LEVEL_12_1,
                            D3D_FEATURE_LEVEL_12_0,
                            D3D_FEATURE_LEVEL_11_1,
                            D3D_FEATURE_LEVEL_11_0
                        };
                        D3D12_FEATURE_DATA_FEATURE_LEVELS fl_data{};
                        fl_data.NumFeatureLevels = static_cast<UINT>(std::size(kLevels));
                        fl_data.pFeatureLevelsRequested = kLevels;
                        if (SUCCEEDED(dev12->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS,
                                                                 &fl_data, sizeof(fl_data)))) {
                            if (const char* fl_str = fmt_fl(fl_data.MaxSupportedFeatureLevel)) {
                                ver = std::string("12 (FL ") + fl_str + ")";
                            }
                        }
                        if (ver.empty()) ver = "12 (FL 12.0)";
                        dev12->Release();
                    }
                }
                if (ver.empty() && pD3D11CreateDevice) {
                    static constexpr D3D_FEATURE_LEVEL kLevels11[] = {
                        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
                    };
                    ID3D11Device* dev11 = nullptr;
                    D3D_FEATURE_LEVEL out_fl = D3D_FEATURE_LEVEL_11_0;
                    if (SUCCEEDED(pD3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                                     kLevels11, static_cast<UINT>(std::size(kLevels11)),
                                                     D3D11_SDK_VERSION, &dev11, &out_fl, nullptr)) && dev11) {
                        if (const char* fl_str = fmt_fl(out_fl)) {
                            ver = std::string("11 (FL ") + fl_str + ")";
                        }
                        dev11->Release();
                    }
                }
                if (!ver.empty()) {
                    out[key] = std::move(ver);
                }
            }
        }
        adapter->Release();
        adapter = nullptr;
    }

    factory->Release();
    if (h_d3d11) ::FreeLibrary(h_d3d11);
    if (h_d3d12) ::FreeLibrary(h_d3d12);
    ::FreeLibrary(h_dxgi);
    return out;
}

struct GpuRegistryInfo {
    std::string driver_date;
    std::string driver_version;
};

std::unordered_map<std::string, GpuRegistryInfo> query_gpu_driver_info() {
    std::unordered_map<std::string, GpuRegistryInfo> out;
    win::UniqueRegKey root;
    const wchar_t* kCls = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kCls, 0, KEY_READ, root.put()) != ERROR_SUCCESS) {
        return out;
    }
    for (DWORD i = 0; i < 32; ++i) {
        wchar_t sub[16]{};
        std::swprintf(sub, 16, L"%04u", i);
        win::UniqueRegKey k;
        if (::RegOpenKeyExW(root.get(), sub, 0, KEY_READ, k.put()) != ERROR_SUCCESS) continue;
        std::wstring desc;
        if (!win::query_reg_wstring(k.get(), L"DriverDesc", desc)) {
            continue;
        }
        GpuRegistryInfo info;
        std::wstring dt;
        if (win::query_reg_wstring(k.get(), L"DriverDate", dt)) {
            std::string ds = win::wide_to_utf8(dt);
            int mm = 0, dd = 0, yyyy = 0;
            if (std::sscanf(ds.c_str(), "%d-%d-%d", &mm, &dd, &yyyy) == 3 && yyyy > 1990) {
                char iso[32]{};
                std::snprintf(iso, sizeof(iso), "%04d-%02d-%02d", yyyy, mm, dd);
                ds = iso;
            }
            info.driver_date = std::move(ds);
        }
        std::wstring dv;
        if (win::query_reg_wstring(k.get(), L"DriverVersion", dv)) {
            info.driver_version = win::wide_to_utf8(dv);
        }
        out[win::to_lower_ascii(win::wide_to_utf8(desc))] = std::move(info);
    }
    return out;
}

std::unordered_map<std::string, std::string> query_gpu_physical_locations() {
    std::unordered_map<std::string, std::string> out;
    HDEVINFO hdev = ::SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (hdev == INVALID_HANDLE_VALUE) return out;

    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; ::SetupDiEnumDeviceInfo(hdev, i, &dev); ++i) {
        wchar_t desc[256]{};
        if (!::SetupDiGetDeviceRegistryPropertyW(hdev, &dev, SPDRP_DEVICEDESC, nullptr,
                                                 reinterpret_cast<PBYTE>(desc), sizeof(desc), nullptr)) {
            continue;
        }
        DWORD bus = 0, addr = 0;
        const bool ok_bus = ::SetupDiGetDeviceRegistryPropertyW(
            hdev, &dev, SPDRP_BUSNUMBER, nullptr, reinterpret_cast<PBYTE>(&bus), sizeof(bus), nullptr) != FALSE;
        const bool ok_addr = ::SetupDiGetDeviceRegistryPropertyW(
            hdev, &dev, SPDRP_ADDRESS, nullptr, reinterpret_cast<PBYTE>(&addr), sizeof(addr), nullptr) != FALSE;
        if (ok_bus && ok_addr) {
            const DWORD device = (addr >> 16) & 0xFFFFu;
            const DWORD func = addr & 0xFFFFu;
            char loc[96]{};
            std::snprintf(loc, sizeof(loc), KTMT("PCI bus %lu, device %lu, function %lu"),
                          static_cast<unsigned long>(bus),
                          static_cast<unsigned long>(device),
                          static_cast<unsigned long>(func));
            out[win::to_lower_ascii(win::wide_to_utf8(desc))] = loc;
        }
    }
    ::SetupDiDestroyDeviceInfoList(hdev);
    return out;
}

std::wstring discover_battery_device_path() {
    HDEVINFO hdev = ::SetupDiGetClassDevsW(&GUID_DEVCLASS_BATTERY, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return {};

    std::wstring result;
    SP_DEVICE_INTERFACE_DATA did{};
    did.cbSize = sizeof(did);
    if (::SetupDiEnumDeviceInterfaces(hdev, nullptr, &GUID_DEVCLASS_BATTERY, 0, &did)) {
        DWORD req = 0;
        ::SetupDiGetDeviceInterfaceDetailW(hdev, &did, nullptr, 0, &req, nullptr);
        if (req > 0) {
            std::vector<uint8_t> dbuf(req);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(dbuf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (::SetupDiGetDeviceInterfaceDetailW(hdev, &did, detail, req, &req, nullptr)) {
                result = detail->DevicePath;
            }
        }
    }
    ::SetupDiDestroyDeviceInfoList(hdev);
    return result;
}

void sample_battery_state(BatteryPerformance& bat, const std::wstring& cached_dev_path, bool query_ec_details) {
    SYSTEM_POWER_STATUS sps{};
    if (!::GetSystemPowerStatus(&sps) || (sps.BatteryFlag & 128) != 0 || sps.BatteryLifePercent == 255) {
        bat.present = false;
        return;
    }
    bat.present = true;
    bat.ac_online = (sps.ACLineStatus == 1);
    bat.is_charging = (sps.BatteryFlag & 8) != 0;
    bat.charge_percent = std::min<uint32_t>(100, sps.BatteryLifePercent);
    bat.estimated_remaining_sec = (sps.BatteryLifeTime != 0xFFFFFFFFu) ? sps.BatteryLifeTime : 0;
    bat.charge_history.push(static_cast<float>(bat.charge_percent));

    if (!query_ec_details || cached_dev_path.empty()) return;

    HANDLE hb = ::CreateFileW(cached_dev_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hb == INVALID_HANDLE_VALUE) return;

    ULONG tag = 0;
    ULONG wait = 0;
    DWORD br = 0;
    if (::DeviceIoControl(hb, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &br, nullptr) && tag != 0) {
        if (bat.design_capacity_mwh == 0) {
            BATTERY_QUERY_INFORMATION bqi{};
            bqi.BatteryTag = tag;
            bqi.InformationLevel = BatteryInformation;
            BATTERY_INFORMATION bi{};
            if (::DeviceIoControl(hb, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), &bi, sizeof(bi), &br, nullptr)) {
                bat.design_capacity_mwh = bi.DesignedCapacity;
                bat.full_charged_capacity_mwh = bi.FullChargedCapacity;
                bat.cycle_count = bi.CycleCount;
                if (bi.DesignedCapacity > 0 && bi.FullChargedCapacity > 0) {
                    bat.health_percent = std::min(100.0, static_cast<double>(bi.FullChargedCapacity) * 100.0 /
                                                             static_cast<double>(bi.DesignedCapacity));
                }
            }
        }

        BATTERY_WAIT_STATUS bws{};
        bws.BatteryTag = tag;
        BATTERY_STATUS bs{};
        if (::DeviceIoControl(hb, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws), &bs, sizeof(bs), &br, nullptr)) {
            if (bs.Capacity != BATTERY_UNKNOWN_CAPACITY) {
                bat.remaining_capacity_mwh = bs.Capacity;
            }
            if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE) {
                bat.voltage_v = static_cast<double>(bs.Voltage) / 1000.0;
            }
            if (bs.Rate != BATTERY_UNKNOWN_RATE) {
                bat.power_watts = static_cast<double>(bs.Rate) / 1000.0;
            }
        }
    }
    ::CloseHandle(hb);
}

// Dynamic WDDM D3DKMT API loader from gdi32.dll (zero DXGI, zero PDH, zero NVML!)
struct D3dkmtApi {
    using EnumAdapters2Fn = NTSTATUS(APIENTRY*)(D3DKMT_ENUMADAPTERS2*);
    using EnumAdapters3Fn = NTSTATUS(APIENTRY*)(D3DKMT_ENUMADAPTERS3*);
    using QueryStatsFn = NTSTATUS(APIENTRY*)(const D3DKMT_QUERYSTATISTICS*);
    using OpenLuidFn = NTSTATUS(APIENTRY*)(D3DKMT_OPENADAPTERFROMLUID*);
    using QueryInfoFn = NTSTATUS(APIENTRY*)(const D3DKMT_QUERYADAPTERINFO*);
    using CloseAdapterFn = NTSTATUS(APIENTRY*)(const D3DKMT_CLOSEADAPTER*);

    EnumAdapters2Fn enum_adapters2 = nullptr;
    EnumAdapters3Fn enum_adapters3 = nullptr;
    QueryStatsFn query_stats = nullptr;
    OpenLuidFn open_luid = nullptr;
    QueryInfoFn query_info = nullptr;
    CloseAdapterFn close_adapter = nullptr;

    void init() {
        HMODULE gdi = ::GetModuleHandleW(L"gdi32.dll");
        if (!gdi) gdi = ::LoadLibraryW(L"gdi32.dll");
        if (!gdi) return;
        enum_adapters2 = reinterpret_cast<EnumAdapters2Fn>(::GetProcAddress(gdi, "D3DKMTEnumAdapters2"));
        enum_adapters3 = reinterpret_cast<EnumAdapters3Fn>(::GetProcAddress(gdi, "D3DKMTEnumAdapters3"));
        query_stats = reinterpret_cast<QueryStatsFn>(::GetProcAddress(gdi, "D3DKMTQueryStatistics"));
        open_luid = reinterpret_cast<OpenLuidFn>(::GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
        query_info = reinterpret_cast<QueryInfoFn>(::GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
        close_adapter = reinterpret_cast<CloseAdapterFn>(::GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    }

    bool ready() const noexcept { return (enum_adapters3 != nullptr || enum_adapters2 != nullptr) && query_stats != nullptr && query_info != nullptr && close_adapter != nullptr; }
};

std::string map_dxgk_engine_name(DXGK_ENGINE_TYPE type, const wchar_t* friendly_name) {
    switch (type) {
        case DXGK_ENGINE_TYPE_3D: return "3D";
        case DXGK_ENGINE_TYPE_VIDEO_DECODE: return "Video Decode";
        case DXGK_ENGINE_TYPE_VIDEO_ENCODE: return "Video Encode";
        case DXGK_ENGINE_TYPE_VIDEO_PROCESSING: return "Video Processing";
        case DXGK_ENGINE_TYPE_SCENE_ASSEMBLY: return "Scene Assembly";
        case DXGK_ENGINE_TYPE_COPY: return "Copy";
        case DXGK_ENGINE_TYPE_OVERLAY: return "Overlay";
        case DXGK_ENGINE_TYPE_CRYPTO: return "Security";
        case DXGK_ENGINE_TYPE_VIDEO_CODEC: return "Video Codec";
        default: {
            if (friendly_name && friendly_name[0] != L'\0') {
                return win::wide_to_utf8(friendly_name);
            }
            return "Other";
        }
    }
}

struct DiskVolumeInfo {
    std::string letters;
    bool has_removable = false;
};

std::map<uint32_t, DiskVolumeInfo> map_drive_letters_by_disk() {
    std::map<uint32_t, DiskVolumeInfo> out;
    wchar_t drives[512]{};
    DWORD len = ::GetLogicalDriveStringsW(511, drives);
    for (DWORD i = 0; i < len; ) {
        const wchar_t* drv = drives + i;
        std::size_t slen = ::wcslen(drv);
        const UINT dt = (slen >= 2) ? ::GetDriveTypeW(drv) : DRIVE_UNKNOWN;
        if (dt == DRIVE_FIXED || dt == DRIVE_REMOVABLE) {
            wchar_t vol[16]{};
            std::swprintf(vol, 16, L"\\\\.\\%c:", drv[0]);
            HANDLE h = ::CreateFileW(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                VOLUME_DISK_EXTENTS vde{};
                DWORD br = 0;
                if (::DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0,
                                      &vde, sizeof(vde), &br, nullptr) && vde.NumberOfDiskExtents > 0) {
                    uint32_t didx = vde.Extents[0].DiskNumber;
                    char letter_str[4] = {static_cast<char>(drv[0]), ':', '\0', '\0'};
                    auto& entry = out[didx];
                    if (!entry.letters.empty()) entry.letters += " ";
                    entry.letters += letter_str;
                    if (dt == DRIVE_REMOVABLE) entry.has_removable = true;
                }
                ::CloseHandle(h);
            }
        }
        i += static_cast<DWORD>(slen + 1);
    }
    return out;
}

std::unordered_map<uint32_t, std::string> query_disk_friendly_names() {
    std::unordered_map<uint32_t, std::string> out;
    static constexpr GUID kDiskInterfaceGuid = {
        0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}
    };
    HDEVINFO hdev = ::SetupDiGetClassDevsW(&kDiskInterfaceGuid, nullptr, nullptr,
                                           DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return out;

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);
    for (DWORD idx = 0; ::SetupDiEnumDeviceInterfaces(hdev, nullptr, &kDiskInterfaceGuid, idx, &if_data); ++idx) {
        DWORD req_size = 0;
        ::SetupDiGetDeviceInterfaceDetailW(hdev, &if_data, nullptr, 0, &req_size, nullptr);
        if (req_size == 0) continue;
        std::vector<uint8_t> detail_buf(req_size, 0);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA dev_info{};
        dev_info.cbSize = sizeof(dev_info);
        if (!::SetupDiGetDeviceInterfaceDetailW(hdev, &if_data, detail, req_size, nullptr, &dev_info)) {
            continue;
        }
        HANDLE h = ::CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        STORAGE_DEVICE_NUMBER sdn{};
        DWORD br = 0;
        const bool ok_num = ::DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
                                              &sdn, sizeof(sdn), &br, nullptr) != 0;
        ::CloseHandle(h);
        if (!ok_num || sdn.DeviceType != FILE_DEVICE_DISK) continue;

        wchar_t fname[256]{};
        if (::SetupDiGetDeviceRegistryPropertyW(hdev, &dev_info, SPDRP_FRIENDLYNAME, nullptr,
                                                reinterpret_cast<PBYTE>(fname), sizeof(fname), nullptr) ||
            ::SetupDiGetDeviceRegistryPropertyW(hdev, &dev_info, SPDRP_DEVICEDESC, nullptr,
                                                reinterpret_cast<PBYTE>(fname), sizeof(fname), nullptr)) {
            std::string s = win::wide_to_utf8(fname);
            while (!s.empty() && s.back() == ' ') s.pop_back();
            if (!s.empty()) {
                out[sdn.DeviceNumber] = std::move(s);
            }
        }
    }
    ::SetupDiDestroyDeviceInfoList(hdev);
    return out;
}

struct KtmProcessorPerfInfo {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
};

struct KtmProcessorPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

using NtQuerySystemInformationFn = LONG(NTAPI*)(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength);

NtQuerySystemInformationFn get_nt_query_sys_info() noexcept {
    static auto fn = reinterpret_cast<NtQuerySystemInformationFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    return fn;
}

std::string query_cpu_brand_string() {
#if defined(_M_ARM64) || defined(__aarch64__)
    char brand[256]{};
    DWORD brand_len = static_cast<DWORD>(sizeof(brand));
    if (::RegGetValueA(HKEY_LOCAL_MACHINE,
                       "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                       "ProcessorNameString",
                       RRF_RT_REG_SZ,
                       nullptr,
                       brand,
                       &brand_len) == ERROR_SUCCESS && brand[0] != '\0') {
        return std::string(brand);
    }
    const DWORD env_len = ::GetEnvironmentVariableA("PROCESSOR_IDENTIFIER", brand, sizeof(brand));
    if (env_len > 0 && env_len < sizeof(brand)) {
        return std::string(brand, env_len);
    }
    return "ARM64 CPU";
#else
    int regs[4]{};
    ::__cpuid(regs, 0x80000000);
    unsigned int max_ext = static_cast<unsigned int>(regs[0]);
    if (max_ext < 0x80000004) {
        return "Unknown CPU";
    }
    char brand[49]{};
    ::__cpuid(reinterpret_cast<int*>(brand + 0), 0x80000002);
    ::__cpuid(reinterpret_cast<int*>(brand + 16), 0x80000003);
    ::__cpuid(reinterpret_cast<int*>(brand + 32), 0x80000004);
    brand[48] = '\0';
    std::string s(brand);
    auto first = s.find_first_not_of(' ');
    if (first == std::string::npos) {
        return "Unknown CPU";
    }
    auto last = s.find_last_not_of(' ');
    return s.substr(first, last - first + 1);
#endif
}

void query_cpu_topology(CpuPerformance& cpu) {
    DWORD len = 0;
    ::GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    if (len == 0) {
        return;
    }
    std::vector<uint8_t> buf(len);
    if (!::GetLogicalProcessorInformationEx(
            RelationAll,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &len)) {
        return;
    }

    uint32_t sockets = 0;
    uint32_t cores = 0;
    uint32_t logical = 0;
    uint64_t l1 = 0, l2 = 0, l3 = 0;

    std::size_t offset = 0;
    while (offset < len) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + offset);
        if (info->Size == 0) {
            break;
        }
        switch (info->Relationship) {
            case RelationProcessorPackage:
                ++sockets;
                break;
            case RelationProcessorCore:
                ++cores;
                for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
                    KAFFINITY mask = info->Processor.GroupMask[g].Mask;
                    while (mask) {
                        logical += static_cast<uint32_t>(mask & 1);
                        mask >>= 1;
                    }
                }
                break;
            case RelationCache:
                if (info->Cache.Level == 1) l1 += info->Cache.CacheSize;
                else if (info->Cache.Level == 2) l2 += info->Cache.CacheSize;
                else if (info->Cache.Level == 3) l3 += info->Cache.CacheSize;
                break;
            default:
                break;
        }
        offset += info->Size;
    }

    if (sockets > 0) cpu.sockets = sockets;
    if (cores > 0) cpu.physical_cores = cores;
    if (logical > 0) cpu.logical_processors = logical;
    cpu.l1_cache_bytes = l1;
    cpu.l2_cache_bytes = l2;
    cpu.l3_cache_bytes = l3;
    cpu.virtualization_enabled = (::IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) != FALSE);
    cpu.vbs_enabled = []() -> bool {
        struct SystemIsolatedUserModeInfo {
            BOOLEAN SecureKernelRunning;
            BOOLEAN HvciEnabled;
            BOOLEAN HvciStrictMode;
            BOOLEAN DebugEnabled;
            BOOLEAN FirmwarePageProtection;
            BOOLEAN EncryptionKeyAvailable;
            BOOLEAN SpareFlags[2];
            ULONGLONG TrustletRunning;
        };
        if (HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll")) {
            using NtQuerySysInfoFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
            auto pNtQuery = reinterpret_cast<NtQuerySysInfoFn>(
                ::GetProcAddress(ntdll, "NtQuerySystemInformation"));
            if (pNtQuery) {
                SystemIsolatedUserModeInfo ium{};
                ULONG ret_len = 0;
                constexpr ULONG kSystemIsolatedUserModeInformation = 165;
                if (pNtQuery(kSystemIsolatedUserModeInformation, &ium, sizeof(ium), &ret_len) >= 0) {
                    return ium.SecureKernelRunning != FALSE;
                }
            }
        }
        win::UniqueRegKey dg;
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                            L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard",
                            0, KEY_READ, dg.put()) == ERROR_SUCCESS) {
            DWORD val = 0, sz = sizeof(val);
            if (::RegQueryValueExW(dg.get(), L"EnableVirtualizationBasedSecurity", nullptr, nullptr,
                                   reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
                return val != 0;
            }
        }
        return false;
    }();
}

void query_smbios_memory_info(MemoryPerformance& mem) {
    UINT size = ::GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (size < 8) {
        return;
    }
    std::vector<uint8_t> raw(size);
    if (::GetSystemFirmwareTable('RSMB', 0, raw.data(), size) != size) {
        return;
    }

    std::size_t pos = 8;
    uint32_t slots_total = 0;
    uint32_t slots_used = 0;
    uint32_t max_speed = 0;
    uint8_t form_factor_code = 0;
    uint8_t mem_type_code = 0;

    while (pos + 4 <= size) {
        uint8_t type = raw[pos];
        uint8_t length = raw[pos + 1];
        if (length < 4 || pos + length > size) break;
        if (type == 127) break;
        if (type == 17 && length >= 0x17) {
            ++slots_total;
            uint16_t mem_size = static_cast<uint16_t>(raw[pos + 0x0C] | (raw[pos + 0x0D] << 8));
            if (mem_size > 0 && mem_size != 0xFFFF) {
                ++slots_used;
                if (form_factor_code == 0) {
                    form_factor_code = raw[pos + 0x0E];
                }
                if (mem_type_code == 0 && raw[pos + 0x12] > 0x02) {
                    mem_type_code = raw[pos + 0x12];
                }
                uint16_t speed = static_cast<uint16_t>(raw[pos + 0x15] | (raw[pos + 0x16] << 8));
                if (speed > max_speed && speed < 65535) {
                    max_speed = speed;
                }
                if (length >= 0x22) {
                    uint16_t cfg_speed = static_cast<uint16_t>(raw[pos + 0x20] | (raw[pos + 0x21] << 8));
                    if (cfg_speed > 0 && cfg_speed < 65535) {
                        max_speed = cfg_speed;
                    }
                }
            }
        }
        pos += length;
        while (pos + 1 < size && !(raw[pos] == 0 && raw[pos + 1] == 0)) {
            ++pos;
        }
        pos += 2;
    }

    mem.slots_total = slots_total;
    mem.slots_used = slots_used;
    mem.speed_mts = max_speed;
    switch (form_factor_code) {
        case 0x09: mem.form_factor = "DIMM"; break;
        case 0x0D: mem.form_factor = "SODIMM"; break;
        case 0x0B: mem.form_factor = "RIMM"; break;
        default: mem.form_factor = "Unknown"; break;
    }
    switch (mem_type_code) {
        case 0x12: mem.memory_type = "DDR"; break;
        case 0x13: mem.memory_type = "DDR2"; break;
        case 0x14: mem.memory_type = "DDR2 FB-DIMM"; break;
        case 0x18: mem.memory_type = "DDR3"; break;
        case 0x1A: mem.memory_type = "DDR4"; break;
        case 0x1B: mem.memory_type = "LPDDR"; break;
        case 0x1C: mem.memory_type = "LPDDR2"; break;
        case 0x1D: mem.memory_type = "LPDDR3"; break;
        case 0x1E: mem.memory_type = "LPDDR4"; break;
        case 0x22: mem.memory_type = "DDR5"; break;
        case 0x23: mem.memory_type = "LPDDR5"; break;
        case 0x24: mem.memory_type = "LPDDR5X"; break;
        default:   mem.memory_type.clear(); break;
    }
}

std::unordered_set<char> query_pagefile_drives() {
    std::unordered_set<char> drives;
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",
            0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return drives;
    }
    std::vector<std::wstring> entries;
    if (win::query_reg_multi_sz(key.get(), L"ExistingPageFiles", entries)) {
        for (const auto& s : entries) {
            auto colon = s.find(L':');
            if (colon != std::wstring::npos && colon > 0) {
                wchar_t letter = s[colon - 1];
                if (letter >= L'a' && letter <= L'z') letter = static_cast<wchar_t>(letter - L'a' + L'A');
                if (letter >= L'A' && letter <= L'Z') {
                    drives.insert(static_cast<char>(letter));
                }
            }
        }
    }
    return drives;
}

void query_physical_disk_hardware(uint32_t disk_index, DiskPerformance& disk,
                                  const std::unordered_set<char>& pf_drives,
                                  bool has_removable_vol,
                                  const std::string& friendly_name) {
    if (!friendly_name.empty()) {
        disk.model = friendly_name;
    }
    for (std::size_t pos = 0; pos + 1 < disk.drive_letters.size(); ++pos) {
        if (disk.drive_letters[pos + 1] == ':') {
            char ch = disk.drive_letters[pos];
            if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
            if (pf_drives.count(ch) > 0) {
                disk.has_page_file = true;
                break;
            }
        }
    }

    auto trim_ascii = [](std::string s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        std::size_t first = 0;
        while (first < s.size() && (s[first] == ' ' || s[first] == '\t')) ++first;
        if (first > 0) s.erase(0, first);
        return s;
    };

    wchar_t dev_path[64]{};
    ::swprintf_s(dev_path, L"\\\\.\\PhysicalDrive%u", disk_index);
    HANDLE raw_h = ::CreateFileW(dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (raw_h == INVALID_HANDLE_VALUE) {
        if (has_removable_vol && disk.media_type == DiskMediaType::Unknown) {
            disk.media_type = DiskMediaType::Removable;
        }
        return;
    }
    win::UniqueHandle h(raw_h);

    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> buf(1024, 0);
    DWORD bytes = 0;
    if (::DeviceIoControl(h.get(), IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                          buf.data(), static_cast<DWORD>(buf.size()), &bytes, nullptr) &&
        bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        auto bounded_cstr = [&](DWORD off) -> std::string {
            if (off == 0 || off >= bytes) return {};
            const char* p = reinterpret_cast<const char*>(buf.data() + off);
            const std::size_t max_len = static_cast<std::size_t>(bytes - off);
            const std::size_t n = ::strnlen(p, max_len);
            return trim_ascii(std::string(p, n));
        };
        if (disk.model.empty()) {
            std::string vendor = bounded_cstr(desc->VendorIdOffset);
            std::string product = bounded_cstr(desc->ProductIdOffset);
            if (!vendor.empty() && !product.empty()) {
                disk.model = vendor + " " + product;
            } else if (!product.empty()) {
                disk.model = std::move(product);
            } else if (!vendor.empty()) {
                disk.model = std::move(vendor);
            }
        }
        disk.bus_type = static_cast<uint8_t>(desc->BusType);
        const bool is_removable = (desc->RemovableMedia != 0) || has_removable_vol;
        // 总线类型优先级高于 RMB 可移动标志：许多 U 盘 / 移动硬盘盒 RMB=0（不可弹出），
        // 旧逻辑要求 BusTypeUsb && is_removable 才认 USB，导致这类 U 盘退化为普通 SSD/HDD。
        if (desc->BusType == BusTypeSd) {
            disk.media_type = DiskMediaType::RemovableSD;
        } else if (desc->BusType == BusTypeMmc) {
            disk.media_type = DiskMediaType::RemovableMMC;
        } else if (desc->BusType == BusTypeNvme || desc->BusType == BusTypeNvmeof) {
            disk.media_type = DiskMediaType::NVMe;
        } else if (desc->BusType == BusTypeVirtual || desc->BusType == BusTypeFileBackedVirtual ||
                   desc->BusType == BusTypeSpaces) {
            disk.media_type = DiskMediaType::Virtual;
        } else if (desc->BusType == BusTypeUsb) {
            disk.media_type = DiskMediaType::RemovableUSB; // 下方再用寻道特性识别 USB 机械硬盘
        } else if (is_removable) {
            disk.media_type = DiskMediaType::Removable;
        }
    } else if (has_removable_vol) {
        disk.media_type = DiskMediaType::Removable;
    }

    // SATA/ATA/SCSI/SAS 及非可移动 USB 统一用寻道惩罚区分 HDD 与 SSD
    const bool need_seek_probe = (disk.media_type == DiskMediaType::Unknown) ||
                                 (disk.media_type == DiskMediaType::RemovableUSB);
    if (need_seek_probe) {
        STORAGE_PROPERTY_QUERY seek_q{};
        seek_q.PropertyId = StorageDeviceSeekPenaltyProperty;
        seek_q.QueryType = PropertyStandardQuery;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek_desc{};
        if (::DeviceIoControl(h.get(), IOCTL_STORAGE_QUERY_PROPERTY, &seek_q, sizeof(seek_q),
                              &seek_desc, sizeof(seek_desc), &bytes, nullptr) &&
            bytes >= sizeof(DEVICE_SEEK_PENALTY_DESCRIPTOR)) {
            if (seek_desc.IncursSeekPenalty) {
                disk.media_type = DiskMediaType::HDD;
            } else if (disk.media_type != DiskMediaType::RemovableUSB) {
                disk.media_type = DiskMediaType::SSD;
            }
        }
    }

    // Compute formatted volume sum from mounted drive letters
    uint64_t total_vol = 0;
    if (!disk.drive_letters.empty()) {
        for (std::size_t pos = 0; pos + 1 < disk.drive_letters.size(); ++pos) {
            if (disk.drive_letters[pos + 1] == ':') {
                wchar_t root[4] = {static_cast<wchar_t>(disk.drive_letters[pos]), L':', L'\\', L'\0'};
                ULARGE_INTEGER total_bytes{};
                if (::GetDiskFreeSpaceExW(root, nullptr, &total_bytes, nullptr)) {
                    total_vol += total_bytes.QuadPart;
                }
            }
        }
    }

    // Try admin-capable raw length first, fallback to formatted volume sum
    GET_LENGTH_INFORMATION len_info{};
    if (::DeviceIoControl(h.get(), IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                          &len_info, sizeof(len_info), &bytes, nullptr)) {
        disk.capacity_bytes = static_cast<uint64_t>(len_info.Length.QuadPart);
        disk.formatted_bytes = (total_vol > 0) ? total_vol : disk.capacity_bytes;
    } else if (total_vol > 0) {
        disk.formatted_bytes = total_vol;
        disk.capacity_bytes = total_vol;
    }
}

std::string format_adapter_ip(const SOCKET_ADDRESS& addr) {
    if (!addr.lpSockaddr) return {};
    char ip_buf[INET6_ADDRSTRLEN]{};
    if (addr.lpSockaddr->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(addr.lpSockaddr);
        if (::inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf))) return ip_buf;
    } else if (addr.lpSockaddr->sa_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(addr.lpSockaddr);
        if (::inet_ntop(AF_INET6, &sin6->sin6_addr, ip_buf, sizeof(ip_buf))) return ip_buf;
    }
    return {};
}

struct WlanApiLoader {
    using OpenHandleFn = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using CloseHandleFn = DWORD(WINAPI*)(HANDLE, PVOID);
    using EnumInterfacesFn = DWORD(WINAPI*)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST*);
    using QueryInterfaceFn = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, PVOID, PDWORD, PVOID*, PWLAN_OPCODE_VALUE_TYPE);
    using FreeMemoryFn = VOID(WINAPI*)(PVOID);

    HMODULE mod = nullptr;
    OpenHandleFn open_handle = nullptr;
    CloseHandleFn close_handle = nullptr;
    EnumInterfacesFn enum_interfaces = nullptr;
    QueryInterfaceFn query_interface = nullptr;
    FreeMemoryFn free_memory = nullptr;

    void init() noexcept {
        if (mod) return;
        mod = ::LoadLibraryW(L"wlanapi.dll");
        if (!mod) return;
        open_handle = reinterpret_cast<OpenHandleFn>(::GetProcAddress(mod, "WlanOpenHandle"));
        close_handle = reinterpret_cast<CloseHandleFn>(::GetProcAddress(mod, "WlanCloseHandle"));
        enum_interfaces = reinterpret_cast<EnumInterfacesFn>(::GetProcAddress(mod, "WlanEnumInterfaces"));
        query_interface = reinterpret_cast<QueryInterfaceFn>(::GetProcAddress(mod, "WlanQueryInterface"));
        free_memory = reinterpret_cast<FreeMemoryFn>(::GetProcAddress(mod, "WlanFreeMemory"));
        if (!open_handle || !close_handle || !enum_interfaces || !query_interface || !free_memory) {
            ::FreeLibrary(mod);
            mod = nullptr;
            open_handle = nullptr;
            close_handle = nullptr;
            enum_interfaces = nullptr;
            query_interface = nullptr;
            free_memory = nullptr;
        }
    }

    [[nodiscard]] bool ready() const noexcept { return mod != nullptr; }

    ~WlanApiLoader() {
        if (mod) {
            ::FreeLibrary(mod);
            mod = nullptr;
        }
    }
};

struct BluetoothApiLoader {
    using FindFirstRadioFn = HBLUETOOTH_RADIO_FIND(WINAPI*)(const BLUETOOTH_FIND_RADIO_PARAMS*, HANDLE*);
    using FindRadioCloseFn = BOOL(WINAPI*)(HBLUETOOTH_RADIO_FIND);
    using GetRadioInfoFn = DWORD(WINAPI*)(HANDLE, PBLUETOOTH_RADIO_INFO);
    using IsConnectableFn = BOOL(WINAPI*)(HANDLE);
    using IsDiscoverableFn = BOOL(WINAPI*)(HANDLE);
    using FindFirstDeviceFn = HBLUETOOTH_DEVICE_FIND(WINAPI*)(const BLUETOOTH_DEVICE_SEARCH_PARAMS*, BLUETOOTH_DEVICE_INFO*);
    using FindNextDeviceFn = BOOL(WINAPI*)(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO*);
    using FindDeviceCloseFn = BOOL(WINAPI*)(HBLUETOOTH_DEVICE_FIND);

    HMODULE mod = nullptr;
    bool attempted = false;
    FindFirstRadioFn find_first_radio = nullptr;
    FindRadioCloseFn find_radio_close = nullptr;
    GetRadioInfoFn get_radio_info = nullptr;
    IsConnectableFn is_connectable = nullptr;
    IsDiscoverableFn is_discoverable = nullptr;
    FindFirstDeviceFn find_first_device = nullptr;
    FindNextDeviceFn find_next_device = nullptr;
    FindDeviceCloseFn find_device_close = nullptr;

    void init() noexcept {
        if (attempted) return;
        attempted = true;
        mod = ::LoadLibraryW(L"bthprops.cpl");
        if (!mod) return;
        find_first_radio = reinterpret_cast<FindFirstRadioFn>(::GetProcAddress(mod, "BluetoothFindFirstRadio"));
        find_radio_close = reinterpret_cast<FindRadioCloseFn>(::GetProcAddress(mod, "BluetoothFindRadioClose"));
        get_radio_info = reinterpret_cast<GetRadioInfoFn>(::GetProcAddress(mod, "BluetoothGetRadioInfo"));
        is_connectable = reinterpret_cast<IsConnectableFn>(::GetProcAddress(mod, "BluetoothIsConnectable"));
        is_discoverable = reinterpret_cast<IsDiscoverableFn>(::GetProcAddress(mod, "BluetoothIsDiscoverable"));
        find_first_device = reinterpret_cast<FindFirstDeviceFn>(::GetProcAddress(mod, "BluetoothFindFirstDevice"));
        find_next_device = reinterpret_cast<FindNextDeviceFn>(::GetProcAddress(mod, "BluetoothFindNextDevice"));
        find_device_close = reinterpret_cast<FindDeviceCloseFn>(::GetProcAddress(mod, "BluetoothFindDeviceClose"));
        if (!find_first_radio || !find_radio_close || !get_radio_info ||
            !find_first_device || !find_next_device || !find_device_close) {
            ::FreeLibrary(mod);
            mod = nullptr;
        }
    }

    [[nodiscard]] bool ready() const noexcept { return mod != nullptr; }

    ~BluetoothApiLoader() {
        if (mod) {
            ::FreeLibrary(mod);
            mod = nullptr;
        }
    }
};

std::string format_bt_address(const BLUETOOTH_ADDRESS& addr) {
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  addr.rgBytes[5], addr.rgBytes[4], addr.rgBytes[3],
                  addr.rgBytes[2], addr.rgBytes[1], addr.rgBytes[0]);
    return buf;
}

std::string normalize_bt_hex12(const std::string& hex12) {
    if (hex12.size() != 12) return {};
    std::string out;
    out.reserve(17);
    for (size_t i = 0; i < 12; i += 2) {
        if (i > 0) out.push_back(':');
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(hex12[i]))));
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(hex12[i + 1]))));
    }
    return out;
}

std::string bt_manufacturer_name(USHORT id) {
    switch (id) {
        case 0x0002: return "Intel";
        case 0x0006: return "Microsoft";
        case 0x000A: return "Qualcomm (CSR)";
        case 0x000F: return "Broadcom";
        case 0x001D: return "Qualcomm";
        case 0x0046: return "MediaTek";
        case 0x004C: return "Apple";
        case 0x005D: return "Realtek";
        case 0x0075: return "Samsung";
        default: {
            char buf[16]{};
            std::snprintf(buf, sizeof(buf), "0x%04X", static_cast<unsigned>(id));
            return buf;
        }
    }
}

std::string bt_class_to_category(ULONG cod) {
    const ULONG major = (cod >> 8) & 0x1Fu;
    const ULONG minor = (cod >> 2) & 0x3Fu;
    switch (major) {
        case 1: return "Computer";
        case 2: return "Phone";
        case 3: return "Network";
        case 4: return "Audio";
        case 5: {
            if ((minor & 0x30u) == 0x20u) return "Mouse";
            if ((minor & 0x30u) == 0x10u) return "Keyboard";
            if ((minor & 0x0Fu) == 0x01u || (minor & 0x0Fu) == 0x02u) return "Gamepad";
            return "Peripheral";
        }
        case 6: return "Imaging";
        case 7: return "Wearable";
        default: return "Other";
    }
}

struct BtPnpExtra {
    std::string name;
    int battery_percent = -1;
    bool connected = false;
    bool is_ble = false;
};

void collect_bt_pnp_map(std::unordered_map<std::string, BtPnpExtra>& out_map) {
    // {104EA319-6EE2-4701-BD47-8DDBF425BBE5}, 2 -> Bluetooth device battery level (BYTE 0..100)
    static constexpr DEVPROPKEY kPkeyBtBattery = {
        {0x104EA319, 0x6EE2, 0x4701, {0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5}}, 2
    };
    // {2BD67D8B-8BEB-48D5-87E0-6CDA3428040A}, 1 -> DEVPKEY_Bluetooth_DeviceAddress (STRING, 12 hex chars)
    static constexpr DEVPROPKEY kPkeyBtAddress = {
        {0x2BD67D8B, 0x8BEB, 0x48D5, {0x87, 0xE0, 0x6C, 0xDA, 0x34, 0x28, 0x04, 0x0A}}, 1
    };
    // {83DA6326-97A6-4088-9453-A1923F573B29}, 15 -> DEVPKEY_Device_IsConnected (BOOLEAN)
    static constexpr DEVPROPKEY kPkeyDevConnected = {
        {0x83DA6326, 0x97A6, 0x4088, {0x94, 0x53, 0xA1, 0x92, 0x3F, 0x57, 0x3B, 0x29}}, 15
    };

    auto scan_enumerator = [&](const wchar_t* enumerator, bool is_ble) {
        HDEVINFO devs = ::SetupDiGetClassDevsW(nullptr, enumerator, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
        if (devs == INVALID_HANDLE_VALUE) return;

        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof(dev);
        for (DWORD idx = 0; ::SetupDiEnumDeviceInfo(devs, idx, &dev); ++idx) {
            std::string addr_norm;
            DEVPROPTYPE prop_type = 0;
            wchar_t addr_buf[64]{};
            if (::SetupDiGetDevicePropertyW(devs, &dev, &kPkeyBtAddress, &prop_type,
                                            reinterpret_cast<PBYTE>(addr_buf), sizeof(addr_buf), nullptr, 0) &&
                prop_type == DEVPROP_TYPE_STRING) {
                std::string raw = win::wide_to_utf8(addr_buf);
                std::string hex;
                for (char ch : raw) {
                    if (std::isxdigit(static_cast<unsigned char>(ch))) hex.push_back(ch);
                }
                addr_norm = normalize_bt_hex12(hex);
            }
            if (addr_norm.empty()) {
                wchar_t inst_id[256]{};
                if (::SetupDiGetDeviceInstanceIdW(devs, &dev, inst_id, 256, nullptr)) {
                    std::string s = win::wide_to_utf8(inst_id);
                    size_t pos = s.find("DEV_");
                    if (pos != std::string::npos && pos + 16 <= s.size()) {
                        std::string hex = s.substr(pos + 4, 12);
                        bool ok = true;
                        for (char ch : hex) {
                            if (!std::isxdigit(static_cast<unsigned char>(ch))) { ok = false; break; }
                        }
                        if (ok) addr_norm = normalize_bt_hex12(hex);
                    } else {
                        // Also match "..._AABBCCDDEEFF_..." in BTHENUM service nodes
                        size_t sep = s.find_last_of('\\');
                        if (sep != std::string::npos) {
                            std::string tail = s.substr(sep + 1);
                            for (size_t p = 0; p + 12 <= tail.size(); ++p) {
                                if (p > 0 && tail[p - 1] != '_' && tail[p - 1] != '&') continue;
                                bool all_hex = true;
                                for (size_t k = 0; k < 12; ++k) {
                                    if (!std::isxdigit(static_cast<unsigned char>(tail[p + k]))) { all_hex = false; break; }
                                }
                                if (all_hex && (p + 12 == tail.size() || tail[p + 12] == '_' || tail[p + 12] == '&')) {
                                    std::string cand = tail.substr(p, 12);
                                    if (cand != "000000000000") {
                                        addr_norm = normalize_bt_hex12(cand);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (addr_norm.empty()) continue;

            auto& entry = out_map[addr_norm];
            if (is_ble) entry.is_ble = true;

            BYTE bat = 0;
            if (::SetupDiGetDevicePropertyW(devs, &dev, &kPkeyBtBattery, &prop_type,
                                            &bat, sizeof(bat), nullptr, 0) &&
                prop_type == DEVPROP_TYPE_BYTE && bat <= 100) {
                entry.battery_percent = static_cast<int>(bat);
            }

            DEVPROP_BOOLEAN conn = DEVPROP_FALSE;
            if (::SetupDiGetDevicePropertyW(devs, &dev, &kPkeyDevConnected, &prop_type,
                                            reinterpret_cast<PBYTE>(&conn), sizeof(conn), nullptr, 0) &&
                prop_type == DEVPROP_TYPE_BOOLEAN && conn == DEVPROP_TRUE) {
                entry.connected = true;
            }

            if (entry.name.empty()) {
                wchar_t name_buf[256]{};
                if (::SetupDiGetDeviceRegistryPropertyW(devs, &dev, SPDRP_FRIENDLYNAME, nullptr,
                                                        reinterpret_cast<PBYTE>(name_buf), sizeof(name_buf), nullptr) ||
                    ::SetupDiGetDeviceRegistryPropertyW(devs, &dev, SPDRP_DEVICEDESC, nullptr,
                                                        reinterpret_cast<PBYTE>(name_buf), sizeof(name_buf), nullptr)) {
                    std::string n = win::wide_to_utf8(name_buf);
                    if (!n.empty() && n.find("Bluetooth") != 0) {
                        entry.name = std::move(n);
                    }
                }
            }
        }
        ::SetupDiDestroyDeviceInfoList(devs);
    };

    scan_enumerator(L"BTHENUM", false);
    scan_enumerator(L"BTHLE", true);
}

struct WlanConnectionInfo {
    std::string ssid;
    std::string phy_type;
    uint32_t signal_quality = 0;
};

std::string guid_to_key(const GUID& g) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  g.Data1, g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                  g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return buf;
}

} // namespace

struct PerformanceCollector::Impl {
    CpuPerformance cpu_state;
    MemoryPerformance mem_state;
    std::vector<KtmProcessorPerfInfo> prev_cpu_times;
    std::unordered_set<char> pagefile_drives;

    // Pure WDDM D3DKMT API (gdi32.dll only: zero DXGI, zero D3D11/WARP, zero PDH, zero NVML!)
    D3dkmtApi d3dkmt;

    struct GpuNodeInfo {
        uint32_t node_ordinal = 0;
        std::string engine_name;
        uint64_t prev_running_100ns = 0;
        bool has_prev = false;
    };
    // Zero-DLL Windows native Energy Meter Interface (Microsoft PPM RAPL) reader
    // Exposes CPU package (RAPL_Package0_PKG) and Intel iGPU (RAPL_Package0_PP1 / GT) power
    // without extra DLLs or kernel drivers.
    struct EmiPowerReader {
        HANDLE device = INVALID_HANDLE_VALUE;
        uint32_t channel_count = 0;
        int pkg_channel = -1;
        int igpu_channel = -1;
        uint64_t prev_pkg_energy = 0;
        uint64_t prev_pkg_time = 0;
        uint64_t prev_igpu_energy = 0;
        uint64_t prev_igpu_time = 0;
        bool has_prev = false;
        double last_pkg_watts = -1.0;
        double last_igpu_watts = -1.0;

        ~EmiPowerReader() { close(); }

        void close() noexcept {
            if (device != INVALID_HANDLE_VALUE) {
                ::CloseHandle(device);
                device = INVALID_HANDLE_VALUE;
            }
            channel_count = 0;
            pkg_channel = -1;
            igpu_channel = -1;
            has_prev = false;
            last_pkg_watts = -1.0;
            last_igpu_watts = -1.0;
        }

        void init() {
            close();
            static constexpr GUID kEmiGuid = {
                0x45bd8344, 0x7ed6, 0x49cf, {0xa4, 0x40, 0xc2, 0x76, 0xc9, 0x33, 0xb0, 0x53}
            };
            HDEVINFO hdev = ::SetupDiGetClassDevsW(&kEmiGuid, nullptr, nullptr,
                                                   DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
            if (hdev == INVALID_HANDLE_VALUE) return;

            SP_DEVICE_INTERFACE_DATA did{};
            did.cbSize = sizeof(did);
            for (DWORD i = 0;
                 ::SetupDiEnumDeviceInterfaces(hdev, nullptr, &kEmiGuid, i, &did);
                 ++i) {
                DWORD req = 0;
                ::SetupDiGetDeviceInterfaceDetailW(hdev, &did, nullptr, 0, &req, nullptr);
                if (req == 0 || req > 4096) continue;
                std::vector<BYTE> det_buf(req);
                auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(det_buf.data());
                det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                if (!::SetupDiGetDeviceInterfaceDetailW(hdev, &did, det, req, nullptr, nullptr)) continue;

                HANDLE h = ::CreateFileW(det->DevicePath, GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, 0, nullptr);
                if (h == INVALID_HANDLE_VALUE) continue;

                EMI_VERSION ver{};
                DWORD br = 0;
                if (!::DeviceIoControl(h, IOCTL_EMI_GET_VERSION, nullptr, 0,
                                       &ver, sizeof(ver), &br, nullptr) ||
                    ver.EmiVersion != EMI_VERSION_V2) {
                    ::CloseHandle(h);
                    continue;
                }

                EMI_METADATA_SIZE msz{};
                if (!::DeviceIoControl(h, IOCTL_EMI_GET_METADATA_SIZE, nullptr, 0,
                                       &msz, sizeof(msz), &br, nullptr) ||
                    msz.MetadataSize < sizeof(EMI_METADATA_V2) || msz.MetadataSize > 65536) {
                    ::CloseHandle(h);
                    continue;
                }

                std::vector<BYTE> mbuf(msz.MetadataSize);
                if (!::DeviceIoControl(h, IOCTL_EMI_GET_METADATA, nullptr, 0,
                                       mbuf.data(), msz.MetadataSize, &br, nullptr)) {
                    ::CloseHandle(h);
                    continue;
                }

                auto* m2 = reinterpret_cast<EMI_METADATA_V2*>(mbuf.data());
                const uint32_t ch_cnt = std::min<uint32_t>(static_cast<uint32_t>(m2->ChannelCount), 256u);
                int found_pkg = -1;
                int found_igpu = -1;
                EMI_CHANNEL_V2* ch = &m2->Channels[0];
                const BYTE* end_ptr = mbuf.data() + mbuf.size();
                for (uint32_t c = 0; c < ch_cnt; ++c) {
                    if (reinterpret_cast<BYTE*>(ch) + sizeof(EMI_CHANNEL_V2) > end_ptr) break;
                    if (ch->MeasurementUnit == EmiMeasurementUnitPicowattHours) {
                        std::string cname = win::to_lower_ascii(win::wide_to_utf8(ch->ChannelName));
                        if (found_pkg < 0 &&
                            (cname.find("_pkg") != std::string::npos ||
                             (cname.find("package") != std::string::npos &&
                              cname.find("pp0") == std::string::npos &&
                              cname.find("pp1") == std::string::npos &&
                              cname.find("dram") == std::string::npos))) {
                            found_pkg = static_cast<int>(c);
                        } else if (found_igpu < 0 &&
                                   (cname.find("pp1") != std::string::npos ||
                                    cname.find("igpu") != std::string::npos ||
                                    cname.find("_gt") != std::string::npos)) {
                            found_igpu = static_cast<int>(c);
                        }
                    }
                    ch = EMI_CHANNEL_V2_NEXT_CHANNEL(ch);
                }

                if (found_pkg >= 0 || found_igpu >= 0) {
                    device = h;
                    channel_count = ch_cnt;
                    pkg_channel = found_pkg;
                    igpu_channel = found_igpu;
                    sample();
                    break;
                }
                ::CloseHandle(h);
            }
            ::SetupDiDestroyDeviceInfoList(hdev);
        }

        void sample() noexcept {
            if (device == INVALID_HANDLE_VALUE || channel_count == 0 || channel_count > 256) {
                return;
            }
            std::vector<EMI_CHANNEL_MEASUREMENT_DATA> data(channel_count);
            const DWORD out_bytes = static_cast<DWORD>(sizeof(EMI_CHANNEL_MEASUREMENT_DATA) * channel_count);
            DWORD br = 0;
            if (!::DeviceIoControl(device, IOCTL_EMI_GET_MEASUREMENT, nullptr, 0,
                                   data.data(), out_bytes, &br, nullptr)) {
                return;
            }
            auto update_ch = [](const EMI_CHANNEL_MEASUREMENT_DATA& cur,
                                uint64_t& prev_e, uint64_t& prev_t,
                                bool has_p, double& out_w) {
                if (has_p && cur.AbsoluteTime > prev_t && cur.AbsoluteEnergy >= prev_e) {
                    const double dt_s = static_cast<double>(cur.AbsoluteTime - prev_t) * 1e-7;
                    if (dt_s >= 0.05) {
                        const double dpwh = static_cast<double>(cur.AbsoluteEnergy - prev_e);
                        const double w = (dpwh * 3.6e-9) / dt_s;
                        if (w >= 0.0 && w < 600.0) {
                            out_w = w;
                        }
                        prev_e = cur.AbsoluteEnergy;
                        prev_t = cur.AbsoluteTime;
                    }
                } else {
                    prev_e = cur.AbsoluteEnergy;
                    prev_t = cur.AbsoluteTime;
                }
            };
            if (pkg_channel >= 0 && pkg_channel < static_cast<int>(channel_count)) {
                update_ch(data[pkg_channel], prev_pkg_energy, prev_pkg_time, has_prev, last_pkg_watts);
            }
            if (igpu_channel >= 0 && igpu_channel < static_cast<int>(channel_count)) {
                update_ch(data[igpu_channel], prev_igpu_energy, prev_igpu_time, has_prev, last_igpu_watts);
            }
            has_prev = true;
        }
    };

    struct CachedGpuAdapter {
        GpuPerformance state;
        LUID raw_luid{};
        D3DKMT_HANDLE h_adapter = 0;
        bool is_amd = false;
        bool is_intel_igpu = false;
        uint32_t segment_count = 0;
        uint32_t core_node_ordinal = 0;
        std::vector<uint8_t> segment_is_aperture; // 1 = shared system memory, 0 = dedicated VRAM
        std::vector<GpuNodeInfo> nodes;
        std::unordered_map<uint64_t, uint64_t> prev_proc_node_rt; // (pid << 16) | node_ordinal -> running_100ns
    };
    std::vector<CachedGpuAdapter> gpu_adapters;
    EmiPowerReader emi_power;
    uint64_t last_gpu_sample_100ns = 0;

    // Cached Battery device path (zero per-tick SetupDi overhead!)
    std::wstring battery_dev_path;
    BatteryPerformance battery_state;
    uint32_t slow_sensor_tick = 0;

    // Persistent disk states (Zero-PDH IOCTL_DISK_PERFORMANCE!)
    struct CachedDisk {
        DiskPerformance state;
        DISK_PERFORMANCE prev_perf{};
        bool has_prev = false;
    };
    std::map<uint32_t, CachedDisk> disk_states;

    std::unordered_map<uint64_t, NetworkAdapterPerformance> net_states;
    struct PrevNetBytes {
        uint64_t in_octets = 0;
        uint64_t out_octets = 0;
        uint64_t time_ms = 0;
    };
    std::unordered_map<uint64_t, PrevNetBytes> prev_net_bytes;

    // WLAN handle for Wi-Fi SSID & signal
    WlanApiLoader wlan_api;
    HANDLE wlan_handle = nullptr;

    // Bluetooth lazy loader & cached state (polled every 4s)
    BluetoothApiLoader bt_api;
    BluetoothPerformance bt_state;
    uint64_t last_bt_sample_ms = 0;

    // Cached slow-changing metadata to avoid expensive per-tick RPC / EC IOCTLs
    uint64_t installed_phys_bytes = 0;
    uint64_t last_net_meta_ms = 0;
    std::unordered_map<uint64_t, std::pair<std::string, std::string>> cached_luid_ips;
    std::unordered_map<std::string, WlanConnectionInfo> cached_wlan_map;
    uint64_t last_battery_ec_ms = 0;
    bool prev_bat_ac = false;
    bool prev_bat_charging = false;

    // Parallel background hardware discovery state (disks, GPUs, EMI, battery, WLAN)
    std::atomic<bool> hw_ready{false};
    std::mutex hw_mutex;
    std::condition_variable hw_cv;
    bool hw_started = false;
    std::thread hw_init_thread;

    // Dedicated background thread for slow blocking IOCTLs (disk hotplug, disk temp, Bluetooth)
    // so the main sampling loop never stalls for 1-3s on sleeping HDDs / USB bridges / BT stacks.
    std::atomic<bool> slow_stop{false};
    std::mutex slow_wait_mutex;
    std::condition_variable slow_wait_cv;
    std::thread slow_thread;
    std::mutex slow_result_mutex;
    std::vector<uint32_t> slow_tracked_disks;
    std::vector<uint32_t> async_present_disks;
    bool async_present_disks_valid = false;
    std::unordered_map<uint32_t, double> async_disk_temps;
    BluetoothPerformance async_bt_state;
    bool async_bt_valid = false;

    Impl() {
        cpu_state.name = query_cpu_brand_string();
        query_cpu_topology(cpu_state);
        query_cpu_p_e_cores(cpu_state);
        cpu_state.per_core_utilization.assign(cpu_state.logical_processors, 0.0);
        cpu_state.per_core_history.resize(cpu_state.logical_processors);
        cpu_state.per_core_kernel_history.resize(cpu_state.logical_processors);

        query_smbios_memory_info(mem_state);
        pagefile_drives = query_pagefile_drives();
        ULONGLONG installed_kb = 0;
        if (::GetPhysicallyInstalledSystemMemory(&installed_kb)) {
            installed_phys_bytes = installed_kb * 1024ULL;
        }

        d3dkmt.init();
    }

    void start_hardware_init_async(std::function<void()> on_ready) {
        std::lock_guard<std::mutex> lk(hw_mutex);
        if (hw_started) {
            return;
        }
        hw_started = true;
        hw_init_thread = std::thread([this, cb = std::move(on_ready)]() {
            // Run independent slow hardware probes concurrently (3-way parallel)
            std::thread t_disks([this]() { init_disks(); });
            std::thread t_gpus([this]() { init_gpus(); });

            emi_power.init();
            battery_dev_path = discover_battery_device_path();
            wlan_api.init();
            DWORD neg_ver = 0;
            if (!wlan_api.ready() ||
                wlan_api.open_handle(2, nullptr, &neg_ver, &wlan_handle) != ERROR_SUCCESS) {
                wlan_handle = nullptr;
            }

            if (t_disks.joinable()) t_disks.join();
            if (t_gpus.joinable()) t_gpus.join();

            {
                std::lock_guard<std::mutex> sm(slow_result_mutex);
                slow_tracked_disks.clear();
                for (const auto& [idx, cd] : disk_states) slow_tracked_disks.push_back(idx);
            }
            start_slow_sensor_thread();

            {
                std::lock_guard<std::mutex> done_lk(hw_mutex);
                hw_ready.store(true, std::memory_order_release);
            }
            hw_cv.notify_all();
            if (cb) {
                cb();
            }
        });
    }

    void start_slow_sensor_thread() {
        if (slow_thread.joinable()) return;
        slow_stop.store(false, std::memory_order_release);
        slow_thread = std::thread([this]() {
            while (!slow_stop.load(std::memory_order_acquire)) {
                // 1. Disk hotplug enumeration (SetupDi + IOCTL)
                auto present = enumerate_present_disk_indices();

                // 2. Disk temperatures (IOCTL_STORAGE_QUERY_PROPERTY)
                std::vector<uint32_t> disks_to_poll;
                {
                    std::lock_guard<std::mutex> lk(slow_result_mutex);
                    disks_to_poll = slow_tracked_disks;
                }
                std::unordered_map<uint32_t, double> temps;
                for (uint32_t idx : disks_to_poll) {
                    if (slow_stop.load(std::memory_order_acquire)) break;
                    double tc = query_disk_temperature_c(idx);
                    if (tc >= 0.0) temps[idx] = tc;
                }

                // 3. Bluetooth radio & device enumeration
                BluetoothPerformance bt_snap;
                if (!slow_stop.load(std::memory_order_acquire)) {
                    probe_bluetooth_snapshot(bt_snap);
                }

                if (!slow_stop.load(std::memory_order_acquire)) {
                    std::lock_guard<std::mutex> lk(slow_result_mutex);
                    async_present_disks = std::move(present);
                    async_present_disks_valid = true;
                    async_disk_temps = std::move(temps);
                    async_bt_state = std::move(bt_snap);
                    async_bt_valid = true;
                }

                std::unique_lock<std::mutex> wlk(slow_wait_mutex);
                slow_wait_cv.wait_for(wlk, std::chrono::seconds(5), [this]() {
                    return slow_stop.load(std::memory_order_acquire);
                });
            }
        });
    }

    void ensure_hardware_ready() {
        if (hw_ready.load(std::memory_order_acquire)) {
            return;
        }
        start_hardware_init_async({});
        std::unique_lock<std::mutex> lk(hw_mutex);
        hw_cv.wait(lk, [this]() { return hw_ready.load(std::memory_order_acquire); });
    }

    ~Impl() {
        slow_stop.store(true, std::memory_order_release);
        slow_wait_cv.notify_all();
        if (hw_init_thread.joinable()) {
            hw_init_thread.join();
        }
        slow_stop.store(true, std::memory_order_release);
        slow_wait_cv.notify_all();
        if (slow_thread.joinable()) {
            slow_thread.join();
        }
        for (auto& g : gpu_adapters) {
            if (g.h_adapter != 0 && d3dkmt.close_adapter) {
                D3DKMT_CLOSEADAPTER ca{g.h_adapter};
                d3dkmt.close_adapter(&ca);
                g.h_adapter = 0;
            }
        }
        if (wlan_handle) {
            if (wlan_api.close_handle) {
                wlan_api.close_handle(wlan_handle, nullptr);
            }
            wlan_handle = nullptr;
        }
    }

    // 探测单个物理磁盘；handle 参数为已打开的 \\.\PhysicalDriveN 句柄（所有权仍归调用方）
    std::optional<CachedDisk> probe_disk(uint32_t disk_idx, HANDLE h,
                                         const std::map<uint32_t, DiskVolumeInfo>& letters_map,
                                         const std::unordered_map<uint32_t, std::string>& friendly_names) {
        if (h == INVALID_HANDLE_VALUE) return std::nullopt;
        CachedDisk cd;
        cd.state.index = disk_idx;
        bool has_removable_vol = false;
        auto lit = letters_map.find(disk_idx);
        if (lit != letters_map.end()) {
            cd.state.drive_letters = lit->second.letters;
            has_removable_vol = lit->second.has_removable;
        }
        cd.state.name = "Disk " + std::to_string(disk_idx) +
                        (cd.state.drive_letters.empty() ? "" : " (" + cd.state.drive_letters + ")");
        cd.state.is_system_disk = (cd.state.drive_letters.find("C:") != std::string::npos);
        auto fn_it = friendly_names.find(disk_idx);
        query_physical_disk_hardware(disk_idx, cd.state, pagefile_drives, has_removable_vol,
                                     (fn_it != friendly_names.end()) ? fn_it->second : std::string{});

        DISK_PERFORMANCE dp{};
        DWORD br = 0;
        if (::DeviceIoControl(h, IOCTL_DISK_PERFORMANCE, nullptr, 0, &dp, sizeof(dp), &br, nullptr)) {
            cd.prev_perf = dp;
            cd.has_prev = true;
        }
        return cd;
    }

    static std::vector<uint32_t> enumerate_present_disk_indices() {
        std::vector<uint32_t> present;
        for (uint32_t disk_idx = 0; disk_idx < 32; ++disk_idx) {
            wchar_t path[64]{};
            std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", disk_idx);
            HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                present.push_back(disk_idx);
                ::CloseHandle(h);
            }
        }
        return present;
    }

    void init_disks() {
        const auto present = enumerate_present_disk_indices();
        auto letters_map = map_drive_letters_by_disk();
        auto friendly_names = query_disk_friendly_names();
        for (uint32_t disk_idx : present) {
            wchar_t path[64]{};
            std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", disk_idx);
            HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            auto cd = probe_disk(disk_idx, h, letters_map, friendly_names);
            ::CloseHandle(h);
            if (cd) disk_states.emplace(disk_idx, std::move(*cd));
        }
    }

    // U 盘等外接存储热插拔：仅在物理磁盘编号集合变化时才重算盘符/友好名并增量增删
    void apply_async_disk_hotplug() {
        if (!hw_ready.load(std::memory_order_acquire)) return;
        std::vector<uint32_t> present_vec;
        {
            std::lock_guard<std::mutex> lk(slow_result_mutex);
            if (!async_present_disks_valid) return;
            present_vec = async_present_disks;
        }
        const std::set<uint32_t> present(present_vec.begin(), present_vec.end());
        std::set<uint32_t> cached;
        for (const auto& [idx, cd] : disk_states) cached.insert(idx);
        if (present == cached) return;

        auto letters_map = map_drive_letters_by_disk();
        auto friendly_names = query_disk_friendly_names();
        for (auto it = disk_states.begin(); it != disk_states.end(); ) {
            if (present.find(it->first) == present.end()) {
                it = disk_states.erase(it);
            } else {
                ++it;
            }
        }
        for (uint32_t disk_idx : present_vec) {
            if (disk_states.find(disk_idx) != disk_states.end()) continue;
            wchar_t path[64]{};
            std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", disk_idx);
            HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            auto cd = probe_disk(disk_idx, h, letters_map, friendly_names);
            ::CloseHandle(h);
            if (cd) disk_states.emplace(disk_idx, std::move(*cd));
        }
        {
            std::lock_guard<std::mutex> lk(slow_result_mutex);
            slow_tracked_disks.clear();
            for (const auto& [idx, cd] : disk_states) slow_tracked_disks.push_back(idx);
        }
    }

    void init_gpus() {
        if (!d3dkmt.ready()) {
            return;
        }

        std::vector<D3DKMT_ADAPTERINFO> raw_adapters;
        bool enumerated = false;
        if (d3dkmt.enum_adapters3) {
            D3DKMT_ENUMADAPTERS3 ea3{};
            ea3.Filter.IncludeComputeOnly = 1;
            if (d3dkmt.enum_adapters3(&ea3) == 0 && ea3.NumAdapters > 0) {
                raw_adapters.resize(ea3.NumAdapters);
                ea3.pAdapters = raw_adapters.data();
                if (d3dkmt.enum_adapters3(&ea3) == 0) {
                    raw_adapters.resize(ea3.NumAdapters);
                    enumerated = true;
                }
            }
        }
        if (!enumerated && d3dkmt.enum_adapters2) {
            D3DKMT_ENUMADAPTERS2 ea{};
            if (d3dkmt.enum_adapters2(&ea) != 0 || ea.NumAdapters == 0) {
                return;
            }
            raw_adapters.resize(ea.NumAdapters);
            ea.pAdapters = raw_adapters.data();
            if (d3dkmt.enum_adapters2(&ea) != 0) {
                return;
            }
            raw_adapters.resize(ea.NumAdapters);
            enumerated = true;
        }
        if (!enumerated || raw_adapters.empty()) {
            return;
        }

        auto driver_info = query_gpu_driver_info();
        auto pci_locations = query_gpu_physical_locations();

        std::unordered_set<uint64_t> seen_luids;
        std::unordered_set<std::string> seen_names;
        uint32_t gpu_idx_counter = 0;
        uint32_t npu_idx_counter = 0;

        for (size_t i = 0; i < raw_adapters.size(); ++i) {
            const auto& a = raw_adapters[i];
            auto close_handle = [&]() {
                if (a.hAdapter != 0) {
                    D3DKMT_CLOSEADAPTER ca{a.hAdapter};
                    d3dkmt.close_adapter(&ca);
                }
            };

            D3DKMT_ADAPTERTYPE at{};
            D3DKMT_QUERYADAPTERINFO qai{};
            qai.hAdapter = a.hAdapter;
            qai.Type = KMTQAITYPE_ADAPTERTYPE;
            qai.pPrivateDriverData = &at;
            qai.PrivateDriverDataSize = sizeof(at);
            bool is_npu = false;
            if (d3dkmt.query_info(&qai) == 0) {
                if (at.SoftwareDevice) {
                    close_handle();
                    continue;
                }
                is_npu = (at.ComputeOnly != 0 && at.RenderSupported == 0);
                if (!at.RenderSupported && !is_npu) {
                    close_handle();
                    continue;
                }
            }

            D3DKMT_ADAPTERREGISTRYINFO reg{};
            qai = {};
            qai.hAdapter = a.hAdapter;
            qai.Type = KMTQAITYPE_ADAPTERREGISTRYINFO;
            qai.pPrivateDriverData = &reg;
            qai.PrivateDriverDataSize = sizeof(reg);
            std::string adapter_name;
            if (d3dkmt.query_info(&qai) == 0) {
                adapter_name = win::wide_to_utf8(reg.AdapterString);
            }
            if (adapter_name.empty()) {
                close_handle();
                continue;
            }

            const uint64_t luid =
                (static_cast<uint64_t>(static_cast<uint32_t>(a.AdapterLuid.HighPart)) << 32) |
                static_cast<uint64_t>(a.AdapterLuid.LowPart);
            std::string name_low = win::to_lower_ascii(adapter_name);
            if (!seen_luids.insert(luid).second || !seen_names.insert(name_low).second) {
                close_handle();
                continue;
            }

            CachedGpuAdapter entry;
            entry.raw_luid = a.AdapterLuid;
            entry.h_adapter = a.hAdapter;
            entry.is_amd = !is_npu && (name_low.find("amd") != std::string::npos ||
                                       name_low.find("radeon") != std::string::npos ||
                                       name_low.find("ati ") != std::string::npos);
            entry.is_intel_igpu = !is_npu && (name_low.find("intel") != std::string::npos &&
                                              name_low.find("arc") == std::string::npos);
            entry.state.is_npu = is_npu;
            entry.state.index = is_npu ? npu_idx_counter++ : gpu_idx_counter++;
            entry.state.luid = luid;
            entry.state.name = std::move(adapter_name);
            entry.state.directx_version = is_npu ? "MCDM / DirectML" : "DirectX 12";

            D3DKMT_SEGMENTSIZEINFO ssi{};
            qai = {};
            qai.hAdapter = a.hAdapter;
            qai.Type = KMTQAITYPE_GETSEGMENTSIZE;
            qai.pPrivateDriverData = &ssi;
            qai.PrivateDriverDataSize = sizeof(ssi);
            if (d3dkmt.query_info(&qai) == 0) {
                entry.state.dedicated_total_bytes = static_cast<uint64_t>(ssi.DedicatedVideoMemorySize);
                entry.state.shared_total_bytes = static_cast<uint64_t>(ssi.SharedSystemMemorySize);
            }

            auto ddit = driver_info.find(name_low);
            if (ddit == driver_info.end()) {
                for (const auto& [k, v] : driver_info) {
                    if (name_low.find(k) != std::string::npos || k.find(name_low) != std::string::npos) {
                        ddit = driver_info.find(k);
                        break;
                    }
                }
            }
            if (ddit != driver_info.end()) {
                entry.state.driver_date = ddit->second.driver_date;
                entry.state.driver_version = ddit->second.driver_version;
            }
            auto plit = pci_locations.find(name_low);
            if (plit == pci_locations.end()) {
                for (const auto& [k, v] : pci_locations) {
                    if (name_low.find(k) != std::string::npos || k.find(name_low) != std::string::npos) {
                        plit = pci_locations.find(k);
                        break;
                    }
                }
            }
            if (plit != pci_locations.end()) {
                entry.state.physical_location = plit->second;
            }

            D3DKMT_QUERYSTATISTICS qs{};
            qs.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
            qs.AdapterLuid = entry.raw_luid;
            if (d3dkmt.query_stats(&qs) == 0) {
                const uint32_t node_count = std::min<uint32_t>(qs.QueryResult.AdapterInformation.NodeCount, 64u);
                entry.segment_count = std::min<uint32_t>(qs.QueryResult.AdapterInformation.NbSegments, 64u);
                entry.segment_is_aperture.assign(entry.segment_count, 0u);
                for (uint32_t s = 0; s < entry.segment_count; ++s) {
                    D3DKMT_QUERYSTATISTICS sq{};
                    sq.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
                    sq.AdapterLuid = entry.raw_luid;
                    sq.QuerySegment.SegmentId = s;
                    if (d3dkmt.query_stats(&sq) == 0) {
                        const auto& seg = sq.QueryResult.SegmentInformation;
                        bool is_shared = (seg.Aperture != 0);
#if defined(DXGKDDI_INTERFACE_VERSION_WDDM2_9) && (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
                        if (seg.SegmentProperties.SystemMemory != 0 &&
                            seg.SegmentProperties.PopulatedByReservedDDRByFirmware == 0) {
                            is_shared = true;
                        }
#endif
                        entry.segment_is_aperture[s] = is_shared ? 1u : 0u;
                    }
                }
                for (uint32_t n = 0; n < node_count; ++n) {
                    GpuNodeInfo ni;
                    ni.node_ordinal = n;
                    ni.engine_name = (n == 0) ? "3D" : ("Engine " + std::to_string(n));
                    D3DKMT_NODEMETADATA nm{};
                    nm.NodeOrdinalAndAdapterIndex = n;
                    qai = {};
                    qai.hAdapter = a.hAdapter;
                    qai.Type = KMTQAITYPE_NODEMETADATA;
                    qai.pPrivateDriverData = &nm;
                    qai.PrivateDriverDataSize = sizeof(nm);
                    if (d3dkmt.query_info(&qai) == 0) {
                        ni.engine_name = map_dxgk_engine_name(nm.NodeData.EngineType, nm.NodeData.FriendlyName);
                        if (ni.engine_name == "3D" && entry.core_node_ordinal == 0) {
                            entry.core_node_ordinal = n;
                        }
                    }
                    D3DKMT_QUERYSTATISTICS nq{};
                    nq.Type = D3DKMT_QUERYSTATISTICS_NODE;
                    nq.AdapterLuid = entry.raw_luid;
                    nq.QueryNode.NodeId = n;
                    if (d3dkmt.query_stats(&nq) == 0) {
                        ni.prev_running_100ns = static_cast<uint64_t>(nq.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart);
                        ni.has_prev = true;
                    }
                    entry.nodes.push_back(std::move(ni));
                }
            }

            gpu_adapters.push_back(std::move(entry));
        }

        // Probe DirectX Feature Level once in background init thread (then release DXGI/D3D12)
        if (!gpu_adapters.empty()) {
            std::vector<LUID> gpu_luids;
            gpu_luids.reserve(gpu_adapters.size());
            for (const auto& g : gpu_adapters) {
                if (!g.state.is_npu) gpu_luids.push_back(g.raw_luid);
            }
            auto dx_map = query_gpu_directx_versions(gpu_luids);
            for (auto& g : gpu_adapters) {
                if (g.state.is_npu) continue;
                const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(g.raw_luid.HighPart)) << 32) |
                                     static_cast<uint64_t>(g.raw_luid.LowPart);
                auto it = dx_map.find(key);
                if (it != dx_map.end() && !it->second.empty()) {
                    g.state.directx_version = it->second;
                }
            }
        }

        last_gpu_sample_100ns = win::now_filetime_100ns();
    }

    void sample_cpu(uint32_t proc_count, uint32_t thread_count, uint32_t handle_count) {
        cpu_state.process_count = proc_count;
        cpu_state.thread_count = thread_count;
        cpu_state.handle_count = handle_count;
        cpu_state.uptime_seconds = ::GetTickCount64() / 1000ULL;
        if (hw_ready.load(std::memory_order_acquire)) {
            emi_power.sample();
            if (emi_power.last_pkg_watts >= 0.0) {
                cpu_state.power_watts = emi_power.last_pkg_watts;
            }
        }

        std::vector<KtmProcessorPowerInfo> pwr(cpu_state.logical_processors);
        if (::CallNtPowerInformation(ProcessorInformation, nullptr, 0, pwr.data(),
                                     static_cast<ULONG>(pwr.size() * sizeof(KtmProcessorPowerInfo))) == 0) {
            double max_mhz = 0.0;
            double cur_mhz = 0.0;
            for (const auto& p : pwr) {
                if (p.MaxMhz > max_mhz) max_mhz = static_cast<double>(p.MaxMhz);
                cur_mhz += static_cast<double>(p.CurrentMhz);
            }
            cpu_state.base_speed_ghz = max_mhz / 1000.0;
            cpu_state.current_speed_ghz = (cur_mhz / static_cast<double>(pwr.size())) / 1000.0;
        }

        auto nt_query = get_nt_query_sys_info();
        if (!nt_query) return;

        constexpr ULONG kSystemProcessorPerformanceInformation = 8;
        std::vector<KtmProcessorPerfInfo> curr(cpu_state.logical_processors);
        std::size_t filled_count = 0;

        using NtQuerySystemInformationExFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
        static const auto nt_query_ex = []() -> NtQuerySystemInformationExFn {
            HMODULE hnt = ::GetModuleHandleW(L"ntdll.dll");
            return hnt ? reinterpret_cast<NtQuerySystemInformationExFn>(
                             ::GetProcAddress(hnt, "NtQuerySystemInformationEx"))
                       : nullptr;
        }();

        const WORD grp_count = ::GetActiveProcessorGroupCount();
        if (grp_count > 1 && nt_query_ex) {
            for (WORD g = 0; g < grp_count && filled_count < curr.size(); ++g) {
                const DWORD g_procs = ::GetActiveProcessorCount(g);
                if (g_procs == 0) continue;
                const std::size_t want = std::min<std::size_t>(g_procs, curr.size() - filled_count);
                USHORT grp_id = g;
                ULONG g_ret = 0;
                if (nt_query_ex(kSystemProcessorPerformanceInformation, &grp_id, sizeof(grp_id),
                                curr.data() + filled_count,
                                static_cast<ULONG>(want * sizeof(KtmProcessorPerfInfo)), &g_ret) >= 0) {
                    const std::size_t got = std::min<std::size_t>(want, g_ret / sizeof(KtmProcessorPerfInfo));
                    filled_count += got;
                }
            }
        }
        if (filled_count == 0) {
            ULONG ret_len = 0;
            if (nt_query(kSystemProcessorPerformanceInformation, curr.data(),
                         static_cast<ULONG>(curr.size() * sizeof(KtmProcessorPerfInfo)), &ret_len) < 0) {
                return;
            }
            filled_count = std::min<std::size_t>(curr.size(), ret_len / sizeof(KtmProcessorPerfInfo));
            if (filled_count == 0) return;
        }

        if (prev_cpu_times.size() == curr.size()) {
            double sum_total = 0.0;
            double sum_kernel = 0.0;
            for (std::size_t i = 0; i < filled_count; ++i) {
                const uint64_t d_idle = static_cast<uint64_t>(curr[i].IdleTime.QuadPart - prev_cpu_times[i].IdleTime.QuadPart);
                const uint64_t d_kern = static_cast<uint64_t>(curr[i].KernelTime.QuadPart - prev_cpu_times[i].KernelTime.QuadPart);
                const uint64_t d_user = static_cast<uint64_t>(curr[i].UserTime.QuadPart - prev_cpu_times[i].UserTime.QuadPart);
                const uint64_t d_total = d_kern + d_user;
                const uint64_t d_busy = (d_total > d_idle) ? (d_total - d_idle) : 0;
                const uint64_t d_kern_only = (d_kern > d_idle) ? (d_kern - d_idle) : 0;

                double core_pct = (d_total > 0) ? (static_cast<double>(d_busy) * 100.0 / static_cast<double>(d_total)) : 0.0;
                double kern_pct = (d_total > 0) ? (static_cast<double>(d_kern_only) * 100.0 / static_cast<double>(d_total)) : 0.0;
                core_pct = std::clamp(core_pct, 0.0, 100.0);
                kern_pct = std::clamp(kern_pct, 0.0, 100.0);

                cpu_state.per_core_utilization[i] = core_pct;
                cpu_state.per_core_history[i].push(static_cast<float>(core_pct));
                if (i < cpu_state.per_core_kernel_history.size()) {
                    cpu_state.per_core_kernel_history[i].push(static_cast<float>(kern_pct));
                }
                sum_total += core_pct;
                sum_kernel += kern_pct;
            }
            cpu_state.total_utilization = sum_total / static_cast<double>(filled_count);
            cpu_state.kernel_utilization = sum_kernel / static_cast<double>(filled_count);
        }

        cpu_state.total_history.push(static_cast<float>(cpu_state.total_utilization));
        cpu_state.kernel_history.push(static_cast<float>(cpu_state.kernel_utilization));
        prev_cpu_times = std::move(curr);
    }

    void sample_memory() {
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (::GlobalMemoryStatusEx(&ms)) {
            mem_state.total_physical_bytes = ms.ullTotalPhys;
            mem_state.available_bytes = ms.ullAvailPhys;
            mem_state.in_use_bytes = (ms.ullTotalPhys >= ms.ullAvailPhys)
                                         ? (ms.ullTotalPhys - ms.ullAvailPhys)
                                         : 0;
            mem_state.utilization_percent = (ms.ullTotalPhys > 0)
                                                ? (static_cast<double>(mem_state.in_use_bytes) * 100.0 /
                                                   static_cast<double>(ms.ullTotalPhys))
                                                : 0.0;
        }

        PERFORMANCE_INFORMATION pi{};
        pi.cb = sizeof(pi);
        if (::GetPerformanceInfo(&pi, sizeof(pi))) {
            const uint64_t page = static_cast<uint64_t>(pi.PageSize);
            mem_state.committed_bytes = static_cast<uint64_t>(pi.CommitTotal) * page;
            mem_state.commit_limit_bytes = static_cast<uint64_t>(pi.CommitLimit) * page;
            mem_state.cached_bytes = static_cast<uint64_t>(pi.SystemCache) * page;
            mem_state.paged_pool_bytes = static_cast<uint64_t>(pi.KernelPaged) * page;
            mem_state.non_paged_pool_bytes = static_cast<uint64_t>(pi.KernelNonpaged) * page;
            mem_state.standby_bytes = mem_state.cached_bytes;
            mem_state.free_bytes = (mem_state.available_bytes > mem_state.standby_bytes)
                                       ? (mem_state.available_bytes - mem_state.standby_bytes)
                                       : 0;

            struct KtmSystemMemoryListInfo {
                ULONG_PTR ZeroPageCount;
                ULONG_PTR FreePageCount;
                ULONG_PTR ModifiedPageCount;
                ULONG_PTR ModifiedNoWritePageCount;
                ULONG_PTR BadPageCount;
                ULONG_PTR PageCountByPriority[8];
                ULONG_PTR RepurposedPagesByPriority[8];
                ULONG_PTR ModifiedPageCountPageFile;
            };
            if (auto ntqsi = get_nt_query_sys_info()) {
                KtmSystemMemoryListInfo mli{};
                ULONG ret_len = 0;
                if (ntqsi(80 /*SystemMemoryListInformation*/, &mli, sizeof(mli), &ret_len) == 0) {
                    uint64_t standby_pages = 0;
                    for (int pr = 0; pr < 8; ++pr) {
                        standby_pages += static_cast<uint64_t>(mli.PageCountByPriority[pr]);
                    }
                    mem_state.standby_bytes = standby_pages * page;
                    mem_state.modified_bytes =
                        (static_cast<uint64_t>(mli.ModifiedPageCount) +
                         static_cast<uint64_t>(mli.ModifiedNoWritePageCount)) * page;
                    mem_state.free_bytes =
                        (static_cast<uint64_t>(mli.ZeroPageCount) +
                         static_cast<uint64_t>(mli.FreePageCount)) * page;
                }
            }
        }

        if (installed_phys_bytes > mem_state.total_physical_bytes) {
            mem_state.hardware_reserved_bytes = installed_phys_bytes - mem_state.total_physical_bytes;
        }

        mem_state.history.push(static_cast<float>(mem_state.utilization_percent));
    }

    void sample_disks_and_gpus(
        std::unordered_map<uint32_t, ProcessGpuUsage>& out_gpu_by_pid,
        const std::vector<uint32_t>* known_pids = nullptr) {
        out_gpu_by_pid.clear();
        apply_async_disk_hotplug();
        std::unordered_map<uint32_t, double> cached_temps;
        {
            std::lock_guard<std::mutex> lk(slow_result_mutex);
            cached_temps = async_disk_temps;
        }

        // ---- Disks (Zero-PDH IOCTL_DISK_PERFORMANCE, < 0.3ms!) ----
        for (auto& [idx, cd] : disk_states) {
            auto& d = cd.state;
            wchar_t path[64]{};
            std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", idx);
            HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                DISK_PERFORMANCE curr{};
                DWORD br = 0;
                if (::DeviceIoControl(h, IOCTL_DISK_PERFORMANCE, nullptr, 0, &curr, sizeof(curr), &br, nullptr)) {
                    if (cd.has_prev && curr.QueryTime.QuadPart > cd.prev_perf.QueryTime.QuadPart) {
                        const double dt_100ns = static_cast<double>(curr.QueryTime.QuadPart - cd.prev_perf.QueryTime.QuadPart);
                        const double dt_sec = dt_100ns / 1e7;
                        const double d_read = static_cast<double>(std::max<LONGLONG>(0, curr.BytesRead.QuadPart - cd.prev_perf.BytesRead.QuadPart));
                        const double d_write = static_cast<double>(std::max<LONGLONG>(0, curr.BytesWritten.QuadPart - cd.prev_perf.BytesWritten.QuadPart));
                        const double d_idle = static_cast<double>(std::max<LONGLONG>(0, curr.IdleTime.QuadPart - cd.prev_perf.IdleTime.QuadPart));
                        const double d_rt = static_cast<double>(std::max<LONGLONG>(0, curr.ReadTime.QuadPart - cd.prev_perf.ReadTime.QuadPart));
                        const double d_wt = static_cast<double>(std::max<LONGLONG>(0, curr.WriteTime.QuadPart - cd.prev_perf.WriteTime.QuadPart));
                        const uint64_t d_ops =
                            static_cast<uint64_t>(std::max<LONG>(0, static_cast<LONG>(curr.ReadCount - cd.prev_perf.ReadCount))) +
                            static_cast<uint64_t>(std::max<LONG>(0, static_cast<LONG>(curr.WriteCount - cd.prev_perf.WriteCount)));

                        d.read_bytes_per_sec = (dt_sec > 0.0) ? (d_read / dt_sec) : 0.0;
                        d.write_bytes_per_sec = (dt_sec > 0.0) ? (d_write / dt_sec) : 0.0;
                        const double busy_ratio = std::clamp(1.0 - (d_idle / dt_100ns), 0.0, 1.0);
                        d.active_time_percent = busy_ratio * 100.0;
                        d.avg_response_time_ms = (d_ops > 0) ? ((d_rt + d_wt) / 10000.0 / static_cast<double>(d_ops)) : 0.0;
                    }
                    cd.prev_perf = curr;
                    cd.has_prev = true;
                }
                ::CloseHandle(h);
            }
            d.active_history.push(static_cast<float>(d.active_time_percent));
            d.throughput_history.push(static_cast<float>((d.read_bytes_per_sec + d.write_bytes_per_sec) / 1024.0));
            d.read_kbps_history.push(static_cast<float>(d.read_bytes_per_sec / 1024.0));
            d.write_kbps_history.push(static_cast<float>(d.write_bytes_per_sec / 1024.0));
            if (auto tit = cached_temps.find(idx); tit != cached_temps.end() && tit->second >= 0.0) {
                d.temperature_c = tit->second;
            }
        }

        // ---- GPUs (100% Pure gdi32.dll WDDM D3DKMT: zero DXGI, zero D3D11/WARP, zero PDH, zero NVML!) ----
        const uint64_t now_100ns = win::now_filetime_100ns();
        const uint64_t dt_100ns = (last_gpu_sample_100ns > 0 && now_100ns > last_gpu_sample_100ns)
                                      ? (now_100ns - last_gpu_sample_100ns)
                                      : 0;
        last_gpu_sample_100ns = now_100ns;

        // Open handles once for per-process D3DKMT GPU statistics (reuse known_pids when supplied)
        std::vector<std::pair<uint32_t, HANDLE>> proc_handles;
        if (d3dkmt.ready() && !gpu_adapters.empty()) {
            if (known_pids && !known_pids->empty()) {
                proc_handles.reserve(known_pids->size());
                for (uint32_t pid : *known_pids) {
                    if (pid <= 4) continue;
                    HANDLE hp = ::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
                    if (hp) {
                        proc_handles.emplace_back(pid, hp);
                    }
                }
            } else {
                HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snap != INVALID_HANDLE_VALUE) {
                    PROCESSENTRY32W pe{};
                    pe.dwSize = sizeof(pe);
                    if (::Process32FirstW(snap, &pe)) {
                        do {
                            if (pe.th32ProcessID <= 4) continue;
                            HANDLE hp = ::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
                            if (hp) {
                                proc_handles.emplace_back(pe.th32ProcessID, hp);
                            }
                        } while (::Process32NextW(snap, &pe));
                    }
                    ::CloseHandle(snap);
                }
            }
        }

        std::unordered_map<uint32_t, std::unordered_map<std::string, double>> pid_eng_sums;

        for (auto& g : gpu_adapters) {
            if (!d3dkmt.ready()) continue;

            // 1. Live VRAM usage via D3DKMT_QUERYSTATISTICS_SEGMENT
            uint64_t ded_used = 0;
            uint64_t shd_used = 0;
            for (uint32_t s = 0; s < g.segment_count; ++s) {
                D3DKMT_QUERYSTATISTICS sq{};
                sq.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
                sq.AdapterLuid = g.raw_luid;
                sq.QuerySegment.SegmentId = s;
                if (d3dkmt.query_stats(&sq) == 0) {
                    const auto& seg = sq.QueryResult.SegmentInformation;
                    const uint64_t bytes = static_cast<uint64_t>(seg.BytesCommitted);
                    bool is_shared = (s < g.segment_is_aperture.size()) ? (g.segment_is_aperture[s] != 0) : (seg.Aperture != 0);
                    if (is_shared) shd_used += bytes;
                    else ded_used += bytes;
                }
            }
            g.state.dedicated_used_bytes = ded_used;
            g.state.shared_used_bytes = shd_used;

            // 2. Live temperature / power / memory clock via KMTQAITYPE_ADAPTERPERFDATA
            bool has_wddm_power = false;
            if (g.h_adapter != 0) {
                D3DKMT_ADAPTER_PERFDATA perf{};
                perf.PhysicalAdapterIndex = 0;
                D3DKMT_QUERYADAPTERINFO qai{};
                qai.hAdapter = g.h_adapter;
                qai.Type = KMTQAITYPE_ADAPTERPERFDATA;
                qai.pPrivateDriverData = &perf;
                qai.PrivateDriverDataSize = sizeof(perf);
                if (d3dkmt.query_info(&qai) == 0) {
                    if (perf.Temperature > 0) {
                        g.state.temperature_c = static_cast<double>(perf.Temperature) / 10.0;
                    }
                    if (perf.Power > 0) {
                        // AMD Adrenalin WDDM drivers report whole watts (1 W units, e.g. 280 for 280 W)
                        // in D3DKMT_ADAPTER_PERFDATA::Power rather than 0.1 W; convert only when scaled.
                        if (g.is_amd) {
                            if (perf.Power > 10000u) {
                                g.state.power_watts = static_cast<double>(perf.Power) / 1000.0; // milliwatts
                            } else if (perf.Power > 1000u) {
                                g.state.power_watts = static_cast<double>(perf.Power) / 10.0;   // deci-watts
                            } else {
                                g.state.power_watts = static_cast<double>(perf.Power);          // whole watts
                            }
                        } else {
                            g.state.power_watts = static_cast<double>(perf.Power) / 10.0;
                        }
                        has_wddm_power = true;
                        if (g.state.power_source.empty()) {
                            g.state.power_source = KTMT("WDDM Kernel");
                        }
                    }
                    if (perf.MemoryFrequency > 0) {
                        g.state.mem_clock_mhz = static_cast<uint32_t>(perf.MemoryFrequency / 1000000ULL);
                    }
                }
                D3DKMT_NODE_PERFDATA node_perf{};
                node_perf.NodeOrdinal = g.core_node_ordinal;
                node_perf.PhysicalAdapterIndex = 0;
                qai = {};
                qai.hAdapter = g.h_adapter;
                qai.Type = KMTQAITYPE_NODEPERFDATA;
                qai.pPrivateDriverData = &node_perf;
                qai.PrivateDriverDataSize = sizeof(node_perf);
                if (d3dkmt.query_info(&qai) == 0) {
                    if (node_perf.Frequency > 0) {
                        g.state.core_clock_mhz = static_cast<uint32_t>(node_perf.Frequency / 1000000ULL);
                    }
                    if (node_perf.MaxFrequency > 0) {
                        g.state.max_core_clock_mhz = static_cast<uint32_t>(node_perf.MaxFrequency / 1000000ULL);
                    }
                }
            }
            // Fallback for Intel integrated GPUs (WDDM does not expose iGPU power; read RAPL PP1 via Windows EMI)
            if (g.is_intel_igpu && !has_wddm_power) {
                if (emi_power.last_igpu_watts >= 0.0) {
                    g.state.power_watts = emi_power.last_igpu_watts;
                    g.state.power_source = KTMT("Windows EMI (RAPL)");
                }
            }

            // 3. Global per-engine GPU utilization via D3DKMT_QUERYSTATISTICS_NODE
            std::unordered_map<std::string, double> eng_util;
            for (auto& node : g.nodes) {
                D3DKMT_QUERYSTATISTICS nq{};
                nq.Type = D3DKMT_QUERYSTATISTICS_NODE;
                nq.AdapterLuid = g.raw_luid;
                nq.QueryNode.NodeId = node.node_ordinal;
                double pct = 0.0;
                if (d3dkmt.query_stats(&nq) == 0) {
                    uint64_t cur = static_cast<uint64_t>(nq.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart);
                    if (node.has_prev && dt_100ns > 0 && cur >= node.prev_running_100ns) {
                        pct = std::clamp(static_cast<double>(cur - node.prev_running_100ns) * 100.0 /
                                             static_cast<double>(dt_100ns),
                                         0.0, 100.0);
                    }
                    node.prev_running_100ns = cur;
                    node.has_prev = true;
                }
                auto& slot = eng_util[node.engine_name];
                if (pct > slot) slot = pct;
            }

            // 4. Per-process GPU utilization & VRAM via D3DKMT_QUERYSTATISTICS_PROCESS / PROCESS_NODE / PROCESS_SEGMENT
            std::unordered_map<uint64_t, uint64_t> next_proc_node_rt;
            next_proc_node_rt.reserve(g.prev_proc_node_rt.size() + 32);
            uint64_t sum_proc_sys_shared = 0;
            uint64_t sum_proc_seg_shared = 0;
            for (const auto& [pid, hp] : proc_handles) {
                D3DKMT_QUERYSTATISTICS pcheck{};
                pcheck.Type = D3DKMT_QUERYSTATISTICS_PROCESS;
                pcheck.AdapterLuid = g.raw_luid;
                pcheck.hProcess = hp;
                if (d3dkmt.query_stats(&pcheck) != 0) {
                    continue; // Process does not use this GPU adapter
                }
                // Include implicit WDDM system-memory GPU allocations (crucial for UMA iGPUs like AMD Vega 5600H)
                const uint64_t proc_sys_bytes =
                    static_cast<uint64_t>(pcheck.QueryResult.ProcessInformation.SystemMemory.BytesAllocated);
                if (proc_sys_bytes > 0) {
                    out_gpu_by_pid[pid].shared_bytes += proc_sys_bytes;
                    sum_proc_sys_shared += proc_sys_bytes;
                }
                for (const auto& node : g.nodes) {
                    D3DKMT_QUERYSTATISTICS pnq{};
                    pnq.Type = D3DKMT_QUERYSTATISTICS_PROCESS_NODE;
                    pnq.AdapterLuid = g.raw_luid;
                    pnq.hProcess = hp;
                    pnq.QueryProcessNode.NodeId = node.node_ordinal;
                    if (d3dkmt.query_stats(&pnq) == 0) {
                        const uint64_t cur = static_cast<uint64_t>(pnq.QueryResult.ProcessNodeInformation.RunningTime.QuadPart);
                        if (cur > 0) {
                            const uint64_t key = (static_cast<uint64_t>(pid) << 16) | node.node_ordinal;
                            next_proc_node_rt[key] = cur;
                            auto prev_it = g.prev_proc_node_rt.find(key);
                            if (prev_it != g.prev_proc_node_rt.end() && dt_100ns > 0 && cur > prev_it->second) {
                                const double pct = std::clamp(
                                    static_cast<double>(cur - prev_it->second) * 100.0 / static_cast<double>(dt_100ns),
                                    0.0, 100.0);
                                if (pct > 0.0) {
                                    // Task Manager format: "GPU 0 - 3D" / "NPU 0 - ..."
                                    const char* dev_prefix = g.state.is_npu ? "NPU " : "GPU ";
                                    pid_eng_sums[pid][std::string(dev_prefix) + std::to_string(g.state.index) +
                                                       " - " + node.engine_name] += pct;
                                }
                            }
                        }
                    }
                }
                for (uint32_t s = 0; s < g.segment_count; ++s) {
                    D3DKMT_QUERYSTATISTICS psq{};
                    psq.Type = D3DKMT_QUERYSTATISTICS_PROCESS_SEGMENT;
                    psq.AdapterLuid = g.raw_luid;
                    psq.hProcess = hp;
                    psq.QueryProcessSegment.SegmentId = s;
                    if (d3dkmt.query_stats(&psq) == 0) {
                        const uint64_t bytes = static_cast<uint64_t>(psq.QueryResult.ProcessSegmentInformation.BytesCommitted);
                        if (bytes > 0) {
                            auto& pentry = out_gpu_by_pid[pid];
                            if (s < g.segment_is_aperture.size() && g.segment_is_aperture[s]) {
                                pentry.shared_bytes += bytes;
                                sum_proc_seg_shared += bytes;
                            } else {
                                pentry.dedicated_bytes += bytes;
                            }
                        }
                    }
                }
            }
            // Align adapter shared GPU memory with Windows Task Manager when UMA iGPU uses implicit system memory
            if (sum_proc_sys_shared > 0) {
                uint64_t combined_shared = std::max(g.state.shared_used_bytes,
                                                    sum_proc_seg_shared + sum_proc_sys_shared);
                if (g.state.shared_total_bytes > 0 && combined_shared > g.state.shared_total_bytes) {
                    combined_shared = g.state.shared_total_bytes;
                }
                g.state.shared_used_bytes = combined_shared;
            }
            g.prev_proc_node_rt = std::move(next_proc_node_rt);

            auto& gpu = g.state;
            double max_eng = 0.0;
            for (auto& e : gpu.engines) {
                e.utilization_percent = 0.0;
            }
            for (const auto& [ename, eval] : eng_util) {
                double clamped = std::clamp(eval, 0.0, 100.0);
                if (clamped > max_eng) max_eng = clamped;
                auto found = std::find_if(gpu.engines.begin(), gpu.engines.end(),
                                          [&](const GpuEngineUsage& u) { return u.name == ename; });
                if (found != gpu.engines.end()) {
                    found->utilization_percent = clamped;
                } else {
                    GpuEngineUsage u;
                    u.name = ename;
                    u.utilization_percent = clamped;
                    gpu.engines.push_back(std::move(u));
                }
            }
            for (auto& e : gpu.engines) {
                e.history.push(static_cast<float>(e.utilization_percent));
            }
            gpu.overall_utilization = max_eng;
            gpu.overall_history.push(static_cast<float>(gpu.overall_utilization));
            float ded_pct = (gpu.dedicated_total_bytes > 0)
                ? static_cast<float>((static_cast<double>(gpu.dedicated_used_bytes) / static_cast<double>(gpu.dedicated_total_bytes)) * 100.0)
                : 0.0f;
            float shd_pct = (gpu.shared_total_bytes > 0)
                ? static_cast<float>((static_cast<double>(gpu.shared_used_bytes) / static_cast<double>(gpu.shared_total_bytes)) * 100.0)
                : 0.0f;
            gpu.dedicated_mem_history.push(std::clamp(ded_pct, 0.0f, 100.0f));
            gpu.shared_mem_history.push(std::clamp(shd_pct, 0.0f, 100.0f));
        }

        for (const auto& [pid, hp] : proc_handles) {
            ::CloseHandle(hp);
        }

        for (const auto& [pid, emap] : pid_eng_sums) {
            auto& entry = out_gpu_by_pid[pid];
            double best_val = 0.0;
            std::string best_eng;
            for (const auto& [ename, eval] : emap) {
                const double clamped = std::clamp(eval, 0.0, 100.0);
                if (clamped > best_val) {
                    best_val = clamped;
                    best_eng = ename;
                }
            }
            entry.gpu_percent = best_val;
            if (!best_eng.empty()) {
                entry.top_engine = std::move(best_eng);
            }
        }
    }

    std::unordered_map<std::string, WlanConnectionInfo> query_wlan_info() {
        std::unordered_map<std::string, WlanConnectionInfo> out;
        if (!wlan_handle || !wlan_api.ready()) return out;

        PWLAN_INTERFACE_INFO_LIST if_list = nullptr;
        if (wlan_api.enum_interfaces(wlan_handle, nullptr, &if_list) != ERROR_SUCCESS || !if_list) {
            return out;
        }
        for (DWORD i = 0; i < if_list->dwNumberOfItems; ++i) {
            const auto& iface = if_list->InterfaceInfo[i];
            if (iface.isState != wlan_interface_state_connected) continue;
            DWORD data_size = 0;
            PWLAN_CONNECTION_ATTRIBUTES conn = nullptr;
            if (wlan_api.query_interface(wlan_handle, &iface.InterfaceGuid, wlan_intf_opcode_current_connection,
                                         nullptr, &data_size, reinterpret_cast<PVOID*>(&conn), nullptr) == ERROR_SUCCESS &&
                conn) {
                WlanConnectionInfo info;
                const auto& ssid = conn->wlanAssociationAttributes.dot11Ssid;
                if (ssid.uSSIDLength > 0 && ssid.uSSIDLength <= DOT11_SSID_MAX_LENGTH) {
                    info.ssid.assign(reinterpret_cast<const char*>(ssid.ucSSID), ssid.uSSIDLength);
                }
                info.signal_quality = conn->wlanAssociationAttributes.wlanSignalQuality;
                switch (static_cast<int>(conn->wlanAssociationAttributes.dot11PhyType)) {
                    case 4:  info.phy_type = "802.11a"; break;
                    case 5:  info.phy_type = "802.11b"; break;
                    case 6:  info.phy_type = "802.11g"; break;
                    case 7:  info.phy_type = "802.11n"; break;
                    case 8:  info.phy_type = "802.11ac"; break;
                    case 9:  info.phy_type = "802.11ad"; break;
                    case 10: info.phy_type = "802.11ax"; break;
                    case 11: info.phy_type = "802.11be"; break;
                    default: info.phy_type = "Wi-Fi"; break;
                }
                out.emplace(guid_to_key(iface.InterfaceGuid), std::move(info));
                wlan_api.free_memory(conn);
            }
        }
        wlan_api.free_memory(if_list);
        return out;
    }

    void export_networks(std::vector<NetworkAdapterPerformance>& out) const {
        out.clear();
        out.reserve(net_states.size());
        for (const auto& [luid, n] : net_states) {
            out.push_back(n);
        }
        std::sort(out.begin(), out.end(), [](const NetworkAdapterPerformance& a, const NetworkAdapterPerformance& b) {
            if (a.connected != b.connected) return a.connected > b.connected;
            if (a.name != b.name) return a.name < b.name;
            return a.luid < b.luid;
        });
    }

    void sample_networks(bool fast_only = false) {
        const uint64_t now_ms = win::now_monotonic_ms();
        if (last_net_meta_ms == 0 || (!fast_only && (now_ms - last_net_meta_ms) >= 3000)) {
            std::unordered_map<uint64_t, std::pair<std::string, std::string>> luid_ips;
            ULONG addr_buf_len = 64 * 1024;
            std::vector<uint8_t> addr_buf(addr_buf_len);
            ULONG gaa_ret = ERROR_BUFFER_OVERFLOW;
            for (int attempt = 0; attempt < 3; ++attempt) {
                gaa_ret = ::GetAdaptersAddresses(
                    AF_UNSPEC,
                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                    nullptr,
                    reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addr_buf.data()),
                    &addr_buf_len);
                if (gaa_ret == ERROR_BUFFER_OVERFLOW && addr_buf_len > 0) {
                    addr_buf.resize(addr_buf_len);
                    continue;
                }
                break;
            }
            if (gaa_ret == ERROR_SUCCESS) {
                for (auto* aa = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addr_buf.data()); aa; aa = aa->Next) {
                    if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK || aa->IfType == IF_TYPE_TUNNEL) {
                        continue;
                    }
                    uint64_t luid = aa->Luid.Value;
                    auto& ips = luid_ips[luid];
                    std::string link_local_v6;
                    for (auto* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
                        if (!ua->Address.lpSockaddr) continue;
                        if (ua->Address.lpSockaddr->sa_family == AF_INET && ips.first.empty()) {
                            ips.first = format_adapter_ip(ua->Address);
                        } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                            std::string v6 = format_adapter_ip(ua->Address);
                            if (v6.empty()) continue;
                            if (v6.rfind("fe80:", 0) == 0 || v6.rfind("FE80:", 0) == 0) {
                                if (link_local_v6.empty()) link_local_v6 = std::move(v6);
                            } else if (ips.second.empty()) {
                                ips.second = std::move(v6);
                            }
                        }
                    }
                    if (ips.second.empty() && !link_local_v6.empty()) {
                        ips.second = std::move(link_local_v6);
                    }
                }
            }
            cached_luid_ips = std::move(luid_ips);
            if (!fast_only && hw_ready.load(std::memory_order_acquire)) {
                cached_wlan_map = query_wlan_info();
            }
            last_net_meta_ms = now_ms;
        }

        const auto& luid_ips = cached_luid_ips;
        const auto& wlan_map = cached_wlan_map;

        PMIB_IF_TABLE2 table = nullptr;
        if (::GetIfTable2(&table) != NO_ERROR || !table) {
            return;
        }

        std::unordered_map<uint64_t, bool> seen_luids;
        seen_luids.reserve(luid_ips.size() + 8);

        const bool ip_table_available = !luid_ips.empty();
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto& row = table->Table[i];
            const uint64_t luid = row.InterfaceLuid.Value;
            auto ip_it = luid_ips.find(luid);

            PerformanceCollector::NetworkInterfaceFilterInput filter_in{};
            filter_in.filter_interface = (row.InterfaceAndOperStatusFlags.FilterInterface != 0);
            filter_in.hardware_interface = (row.InterfaceAndOperStatusFlags.HardwareInterface != 0);
            filter_in.endpoint_interface = (row.InterfaceAndOperStatusFlags.EndPointInterface != 0);
            filter_in.if_type = row.Type;
            filter_in.oper_status = static_cast<uint32_t>(row.OperStatus);
            filter_in.ip_table_available = ip_table_available;
            filter_in.in_ip_table = (ip_it != luid_ips.end());
            if (!PerformanceCollector::should_include_network_interface(filter_in)) {
                continue;
            }

            seen_luids[luid] = true;
            auto& net = net_states[luid];
            net.luid = luid;
            net.name = win::wide_to_utf8(row.Alias);
            net.description = win::wide_to_utf8(row.Description);
            if (row.Type == IF_TYPE_IEEE80211) {
                net.connection_type = "Wi-Fi";
            } else if (row.Type == IF_TYPE_ETHERNET_CSMACD) {
                net.connection_type = "Ethernet";
            } else if (row.Type == IF_TYPE_PPP) {
                net.connection_type = "PPP";
            } else if (row.Type == IF_TYPE_WWANPP || row.Type == IF_TYPE_WWANPP2) {
                net.connection_type = "Cellular";
            } else {
                net.connection_type = "Virtual";
            }
            uint64_t link_speed = row.TransmitLinkSpeed;
            if (link_speed == UINT64_MAX) {
                link_speed = (row.ReceiveLinkSpeed != UINT64_MAX) ? row.ReceiveLinkSpeed : 0;
            }
            net.link_speed_bps = link_speed;
            net.connected = (row.OperStatus == IfOperStatusUp);
            net.is_virtual = (row.InterfaceAndOperStatusFlags.HardwareInterface == 0);

            if (ip_it != luid_ips.end()) {
                net.ipv4_address = ip_it->second.first;
                net.ipv6_address = ip_it->second.second;
            } else {
                net.ipv4_address.clear();
                net.ipv6_address.clear();
            }

            if (row.Type == IF_TYPE_IEEE80211) {
                auto wit = wlan_map.find(guid_to_key(row.InterfaceGuid));
                if (wit != wlan_map.end()) {
                    net.ssid = wit->second.ssid;
                    net.signal_strength = wit->second.signal_quality;
                    if (!wit->second.phy_type.empty()) {
                        net.connection_type = wit->second.phy_type;
                    }
                } else {
                    net.ssid.clear();
                    net.signal_strength = 0;
                }
            }

            auto prev_it = prev_net_bytes.find(luid);
            if (prev_it != prev_net_bytes.end() && now_ms > prev_it->second.time_ms) {
                double dt = static_cast<double>(now_ms - prev_it->second.time_ms) / 1000.0;
                uint64_t d_in = (row.InOctets >= prev_it->second.in_octets)
                                    ? (row.InOctets - prev_it->second.in_octets)
                                    : 0;
                uint64_t d_out = (row.OutOctets >= prev_it->second.out_octets)
                                     ? (row.OutOctets - prev_it->second.out_octets)
                                     : 0;
                net.recv_bps = (static_cast<double>(d_in) * 8.0) / dt;
                net.send_bps = (static_cast<double>(d_out) * 8.0) / dt;
            }
            prev_net_bytes[luid] = PrevNetBytes{row.InOctets, row.OutOctets, now_ms};
            net.recv_kbps_history.push(static_cast<float>(net.recv_bps / 1000.0));
            net.send_kbps_history.push(static_cast<float>(net.send_bps / 1000.0));
        }

        for (auto it = net_states.begin(); it != net_states.end(); ) {
            if (seen_luids.find(it->first) == seen_luids.end()) {
                prev_net_bytes.erase(it->first);
                it = net_states.erase(it);
            } else {
                ++it;
            }
        }

        ::FreeMibTable(table);
    }

    void sample_bluetooth(bool /*force_refresh*/ = false) {
        {
            std::lock_guard<std::mutex> lk(slow_result_mutex);
            if (async_bt_valid) {
                bt_state.present = async_bt_state.present;
                bt_state.radio_on = async_bt_state.radio_on;
                bt_state.connectable = async_bt_state.connectable;
                bt_state.discoverable = async_bt_state.discoverable;
                bt_state.radio_name = async_bt_state.radio_name;
                bt_state.radio_address = async_bt_state.radio_address;
                bt_state.manufacturer = async_bt_state.manufacturer;
                bt_state.devices = async_bt_state.devices;
                bt_state.connected_count = async_bt_state.connected_count;
                bt_state.paired_count = async_bt_state.paired_count;
            }
        }
        if (bt_state.present) {
            bt_state.connected_history.push(static_cast<float>(bt_state.connected_count));
        }
    }

    void probe_bluetooth_snapshot(BluetoothPerformance& out_bt) {
        bt_api.init();
        if (!bt_api.ready()) {
            out_bt.present = false;
            return;
        }

        BLUETOOTH_FIND_RADIO_PARAMS rparams{};
        rparams.dwSize = sizeof(rparams);
        HANDLE h_radio = nullptr;
        HBLUETOOTH_RADIO_FIND h_find = bt_api.find_first_radio(&rparams, &h_radio);
        if (!h_find || !h_radio) {
            out_bt.present = false;
            out_bt.radio_on = false;
            out_bt.devices.clear();
            out_bt.connected_count = 0;
            out_bt.paired_count = 0;
            return;
        }

        out_bt.present = true;
        out_bt.radio_on = true;
        out_bt.connectable = bt_api.is_connectable ? (bt_api.is_connectable(h_radio) != FALSE) : false;
        out_bt.discoverable = bt_api.is_discoverable ? (bt_api.is_discoverable(h_radio) != FALSE) : false;

        BLUETOOTH_RADIO_INFO rinfo{};
        rinfo.dwSize = sizeof(rinfo);
        if (bt_api.get_radio_info(h_radio, &rinfo) == ERROR_SUCCESS) {
            out_bt.radio_name = win::wide_to_utf8(rinfo.szName);
            out_bt.radio_address = format_bt_address(rinfo.address);
            out_bt.manufacturer = bt_manufacturer_name(rinfo.manufacturer);
        }

        std::unordered_map<std::string, BtPnpExtra> pnp_map;
        collect_bt_pnp_map(pnp_map);

        std::unordered_map<std::string, BluetoothDeviceInfo> dev_map;

        BLUETOOTH_DEVICE_SEARCH_PARAMS dparams{};
        dparams.dwSize = sizeof(dparams);
        dparams.fReturnAuthenticated = TRUE;
        dparams.fReturnRemembered = TRUE;
        dparams.fReturnConnected = TRUE;
        dparams.fReturnUnknown = FALSE;
        dparams.fIssueInquiry = FALSE;
        dparams.cTimeoutMultiplier = 0;
        dparams.hRadio = h_radio;

        BLUETOOTH_DEVICE_INFO dinfo{};
        dinfo.dwSize = sizeof(dinfo);
        HBLUETOOTH_DEVICE_FIND df = bt_api.find_first_device(&dparams, &dinfo);
        if (df) {
            do {
                BluetoothDeviceInfo item;
                item.address = format_bt_address(dinfo.Address);
                item.name = win::wide_to_utf8(dinfo.szName);
                if (item.name.empty()) item.name = item.address;
                item.category = bt_class_to_category(dinfo.ulClassofDevice);
                item.connected = (dinfo.fConnected != FALSE);
                item.paired = (dinfo.fRemembered != FALSE || dinfo.fAuthenticated != FALSE);

                auto pit = pnp_map.find(item.address);
                if (pit != pnp_map.end()) {
                    item.battery_percent = pit->second.battery_percent;
                    item.is_ble = pit->second.is_ble;
                    if (pit->second.connected) item.connected = true;
                }
                dev_map[item.address] = std::move(item);
            } while (bt_api.find_next_device(df, &dinfo));
            bt_api.find_device_close(df);
        }

        // Add BLE-only devices present in PnP (BTHLE) that Classic enumeration doesn't list
        for (const auto& [addr, extra] : pnp_map) {
            if (!extra.is_ble) continue;
            if (dev_map.find(addr) != dev_map.end()) continue;
            if (extra.name.empty()) continue;
            BluetoothDeviceInfo item;
            item.address = addr;
            item.name = extra.name;
            item.category = "BLE";
            item.connected = extra.connected;
            item.paired = true;
            item.is_ble = true;
            item.battery_percent = extra.battery_percent;
            dev_map[addr] = std::move(item);
        }

        ::CloseHandle(h_radio);
        bt_api.find_radio_close(h_find);

        out_bt.devices.clear();
        out_bt.devices.reserve(dev_map.size());
        uint32_t conn_cnt = 0;
        for (auto& [addr, d] : dev_map) {
            if (d.connected) ++conn_cnt;
            out_bt.devices.push_back(std::move(d));
        }
        std::sort(out_bt.devices.begin(), out_bt.devices.end(),
                  [](const BluetoothDeviceInfo& a, const BluetoothDeviceInfo& b) {
                      if (a.connected != b.connected) return a.connected > b.connected;
                      const bool ab = (a.battery_percent >= 0);
                      const bool bb = (b.battery_percent >= 0);
                      if (ab != bb) return ab > bb;
                      return a.name < b.name;
                  });
        out_bt.connected_count = conn_cnt;
        out_bt.paired_count = static_cast<uint32_t>(out_bt.devices.size());
    }
};

PerformanceCollector::PerformanceCollector() : impl_(std::make_unique<Impl>()) {}
PerformanceCollector::~PerformanceCollector() = default;

void PerformanceCollector::start_hardware_init_async(std::function<void()> on_ready) {
    impl_->start_hardware_init_async(std::move(on_ready));
}

bool PerformanceCollector::is_hardware_ready() const noexcept {
    return impl_->hw_ready.load(std::memory_order_acquire);
}

void PerformanceCollector::collect(
    PerformanceSnapshot& out_perf,
    uint32_t process_count,
    uint32_t thread_count,
    uint32_t handle_count,
    std::unordered_map<uint32_t, ProcessGpuUsage>& out_gpu_by_pid,
    const std::vector<uint32_t>* known_pids) {
    impl_->ensure_hardware_ready();
    impl_->sample_cpu(process_count, thread_count, handle_count);
    impl_->sample_disks_and_gpus(out_gpu_by_pid, known_pids);
    impl_->sample_memory();
    impl_->sample_networks(false);
    impl_->sample_bluetooth(false);

    const uint64_t now_ms = win::now_monotonic_ms();
    SYSTEM_POWER_STATUS sps{};
    const bool has_sps = ::GetSystemPowerStatus(&sps) != FALSE;
    const bool ac_now = has_sps && (sps.ACLineStatus == 1);
    const bool chg_now = has_sps && ((sps.BatteryFlag & 8) != 0);
    const bool need_ec = (impl_->last_battery_ec_ms == 0) ||
                         (now_ms - impl_->last_battery_ec_ms >= 3000) ||
                         (ac_now != impl_->prev_bat_ac) ||
                         (chg_now != impl_->prev_bat_charging);
    sample_battery_state(impl_->battery_state, impl_->battery_dev_path, need_ec);
    if (need_ec) {
        impl_->last_battery_ec_ms = now_ms;
        impl_->prev_bat_ac = ac_now;
        impl_->prev_bat_charging = chg_now;
    }

    out_perf.cpu = impl_->cpu_state;
    out_perf.memory = impl_->mem_state;
    out_perf.battery = impl_->battery_state;
    out_perf.bluetooth = impl_->bt_state;

    out_perf.disks.clear();
    out_perf.disks.reserve(impl_->disk_states.size());
    for (const auto& [idx, cd] : impl_->disk_states) {
        out_perf.disks.push_back(cd.state);
    }

    impl_->export_networks(out_perf.networks);

    out_perf.gpus.clear();
    out_perf.npus.clear();
    for (const auto& g : impl_->gpu_adapters) {
        if (g.state.is_npu) {
            out_perf.npus.push_back(g.state);
        } else {
            out_perf.gpus.push_back(g.state);
        }
    }
}

void PerformanceCollector::collect_fast_initial(
    PerformanceSnapshot& out_perf,
    uint32_t process_count,
    uint32_t thread_count,
    uint32_t handle_count) {
    impl_->sample_cpu(process_count, thread_count, handle_count);
    impl_->sample_memory();
    impl_->sample_networks(true);
    sample_battery_state(impl_->battery_state, {}, false);

    out_perf.cpu = impl_->cpu_state;
    out_perf.memory = impl_->mem_state;
    out_perf.battery = impl_->battery_state;
    out_perf.bluetooth = impl_->bt_state;

    impl_->export_networks(out_perf.networks);
}

void PerformanceCollector::collect_light(
    PerformanceSnapshot& out_perf,
    uint32_t process_count,
    uint32_t thread_count,
    uint32_t handle_count) {
    impl_->sample_cpu(process_count, thread_count, handle_count);
    impl_->sample_memory();
    impl_->sample_networks(true);

    out_perf.cpu = impl_->cpu_state;
    out_perf.memory = impl_->mem_state;

    impl_->export_networks(out_perf.networks);
}

bool PerformanceCollector::should_include_network_interface(
    const NetworkInterfaceFilterInput& in) noexcept {
    if (in.filter_interface) {
        return false;
    }
    if (in.if_type == IF_TYPE_SOFTWARE_LOOPBACK || in.if_type == IF_TYPE_TUNNEL) {
        return false;
    }
    if (in.oper_status == static_cast<uint32_t>(IfOperStatusNotPresent)) {
        return false;
    }

    const bool is_up = (in.oper_status == static_cast<uint32_t>(IfOperStatusUp));
    const bool is_physical_media =
        (in.if_type == IF_TYPE_ETHERNET_CSMACD || in.if_type == IF_TYPE_IEEE80211);

    if (!in.ip_table_available) {
        return (in.hardware_interface || in.endpoint_interface) && is_physical_media;
    }

    if (in.in_ip_table) {
        return in.hardware_interface || in.endpoint_interface || is_up;
    }

    // Physical Ethernet/Wi-Fi NICs bound to Hyper-V External Switch or bridges have TCP/IPv4 & IPv6
    // disabled, so GetAdaptersAddresses omits them even though GetIfTable2 still reports Up status,
    // link speed, and NDIS byte counters.
    return in.hardware_interface && is_physical_media && is_up;
}

} // namespace ktm
