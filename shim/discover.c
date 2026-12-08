/* Narrow x86 SetupAPI compatibility for the two importers of our WinUSB DLL.
 * All I/O (including presence checks) happens after DLL initialization. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <dbt.h>
#include <setupapi.h>
#include <stddef.h>
#include <string.h>
#include <wchar.h>

extern BOOL vpe_bridge_probe(void);
extern BOOL WINAPI vpe_cancel_io_ex(HANDLE, LPOVERLAPPED);

_Static_assert(sizeof(void *) == 4, "This service uses PE32");
_Static_assert(sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A) == 5, "x86 SetupAPI ABI");

static const GUID tobii = {0x85c0f97c,0xe2b1,0x422a,{0x92,0xa9,0x5f,0x96,0x07,0x2e,0x79,0xd8}};
static const GUID usb = {0xa5dcbf10,0x6530,0x11d2,{0x90,0x1f,0x00,0xc0,0x4f,0xb9,0x51,0xed}};
/* The service checks the lowercase prefix and reads the VID at byte 12.
 * Both interface queries identify the same physical tracker. */
#define TRACKER_PATH "\\\\?\\usb#vid_2104&pid_020f#vpebridge#{85c0f97c-e2b1-422a-92a9-5f96072e79d8}"
#define WIDEN_(s) L##s
#define WIDEN(s) WIDEN_(s)

#define ORIGINAL(api) static __typeof__(&api) original_##api
ORIGINAL(SetupDiGetClassDevsA);
ORIGINAL(SetupDiEnumDeviceInterfaces);
ORIGINAL(SetupDiGetDeviceInterfaceDetailA);
ORIGINAL(SetupDiDestroyDeviceInfoList);
ORIGINAL(CreateFileA);
#ifdef VPE_DISCOVERY
#include "observe.h"
#endif
ORIGINAL(CreateFileW);
ORIGINAL(CancelIoEx);
ORIGINAL(CloseHandle);
ORIGINAL(RegisterDeviceNotificationA);

static BOOL fail(DWORD error)
{
    SetLastError(error);
    return FALSE;
}

/* Only addresses in this private pool are our HDEVINFO values. Never inspect
 * the contents of an arbitrary system handle. The service uses one set at a
 * time. Reserved carries a generation to reject stale interface data. */
typedef struct {
    const GUID *guid;
    BOOL present;
    ULONG_PTR generation;
} DeviceSet;
static DeviceSet sets[64];
static ULONG_PTR next_generation;
static SRWLOCK sets_lock = SRWLOCK_INIT;

/* The service starts before HTC may have powered the EyeChip. It enumerates
 * both interfaces once, then waits for WM_DEVICECHANGE on a message-only
 * window. Wine cannot signal changes in the private libusb device set.
 * Post a rescan only on a presence transition. The window owns the timer,
 * so its destruction also stops polling, with no worker left at DLL exit. */
static volatile LONG tracker_present = -1;

static void CALLBACK check_presence(HWND window, UINT message, UINT_PTR timer, DWORD time)
{
    (void)message;
    (void)timer;
    (void)time;
    DWORD saved = GetLastError();
    LONG previous = InterlockedCompareExchange(&tracker_present, -1, -1);
    if (previous != -1) {
        LONG present = vpe_bridge_probe();
        if (present != previous &&
            PostMessageA(window, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0))
            InterlockedCompareExchange(&tracker_present, present, previous);
    }
    SetLastError(saved);
}

static HDEVNOTIFY WINAPI hook_RegisterDeviceNotificationA(HANDLE recipient, LPVOID filter, DWORD flags)
{
    HDEVNOTIFY result = original_RegisterDeviceNotificationA(recipient, filter, flags);
    DWORD saved = GetLastError();
    const DEV_BROADCAST_DEVICEINTERFACE_A *iface = filter;
    if (recipient && flags == DEVICE_NOTIFY_WINDOW_HANDLE && iface &&
        iface->dbcc_size >= sizeof(*iface) && iface->dbcc_devicetype == DBT_DEVTYP_DEVICEINTERFACE &&
        IsEqualGUID(&iface->dbcc_classguid, &tobii))
        SetTimer((HWND)recipient, (UINT_PTR)&tracker_present, 1000, check_presence);
    SetLastError(saved);
    return result;
}

