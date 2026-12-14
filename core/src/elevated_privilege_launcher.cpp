#include "ktm/elevated_privilege_launcher.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <strsafe.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ktm {
namespace {

// ---------------------------------------------------------------------------
// Minimal PEB / loader structures.  Names are prefixed so they never collide
// with the Windows SDK definitions.  Layouts follow the reference CMSTPLUA
// masquerade technique and are valid for both x86 and x64 via natural alignment.
// ---------------------------------------------------------------------------

struct KtmUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
};

struct KtmCurDir {
    KtmUnicodeString DosPath;
    HANDLE Handle;
};

struct KtmProcessParameters {
    ULONG MaximumLength;
    ULONG Length;
    ULONG Flags;
    ULONG DebugFlags;
    HANDLE ConsoleHandle;
    ULONG ConsoleFlags;
    HANDLE StandardInput;
    HANDLE StandardOutput;
    HANDLE StandardError;
    KtmCurDir CurrentDirectory;
    KtmUnicodeString DllPath;
    KtmUnicodeString ImagePathName;
    KtmUnicodeString CommandLine;
    // Remaining fields are intentionally omitted: only the strings above are read.
};

struct KtmPebLdrData {
    ULONG Length;
    BOOLEAN Initialized;
    HANDLE SsHandle;
    LIST_ENTRY InLoadOrderModuleList;
    LIST_ENTRY InMemoryOrderModuleList;
    LIST_ENTRY InInitializationOrderModuleList;
    // Remaining fields omitted.
};

struct KtmLdrEntry {
    LIST_ENTRY InLoadOrderLinks;
    LIST_ENTRY InMemoryOrderLinks;
    union {
        LIST_ENTRY InInitializationOrderLinks;
        LIST_ENTRY InProgressLinks;
    };
    PVOID DllBase;
    PVOID EntryPoint;
    ULONG SizeOfImage;
    KtmUnicodeString FullDllName;
    KtmUnicodeString BaseDllName;
    // Remaining fields omitted.
};

struct KtmPeb {
    BOOLEAN InheritedAddressSpace;
    BOOLEAN ReadImageFileExecOptions;
    BOOLEAN BeingDebugged;
    BOOLEAN BitField;
    HANDLE Mutant;
    PVOID ImageBaseAddress;
    KtmPebLdrData* Ldr;
    KtmProcessParameters* ProcessParameters;
    PVOID SubSystemData;
    PVOID ProcessHeap;
    PVOID FastPebLock;
    // Remaining fields omitted.
};

struct KtmTebMin {
    PVOID ExceptionList;
    PVOID StackBase;
    PVOID StackLimit;
    PVOID SubSystemTib;
    union {
        PVOID FiberData;
        ULONG Version;
    };
    PVOID ArbitraryUserPointer;
    KtmTebMin* Self;
    PVOID EnvironmentPointer;
    struct {
        PVOID UniqueProcess;
        PVOID UniqueThread;
    } ClientId;
    PVOID ActiveRpcHandle;
    PVOID ThreadLocalStoragePointer;
    KtmPeb* ProcessEnvironmentBlock;
};

KtmPeb* current_peb() noexcept {
    return reinterpret_cast<KtmTebMin*>(NtCurrentTeb())->ProcessEnvironmentBlock;
}

void init_unicode_string(KtmUnicodeString& dst, const wchar_t* src) noexcept {
    dst.Buffer = const_cast<wchar_t*>(src);
    dst.Length = static_cast<USHORT>(::wcslen(src) * sizeof(wchar_t));
    dst.MaximumLength = static_cast<USHORT>(dst.Length + sizeof(wchar_t));
}

// ---------------------------------------------------------------------------
// ntdll imports (undocumented APIs resolved at runtime)
// ---------------------------------------------------------------------------

using RtlCriticalSectionFn = void (NTAPI*)(PVOID);
using LdrEnumCallback = void (NTAPI*)(KtmLdrEntry*, PVOID, BOOLEAN*);
using LdrEnumModulesFn = LONG (NTAPI*)(ULONG, LdrEnumCallback, PVOID);

