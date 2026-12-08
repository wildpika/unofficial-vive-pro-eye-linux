#include <windows.h>
#include <setupapi.h>
#include <winusb.h>
#include <stdio.h>
#include <string.h>

#include "../protocol.h"

static const GUID tobii_guid = {
    0x85c0f97c, 0xe2b1, 0x422a, {0x92, 0xa9, 0x5f, 0x96, 0x07, 0x2e, 0x79, 0xd8}
};

static int fail(const char *operation)
{
    fprintf(stderr, "%s failed with Windows error %lu\n", operation, GetLastError());
    return 1;
}

static HANDLE open_eyechip(void)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    HDEVINFO devices = SetupDiGetClassDevsA(&tobii_guid, NULL, NULL,
                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE)
        return file;

    SP_DEVICE_INTERFACE_DATA iface = {.cbSize = sizeof(iface)};
    if (SetupDiEnumDeviceInterfaces(devices, NULL, &tobii_guid, 0, &iface)) {
        DWORD length = 0;
        SetupDiGetDeviceInterfaceDetailA(devices, &iface, NULL, 0, &length, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A detail = malloc(length);
        if (detail) {
            detail->cbSize = sizeof(*detail);
            if (SetupDiGetDeviceInterfaceDetailA(devices, &iface, detail, length, NULL, NULL)) {
                if (strstr(detail->DevicePath, "vid_2104&pid_020f"))
                    file = CreateFileA(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                       FILE_FLAG_OVERLAPPED, NULL);
                else
                    SetLastError(ERROR_BAD_DEVICE);
            }
            DWORD error = GetLastError();
            free(detail);
            SetLastError(error);
        } else {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        }
    }
    DWORD error = GetLastError();
    SetupDiDestroyDeviceInfoList(devices);
    SetLastError(error);
    return file;
}

static int check_stream(HANDLE device, WINUSB_INTERFACE_HANDLE winusb)
{
    /* Same queue depth, pipe and buffer size as VRU02 1.16.36. */
    OVERLAPPED reads[5] = {0};
    UCHAR buffers[5][16384];
    ULONG count = 0;
    BOOL raw = TRUE;
    int status = 1;
    if (!WinUsb_SetPipePolicy(winusb, 0x83, RAW_IO, sizeof(raw), &raw))
        return fail("RAW_IO");
    for (unsigned i = 0; i < 5; ++i) {
        reads[i].hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (!reads[i].hEvent ||
            WinUsb_ReadPipe(winusb, 0x83, buffers[i], sizeof(buffers[i]), NULL, &reads[i]) ||
            GetLastError() != ERROR_IO_PENDING) {
            fail("queue RAW_IO read");
            goto cleanup;
        }
    }
    /* This queued read must cancel without waiting for the active ones.
     * The service destroys its event as soon as CancelIoEx returns. */
    if (!CancelIoEx(device, &reads[4]) ||
        WaitForSingleObject(reads[4].hEvent, 0) != WAIT_OBJECT_0 ||
        WinUsb_GetOverlappedResult(winusb, &reads[4], &count, FALSE) ||
        GetLastError() != ERROR_OPERATION_ABORTED || count) {
        fail("drain queued cancellation");
        goto cleanup;
    }
    /* The fixture holds the first reply until all four URBs are submitted. */
    if (!WinUsb_WritePipe(winusb, 0x05, (UCHAR *)"go", 2, &count, NULL) || count != 2) {
        fail("release RAW_IO fixture");
        goto cleanup;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (WaitForSingleObject(reads[i].hEvent, 6000) != WAIT_OBJECT_0 ||
            !WinUsb_GetOverlappedResult(winusb, &reads[i], &count, FALSE) ||
            count != 1 || buffers[i][0] != i) {
            fail("ordered 4 x 16 KiB RAW_IO stream");
            goto cleanup;
        }
    }
    puts("Four ordered 16 KiB RAW_IO reads and queued cancellation passed.");
    status = 0;
cleanup:
    CancelIoEx(device, NULL);
    for (unsigned i = 0; i < 5; ++i)
        if (reads[i].hEvent) CloseHandle(reads[i].hEvent);
    return status;
}