static DeviceSet *owned_set(HDEVINFO handle)
{
    ULONG_PTR offset = (ULONG_PTR)handle - (ULONG_PTR)sets;
    if (offset >= sizeof(sets) || offset % sizeof(DeviceSet)) return NULL;
    return (DeviceSet *)handle;
}

static HDEVINFO WINAPI hook_SetupDiGetClassDevsA(const GUID *guid, PCSTR enumerator,
                                                HWND parent, DWORD flags)
{
    const GUID *match = NULL;
    DWORD saved = GetLastError();
    if (guid && !enumerator && flags == (DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)) {
        if (IsEqualGUID(guid, &tobii)) match = &tobii;
        else if (IsEqualGUID(guid, &usb)) match = &usb;
    }
    if (!match)
        return original_SetupDiGetClassDevsA(guid, enumerator, parent, flags);

    BOOL present = vpe_bridge_probe();
    InterlockedExchange(&tracker_present, present);
    DeviceSet *set = NULL;
    AcquireSRWLockExclusive(&sets_lock);
    for (size_t i = 0; i < ARRAYSIZE(sets); ++i) {
        if (sets[i].guid) continue;
        set = &sets[i];
        set->guid = match;
        set->present = present;
        set->generation = ++next_generation;
        break;
    }
    ReleaseSRWLockExclusive(&sets_lock);
    SetLastError(set ? saved : ERROR_NOT_ENOUGH_MEMORY);
    return set ? (HDEVINFO)set : INVALID_HANDLE_VALUE;
}

static BOOL WINAPI hook_SetupDiDestroyDeviceInfoList(HDEVINFO handle)
{
    DeviceSet *set = owned_set(handle);
    if (!set) return original_SetupDiDestroyDeviceInfoList(handle);
    DWORD saved = GetLastError();
    AcquireSRWLockExclusive(&sets_lock);
    BOOL valid = set->guid != NULL;
    set->guid = NULL;
    ReleaseSRWLockExclusive(&sets_lock);
    SetLastError(valid ? saved : ERROR_INVALID_HANDLE);
    return valid;
}

static DeviceSet snapshot(DeviceSet *set)
{
    DWORD saved = GetLastError();
    AcquireSRWLockShared(&sets_lock);
    DeviceSet copy = *set;
    ReleaseSRWLockShared(&sets_lock);
    SetLastError(saved);
    return copy;
}

static BOOL WINAPI hook_SetupDiEnumDeviceInterfaces(HDEVINFO handle, PSP_DEVINFO_DATA device,
                                                     const GUID *guid, DWORD index,
                                                     PSP_DEVICE_INTERFACE_DATA out)
{
    DeviceSet *set = owned_set(handle);
    if (!set) return original_SetupDiEnumDeviceInterfaces(handle, device, guid, index, out);
    DeviceSet current = snapshot(set);
    if (!current.guid) return fail(ERROR_INVALID_HANDLE);
    if (!guid || !out || out->cbSize != sizeof(*out) ||
        (device && (device->cbSize != sizeof(*device) || device->Reserved != current.generation)))
        return fail(ERROR_INVALID_PARAMETER);
    if (!current.present || index || !IsEqualGUID(guid, current.guid))
        return fail(ERROR_NO_MORE_ITEMS);
    out->InterfaceClassGuid = *current.guid;
    out->Flags = SPINT_ACTIVE;
    out->Reserved = current.generation;
    return TRUE;
}

static BOOL WINAPI hook_SetupDiGetDeviceInterfaceDetailA(HDEVINFO handle,
    PSP_DEVICE_INTERFACE_DATA iface, PSP_DEVICE_INTERFACE_DETAIL_DATA_A detail,
    DWORD capacity, PDWORD required, PSP_DEVINFO_DATA device)
{
    DeviceSet *set = owned_set(handle);
    if (!set) return original_SetupDiGetDeviceInterfaceDetailA(handle, iface, detail,
                                                               capacity, required, device);
    DeviceSet current = snapshot(set);
    if (!current.guid) return fail(ERROR_INVALID_HANDLE);
    if (!current.present || !iface || iface->cbSize != sizeof(*iface) ||
        iface->Reserved != current.generation || !IsEqualGUID(&iface->InterfaceClassGuid, current.guid) ||
        (device && device->cbSize != sizeof(*device)))
        return fail(ERROR_INVALID_PARAMETER);
    DWORD size = offsetof(SP_DEVICE_INTERFACE_DETAIL_DATA_A, DevicePath) + sizeof(TRACKER_PATH);
    if (required) *required = size;
    if (device) {
        memset(&device->ClassGuid, 0, sizeof(device->ClassGuid));
        device->DevInst = 1;
        device->Reserved = current.generation;
    }
    if (!detail || capacity < size) return fail(ERROR_INSUFFICIENT_BUFFER);
    if (detail->cbSize != sizeof(*detail)) return fail(ERROR_INVALID_USER_BUFFER);
    memcpy(detail->DevicePath, TRACKER_PATH, sizeof(TRACKER_PATH));
    return TRUE;
}