template <typename Fn>
Fn ntdll_export(const char* name) noexcept {
    static HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return reinterpret_cast<Fn>(::GetProcAddress(ntdll, name));
}

// ---------------------------------------------------------------------------
// One-shot PEB masquerade.
//
// The reference CMSTPLUA exploit masquerades the process permanently and never
// restores it, because the process exits immediately after the elevated launch.
// We deliberately follow that behaviour: this code only ever runs inside the
// short-lived --ktm-elevate-bootstrap helper spawned at startup. Restoring the
// PEB on function exit would race with AppInfo's cross-process PEB read (which
// is not guaranteed to finish before CoGetObject returns) and was the reason
// the old in-UI-thread path intermittently fell back to a UAC prompt.
// ---------------------------------------------------------------------------

constexpr const wchar_t kExplorerPath[] = L"C:\\windows\\explorer.exe";
constexpr const wchar_t kExplorerBase[] = L"explorer.exe";

struct LdrContext {
    PVOID image_base = nullptr;
    bool found = false;
};

void NTAPI ldr_callback(KtmLdrEntry* entry, PVOID context, BOOLEAN* stop) noexcept {
    auto* ctx = static_cast<LdrContext*>(context);
    if (entry->DllBase != ctx->image_base) {
        *stop = FALSE;
        return;
    }
    init_unicode_string(entry->FullDllName, kExplorerPath);
    init_unicode_string(entry->BaseDllName, kExplorerBase);
    ctx->found = true;
    *stop = TRUE;
}

void masquerade_peb_as_explorer() noexcept {
    KtmPeb* peb = current_peb();
    if (!peb || !peb->ProcessParameters) {
        return;
    }

    auto enter = ntdll_export<RtlCriticalSectionFn>("RtlEnterCriticalSection");
    auto leave = ntdll_export<RtlCriticalSectionFn>("RtlLeaveCriticalSection");
    auto enum_modules = ntdll_export<LdrEnumModulesFn>("LdrEnumerateLoadedModules");
    if (!enter || !leave) {
        return;
    }

    enter(peb->FastPebLock);
    init_unicode_string(peb->ProcessParameters->ImagePathName, kExplorerPath);
    init_unicode_string(peb->ProcessParameters->CommandLine, kExplorerPath);
    leave(peb->FastPebLock);

    if (enum_modules) {
        LdrContext ctx;
        ctx.image_base = peb->ImageBaseAddress;
        enum_modules(0, &ldr_callback, &ctx);
    }
}

// ---------------------------------------------------------------------------
// ICMLuaUtil (CMSTPLUA) COM interface, documented vtable layout.
// ---------------------------------------------------------------------------

struct ICMLuaUtil;

struct ICMLuaUtilVtbl {
    HRESULT (STDMETHODCALLTYPE* QueryInterface)(ICMLuaUtil*, REFIID, void**);
    ULONG   (STDMETHODCALLTYPE* AddRef)(ICMLuaUtil*);
    ULONG   (STDMETHODCALLTYPE* Release)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method1)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method2)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method3)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method4)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method5)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method6)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* ShellExec)(
        ICMLuaUtil*, LPCWSTR lpFile, LPCWSTR lpParameters, LPCWSTR lpDirectory,
        ULONG fMask, ULONG nShow);
    HRESULT (STDMETHODCALLTYPE* SetRegistryStringValue)(
        ICMLuaUtil*, HKEY, LPCWSTR, LPCWSTR, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE* Method9)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method10)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method11)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method12)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method13)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method14)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method15)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method16)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method17)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method18)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method19)(ICMLuaUtil*);
    HRESULT (STDMETHODCALLTYPE* Method20)(ICMLuaUtil*);
};

struct ICMLuaUtil {
    ICMLuaUtilVtbl* lpVtbl;
};

Status hresult_status(const char* action, HRESULT hr) noexcept {
    return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr),
                         std::string(action) + ": " + win::format_win32_error(static_cast<DWORD>(hr)));
}