static int check_mock_transfers(HANDLE device, WINUSB_INTERFACE_HANDLE winusb)
{
    const UCHAR input = 0x83, output = 0x05;
    UCHAR buffer[8] = {0};
    ULONG timeout = 5000;
    UCHAR serial[128];
    ULONG count = 0;
    if (!WinUsb_GetDescriptor(winusb, USB_STRING_DESCRIPTOR_TYPE, 3, 0, serial, sizeof(serial), &count) ||
        count != 6 || memcmp(serial, "\x06\x03X\0Y\0", 6))
        return fail("serial descriptor language fallback");
    if (!WinUsb_SetPipePolicy(winusb, output, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout))
        return fail("WinUsb_SetPipePolicy");
    if (!WinUsb_WritePipe(winusb, output, (UCHAR *)"hello", 5, &count, NULL) || count != 5)
        return fail("WinUsb_WritePipe");

    HANDLE completed = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!completed)
        return fail("CreateEvent");
    int status = 1;
    OVERLAPPED operation = {.hEvent = completed};
    if (WinUsb_ReadPipe(winusb, input, buffer, sizeof(buffer), NULL, &operation) ||
        GetLastError() != ERROR_IO_PENDING) {
        fail("asynchronous WinUsb_ReadPipe");
        goto cleanup;
    }
    if (WaitForSingleObject(completed, 3000) != WAIT_OBJECT_0 ||
        !WinUsb_GetOverlappedResult(winusb, &operation, &count, FALSE) ||
        count != 4 || memcmp(buffer, "gaze", 4) != 0) {
        fail("WinUsb_GetOverlappedResult");
        goto cleanup;
    }

    ResetEvent(completed);
    memset(&operation, 0, sizeof(operation));
    operation.hEvent = completed;
    if (WinUsb_ReadPipe(winusb, input, buffer, sizeof(buffer), NULL, &operation) ||
        GetLastError() != ERROR_IO_PENDING) {
        fail("second asynchronous WinUsb_ReadPipe");
        goto cleanup;
    }
    if (WaitForSingleObject(completed, 100) != WAIT_TIMEOUT || !CancelIoEx(device, &operation)) {
        fail("CancelIoEx");
        goto cleanup;
    }
    if (WaitForSingleObject(completed, 0) != WAIT_OBJECT_0 ||
        WinUsb_GetOverlappedResult(winusb, &operation, &count, FALSE) ||
        GetLastError() != ERROR_OPERATION_ABORTED) {
        fail("cancelled WinUsb_GetOverlappedResult");
        goto cleanup;
    }
    puts("Mock bulk I/O, overlapped completion and cancellation passed.");
    status = check_stream(device, winusb);

cleanup:
    if (status != 0) {
        CancelIoEx(device, &operation);
        WinUsb_GetOverlappedResult(winusb, &operation, &count, TRUE);
    }
    CloseHandle(completed);
    return status;
}

int main(int argc, char **argv)
{
    int mock = argc == 2 && strcmp(argv[1], "--mock") == 0;
    if (argc != 1 && !mock) {
        fprintf(stderr, "Usage: vpe-probe.exe [--mock]\n");
        return 2;
    }

    HANDLE device = open_eyechip();
    if (device == INVALID_HANDLE_VALUE)
        return fail("Tobii EyeChip discovery");

    WINUSB_INTERFACE_HANDLE winusb = NULL;
    int status;
    USB_DEVICE_DESCRIPTOR descriptor;
    USB_INTERFACE_DESCRIPTOR iface;
    ULONG count = 0;
    if (!WinUsb_Initialize(device, &winusb))
        status = fail("WinUsb_Initialize");
    else if (!WinUsb_GetDescriptor(winusb, USB_DEVICE_DESCRIPTOR_TYPE, 0, 0,
                                  (PUCHAR)&descriptor, sizeof(descriptor), &count) ||
             count != sizeof(descriptor))
        status = fail("WinUsb_GetDescriptor");
    else if (descriptor.idVendor != VPE_VID || descriptor.idProduct != VPE_PID) {
        fputs("Unexpected device descriptor.\n", stderr);
        status = 1;
    } else if (!WinUsb_QueryInterfaceSettings(winusb, 0, &iface))
        status = fail("WinUsb_QueryInterfaceSettings");
    else {
        printf("EyeChip %04x:%04x interface %u, %u endpoints.\n",
               descriptor.idVendor, descriptor.idProduct, iface.bInterfaceNumber,
               iface.bNumEndpoints);
        status = mock ? check_mock_transfers(device, winusb) : 0;
    }

    if (winusb)
        WinUsb_Free(winusb);
    CloseHandle(device);
    return status;
}