typedef struct DeviceFile {
    HANDLE event;
    BOOL closing;
    struct DeviceFile *next;
} DeviceFile;
static DeviceFile *files;
static SRWLOCK files_lock = SRWLOCK_INIT;

static DeviceFile *find_file(HANDLE file)
{
    for (DeviceFile *f = files; f; f = f->next)
        if (f->event == file) return f;
    return NULL;
}

BOOL vpe_is_device_file(HANDLE file)
{
    DWORD saved = GetLastError();
    AcquireSRWLockShared(&files_lock);
    DeviceFile *f = find_file(file);
    BOOL valid = f && !f->closing;
    ReleaseSRWLockShared(&files_lock);
    SetLastError(saved);
    return valid;
}

/* WinUsb_Initialize retains its own reference for OVERLAPPED without hEvent. */
BOOL vpe_duplicate_device_file(HANDLE file, HANDLE *copy)
{
    if (!copy) return fail(ERROR_INVALID_PARAMETER);
    DWORD saved = GetLastError();
    AcquireSRWLockShared(&files_lock);
    DeviceFile *f = find_file(file);
    BOOL ok = f && !f->closing;
    DWORD error = ERROR_INVALID_HANDLE;
    if (ok) {
        ok = DuplicateHandle(GetCurrentProcess(), file, GetCurrentProcess(), copy,
                             0, FALSE, DUPLICATE_SAME_ACCESS);
        error = GetLastError();
    }
    ReleaseSRWLockShared(&files_lock);
    SetLastError(ok ? saved : error);
    return ok;
}

static HANDLE open_device(DWORD disposition, DWORD saved)
{
    if (disposition != OPEN_EXISTING || !vpe_bridge_probe()) {
        SetLastError(disposition != OPEN_EXISTING ? ERROR_INVALID_PARAMETER : ERROR_DEVICE_NOT_CONNECTED);
        return INVALID_HANDLE_VALUE;
    }
    DeviceFile *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
    if (!f) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    f->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!f->event) {
        DWORD error = GetLastError();
        HeapFree(GetProcessHeap(), 0, f);
        SetLastError(error);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE result = f->event;
    AcquireSRWLockExclusive(&files_lock);
    f->next = files;
    files = f;
    ReleaseSRWLockExclusive(&files_lock);
    SetLastError(saved);
    return result;
}

static HANDLE WINAPI hook_CreateFileA(LPCSTR path, DWORD access, DWORD share,
    LPSECURITY_ATTRIBUTES sa, DWORD disposition, DWORD flags, HANDLE template_file)
{
    DWORD saved = GetLastError();
    if (path && !_stricmp(path, TRACKER_PATH)) return open_device(disposition, saved);
    SetLastError(saved);
    return original_CreateFileA(path, access, share, sa, disposition, flags, template_file);
}

static HANDLE WINAPI hook_CreateFileW(LPCWSTR path, DWORD access, DWORD share,
    LPSECURITY_ATTRIBUTES sa, DWORD disposition, DWORD flags, HANDLE template_file)
{
    DWORD saved = GetLastError();
    if (path && !_wcsicmp(path, WIDEN(TRACKER_PATH))) return open_device(disposition, saved);
    SetLastError(saved);
    return original_CreateFileW(path, access, share, sa, disposition, flags, template_file);
}

static BOOL WINAPI hook_CancelIoEx(HANDLE file, LPOVERLAPPED ov)
{
    DWORD saved = GetLastError();
    AcquireSRWLockShared(&files_lock);
    DeviceFile *f = find_file(file);
    if (!f) {
        ReleaseSRWLockShared(&files_lock);
        SetLastError(saved);
        return original_CancelIoEx(file, ov);
    }
    SetLastError(saved);
    BOOL ok = f->closing ? fail(ERROR_INVALID_HANDLE) : vpe_cancel_io_ex(file, ov);
    DWORD error = GetLastError();
    ReleaseSRWLockShared(&files_lock);
    SetLastError(ok ? saved : error);
    return ok;
}