HRESULT create_elevated_cmlua(ICMLuaUtil** out) noexcept {
    CLSID clsid{};
    IID iid{};
    HRESULT hr = ::CLSIDFromString(L"{3E5FC7F9-9A51-4367-9063-A120244FBEC7}", &clsid);
    if (FAILED(hr)) return hr;
    hr = ::IIDFromString(L"{6EDD6D74-C007-4E75-B76A-E5740995E24C}", &iid);
    if (FAILED(hr)) return hr;

    WCHAR clsid_text[64]{};
    if (!::StringFromGUID2(clsid, clsid_text, ARRAYSIZE(clsid_text))) return E_FAIL;

    WCHAR moniker[300]{};
    hr = ::StringCchPrintfW(moniker, ARRAYSIZE(moniker),
                            L"Elevation:Administrator!new:%s", clsid_text);
    if (FAILED(hr)) return hr;

    BIND_OPTS3 bo{};
    bo.cbStruct = sizeof(bo);
    bo.dwClassContext = CLSCTX_LOCAL_SERVER;
    bo.hwnd = nullptr;
    return ::CoGetObject(moniker, &bo, iid, reinterpret_cast<void**>(out));
}

// Runs a ShellExec through an auto-elevated ICMLuaUtil object. The PEB is
// masqueraded once and intentionally never restored: this function only runs in
// the disposable bootstrap process, which exits right after the launch.
Status invoke_elevated_shellexec(const std::wstring& file, const std::wstring& params) {
    if (file.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Command is empty");
    }

    // Masquerade BEFORE any COM work, exactly like the reference main.cpp does
    // (supMasqueradeProcess() precedes CoInitialize()).
    masquerade_peb_as_explorer();

    const HRESULT co_hr = ::CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool should_uninit = (co_hr == S_OK);

    ICMLuaUtil* util = nullptr;
    const HRESULT hr = create_elevated_cmlua(&util);
    Status result;
    if (FAILED(hr) || !util) {
        result = FAILED(hr) ? hresult_status("CoGetObject(ICMLuaUtil)", hr)
                            : hresult_status("CoGetObject(ICMLuaUtil)", E_NOINTERFACE);
    } else {
        const HRESULT exec_hr = util->lpVtbl->ShellExec(
            util, file.c_str(), params.empty() ? nullptr : params.c_str(),
            nullptr, 0, SW_SHOWNORMAL);
        util->lpVtbl->Release(util);
        result = SUCCEEDED(exec_hr) ? Status::success()
                                    : hresult_status("ICMLuaUtil::ShellExec", exec_hr);
    }

    if (should_uninit) {
        ::CoUninitialize();
    }
    return result;
}

