/* Read-only probe for the x64 HTC startup path. No feature reports are sent. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static int inspect(WCHAR *path)
{
    /* Avoid opening unrelated input devices. */
    CharLowerBuffW(path, (DWORD)wcslen(path));
    if (!wcsstr(path, L"vid_0bb4&pid_0309")) return 0;
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "HTC HID open failed (Windows error %lu).\n", GetLastError());
        return 0;
    }
    HIDD_ATTRIBUTES a = {.Size = sizeof(a)};
    PHIDP_PREPARSED_DATA data = NULL;
    HIDP_CAPS caps = {0};
    WCHAR product[128] = {0}, serial[128] = {0};
    int usable = 0;
    if (HidD_GetAttributes(h, &a) && a.VendorID == 0x0bb4 && a.ProductID == 0x0309 &&
        HidD_GetPreparsedData(h, &data) && HidP_GetCaps(data, &caps) == HIDP_STATUS_SUCCESS) {
        int named = HidD_GetProductString(h, product, sizeof(product)) && product[0];
        int numbered = HidD_GetSerialNumberString(h, serial, sizeof(serial)) && serial[0];
        printf("HTC HID 0bb4:0309 product=%ls serial=%s usage=%04x:%04x feature_bytes=%u\n",
               named ? product : L"(missing)", numbered ? "present" : "missing",
               caps.UsagePage, caps.Usage, caps.FeatureReportByteLength);
        usable = caps.FeatureReportByteLength > 0;
    }
    if (data) HidD_FreePreparsedData(data);
    CloseHandle(h);
    return usable;
}

int main(void)
{
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO devices = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Cannot enumerate HID interfaces (Windows error %lu).\n", GetLastError());
        return 1;
    }
    int found = 0;
    SP_DEVICE_INTERFACE_DATA iface = {.cbSize = sizeof(iface)};
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devices, NULL, &guid, i, &iface); ++i) {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(devices, &iface, NULL, 0, &size, NULL);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = malloc(size);
        if (!detail) break;
        detail->cbSize = sizeof(*detail);
        if (SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, size, NULL, NULL))
            found |= inspect(detail->DevicePath);
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (!found) fputs("No accessible 0bb4:0309 HID with feature reports. Check Linux hidraw access and Proton.\n", stderr);
    return !found;
}