static BOOL WINAPI hook_CloseHandle(HANDLE file)
{
    DWORD saved = GetLastError();
    AcquireSRWLockExclusive(&files_lock);
    DeviceFile *f = find_file(file);
    if (!f) {
        ReleaseSRWLockExclusive(&files_lock);
        SetLastError(saved);
        return original_CloseHandle(file);
    }
    if (f->closing) {
        ReleaseSRWLockExclusive(&files_lock);
        return fail(ERROR_INVALID_HANDLE);
    }
    f->closing = TRUE;
    ReleaseSRWLockExclusive(&files_lock);
    vpe_cancel_io_ex(file, NULL);
    AcquireSRWLockExclusive(&files_lock);
    BOOL ok = original_CloseHandle(file);
    DWORD error = GetLastError();
    if (ok) {
        DeviceFile **link = &files;
        while (*link != f) link = &(*link)->next;
        *link = f->next;
    } else f->closing = FALSE;
    ReleaseSRWLockExclusive(&files_lock);
    if (ok) HeapFree(GetProcessHeap(), 0, f);
    SetLastError(ok ? saved : error);
    return ok;
}

/* Only PE32 static imports of the approved main image are considered.
 * Never rewrite Wine's DLLs or resolve/load a new dependency in DllMain. */
typedef struct {
    const char *dll, *name;
    void *original;
    ULONG_PTR replacement;
} Import;
#define REPLACE(dll, api) {dll, #api, &original_##api, (ULONG_PTR)hook_##api}
static const Import hooks[] = {
    REPLACE("setupapi.dll", SetupDiGetClassDevsA),
    REPLACE("setupapi.dll", SetupDiEnumDeviceInterfaces),
    REPLACE("setupapi.dll", SetupDiGetDeviceInterfaceDetailA),
    REPLACE("setupapi.dll", SetupDiDestroyDeviceInfoList),
    REPLACE("kernel32.dll", CreateFileA),
#ifdef VPE_DISCOVERY
    REPLACE("kernel32.dll", CreateNamedPipeA),
#endif
    REPLACE("kernel32.dll", CreateFileW),
    REPLACE("kernel32.dll", CancelIoEx),
    REPLACE("user32.dll", RegisterDeviceNotificationA),
    REPLACE("kernel32.dll", CloseHandle)
};

static BOOL install_hooks(HINSTANCE self)
{
    WCHAR path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return FALSE;
    WCHAR *name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    if (_wcsicmp(name, L"platform_runtime_VR4U2P2_service.exe") &&
        _wcsicmp(name, L"vpe-probe.exe")) return TRUE;

    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return FALSE;
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return FALSE;
    /* The host holds function pointers for its lifetime. Pin before the first
     * write, so a later FreeLibrary cannot leave dangling IAT entries. */
    HMODULE pinned;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCWSTR)self, &pinned)) return FALSE;
    IMAGE_IMPORT_DESCRIPTOR *desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress);
    for (DWORD d = 0; d < dir.Size / sizeof(*desc) && desc[d].Name; ++d) {
        const char *dll = (const char *)(base + desc[d].Name);
        if (_stricmp(dll, "setupapi.dll") && _stricmp(dll, "kernel32.dll") &&
            _stricmp(dll, "user32.dll")) continue;
        if (!desc[d].OriginalFirstThunk || !desc[d].FirstThunk) continue;
        IMAGE_THUNK_DATA32 *names = (IMAGE_THUNK_DATA32 *)(base + desc[d].OriginalFirstThunk);
        IMAGE_THUNK_DATA32 *iat = (IMAGE_THUNK_DATA32 *)(base + desc[d].FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *symbol = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            for (size_t i = 0; i < ARRAYSIZE(hooks); ++i) {
                const Import *hook = &hooks[i];
                if (strcmp(hook->name, (const char *)symbol->Name) || _stricmp(hook->dll, dll)) continue;
                DWORD old, unused;
                DWORD *slot = &iat->u1.Function;
                if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) return FALSE;
                memcpy(hook->original, slot, sizeof(*slot));
                *slot = hook->replacement;
                if (!VirtualProtect(slot, sizeof(*slot), old, &unused)) return FALSE;
                break;
            }
        }
    }
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DWORD saved = GetLastError();
    BOOL ok = install_hooks(self);
    SetLastError(saved);
    return ok;
}