// ---------------------------------------------------------------------------
// Base64 helpers for the elevated helper relay command line (no CRT/iostream
// dependencies, allocation failures surface as exceptions disabled by config).
// ---------------------------------------------------------------------------

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int base64_value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string base64_encode(const unsigned char* data, size_t size) {
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= size) {
        const uint32_t block = (static_cast<uint32_t>(data[i]) << 16) |
                               (static_cast<uint32_t>(data[i + 1]) << 8) |
                               static_cast<uint32_t>(data[i + 2]);
        out.push_back(kBase64Alphabet[(block >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(block >> 12) & 0x3F]);
        out.push_back(kBase64Alphabet[(block >> 6) & 0x3F]);
        out.push_back(kBase64Alphabet[block & 0x3F]);
        i += 3;
    }
    const size_t rem = size - i;
    if (rem == 1) {
        const uint32_t block = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kBase64Alphabet[(block >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(block >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const uint32_t block = (static_cast<uint32_t>(data[i]) << 16) |
                               (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kBase64Alphabet[(block >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(block >> 12) & 0x3F]);
        out.push_back(kBase64Alphabet[(block >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::vector<unsigned char> base64_decode(const std::string& input) {
    std::vector<unsigned char> out;
    out.reserve(input.size() * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (char c : input) {
        if (c == '=') break;
        const int v = base64_value(c);
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

std::wstring encode_wide_arg(const std::wstring& value) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(value.data());
    return win::utf8_to_wide(base64_encode(bytes, value.size() * sizeof(wchar_t)));
}

std::wstring decode_wide_arg(const std::string& value) {
    const auto bytes = base64_decode(value);
    if (bytes.empty() || bytes.size() % sizeof(wchar_t) != 0) {
        return {};
    }
    return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data()),
                        bytes.size() / sizeof(wchar_t));
}

constexpr const char kHelperSwitch[] = "--ktm-elevated-helper";
constexpr const char kBootstrapSwitch[] = "--ktm-elevate-bootstrap";

// Spawn a clean, hidden copy of this executable carrying the elevation request.
// The child performs the CMSTPLUA activation at startup, before any UI / D3D /
// Shell COM initialisation, which is the only reliably silent context on
// Windows 11 24H2+ / 26H2. This plain "open" launch never triggers UAC itself.
Status spawn_bootstrap(const std::wstring& file, const std::wstring& args,
                       RunPrivilegeLevel level) {
    std::vector<wchar_t> exe(MAX_PATH * 4, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (len == 0 || len >= exe.size()) {
        return Status::error(ErrorCode::SystemError, ::GetLastError(),
                             "GetModuleFileNameW failed");
    }

    std::wstring params;
    params.reserve(128 + file.size() * 2 + args.size() * 2);
    params += L"--ktm-elevate-bootstrap ";
    params += std::to_wstring(static_cast<int>(level));
    params += L" ";
    params += encode_wide_arg(file);
    if (!args.empty()) {
        params += L" ";
        params += encode_wide_arg(args);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = exe.data();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!::ShellExecuteExW(&sei)) {
        return Status::error(ErrorCode::SystemError, ::GetLastError(),
                             "ShellExecuteExW(bootstrap)");
    }
    return Status::success();
}

Status launch_relayed(const std::wstring& file, const std::wstring& args,
                      RunPrivilegeLevel level) {
    std::vector<wchar_t> exe(MAX_PATH * 4, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (len == 0 || len >= exe.size()) {
        return Status::error(ErrorCode::SystemError, ::GetLastError(),
                             "GetModuleFileNameW failed");
    }

    std::wstring params;
    params.reserve(128 + file.size() * 2 + args.size() * 2);
    params += L"--ktm-elevated-helper ";
    params += std::to_wstring(static_cast<int>(level));
    params += L" ";
    params += encode_wide_arg(file);
    if (!args.empty()) {
        params += L" ";
        params += encode_wide_arg(args);
    }
    return invoke_elevated_shellexec(exe.data(), params);
}

void split_shell_command(const std::wstring& raw, std::wstring& out_file,
                         std::wstring& out_params) {
    out_file = raw;
    out_params.clear();
    while (!out_file.empty() && out_file.front() == L' ') out_file.erase(out_file.begin());
    if (out_file.empty()) return;

    if (out_file.front() == L'"') {
        const auto end = out_file.find(L'"', 1);
        if (end != std::wstring::npos) {
            out_params = out_file.substr(end + 1);
            while (!out_params.empty() && out_params.front() == L' ') out_params.erase(out_params.begin());
            out_file = out_file.substr(1, end - 1);
        }
        return;
    }
    if (::GetFileAttributesW(out_file.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    const auto sp = out_file.find(L' ');
    if (sp != std::wstring::npos) {
        out_params = out_file.substr(sp + 1);
        while (!out_params.empty() && out_params.front() == L' ') out_params.erase(out_params.begin());
        out_file = out_file.substr(0, sp);
    }
}

} // namespace

void ElevatedPrivilegeLauncher::install() noexcept {
    // In a normal (possibly long-lived UI) process, never touch CMSTPLUA
    // directly. Hand the request to a clean bootstrap child instead.
    SystemController::set_elevated_privilege_launcher(&spawn_bootstrap);
}

void ElevatedPrivilegeLauncher::install_bootstrap() noexcept {
    // Only the fresh bootstrap child registers the real CMSTPLUA launcher.
    SystemController::set_elevated_privilege_launcher(&ElevatedPrivilegeLauncher::launch);
}

void ElevatedPrivilegeLauncher::uninstall() noexcept {
    SystemController::set_elevated_privilege_launcher(nullptr);
}

bool ElevatedPrivilegeLauncher::handle_bootstrap(int argc, char** argv) {
    if (argc < 4 || argv == nullptr || std::strcmp(argv[1], kBootstrapSwitch) != 0) {
        return false;
    }

    const int raw_level = std::atoi(argv[2]);
    if (raw_level < static_cast<int>(RunPrivilegeLevel::Low) ||
        raw_level > static_cast<int>(RunPrivilegeLevel::TrustedInstaller)) {
        return false;
    }

    const std::wstring file = decode_wide_arg(argv[3]);
    const std::wstring args = (argc >= 5) ? decode_wide_arg(argv[4]) : std::wstring();
    if (file.empty()) {
        return false;
    }

    // We are the clean child at process startup: register the real launcher so
    // run_new_task routes to CMSTPLUA with the PEB already masqueraded. The
    // disguise is permanent because this process exits as soon as we return.
    install_bootstrap();
    const Status st = SystemController::run_new_task(
        win::wide_to_utf8(file), win::wide_to_utf8(args),
        static_cast<RunPrivilegeLevel>(raw_level));
    if (!st.ok()) {
        const std::string msg = "KTaskManager bootstrap elevation: " + st.message + "\r\n";
        ::OutputDebugStringA(msg.c_str());
    }
    return true;
}

Status ElevatedPrivilegeLauncher::launch(
    const std::wstring& file, const std::wstring& args, RunPrivilegeLevel level) {
    if (file.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Command is empty");
    }

    if (level == RunPrivilegeLevel::Administrator) {
        std::wstring exec_file;
        std::wstring exec_params;
        if (!args.empty()) {
            exec_file = file;
            while (!exec_file.empty() && exec_file.front() == L' ') exec_file.erase(exec_file.begin());
            if (exec_file.size() >= 2 && exec_file.front() == L'"' && exec_file.back() == L'"') {
                exec_file = exec_file.substr(1, exec_file.size() - 2);
            }
            exec_params = args;
        } else {
            split_shell_command(file, exec_file, exec_params);
        }
        return invoke_elevated_shellexec(exec_file, exec_params);
    }

    if (level == RunPrivilegeLevel::System || level == RunPrivilegeLevel::TrustedInstaller) {
        return launch_relayed(file, args, level);
    }

    // Low / Standard are not elevated paths; keep behavior identical to the
    // built-in dispatcher (this launcher should never be called for them).
    std::wstring exec_file;
    std::wstring exec_params;
    split_shell_command(file, exec_file, exec_params);
    if (exec_params.empty()) exec_params = args;
    return invoke_elevated_shellexec(exec_file, exec_params);
}

bool ElevatedPrivilegeLauncher::handle_elevated_helper(int argc, char** argv) {
    if (argc < 4 || argv == nullptr || std::strcmp(argv[1], kHelperSwitch) != 0) {
        return false;
    }

    const int raw_level = std::atoi(argv[2]);
    if (raw_level != static_cast<int>(RunPrivilegeLevel::System) &&
        raw_level != static_cast<int>(RunPrivilegeLevel::TrustedInstaller)) {
        return false;
    }

    const std::wstring file = decode_wide_arg(argv[3]);
    const std::wstring args = (argc >= 5) ? decode_wide_arg(argv[4]) : std::wstring();
    if (file.empty()) {
        return false;
    }

    // This is the elevated helper process: the launcher is deliberately NOT
    // installed here, so run_new_task resolves to the native winlogon /
    // TrustedInstaller token launch instead of recursing back into CMSTPLUA.
    const Status st = SystemController::run_new_task(
        win::wide_to_utf8(file), win::wide_to_utf8(args),
        static_cast<RunPrivilegeLevel>(raw_level));
    if (!st.ok()) {
        const std::string msg = "KTaskManager elevated helper: " + st.message + "\r\n";
        ::OutputDebugStringA(msg.c_str());
    }
    return true;
}

} // namespace ktm
