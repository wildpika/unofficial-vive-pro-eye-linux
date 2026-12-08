#ifndef VPE_PROTOCOL_H
#define VPE_PROTOCOL_H

#include <stdint.h>

/* Fixed-size, little-endian wire structures. Both supported targets are x86. */
#define VPE_MAGIC UINT32_C(0x31504556)
#define VPE_TOKEN_SIZE 32u
#define VPE_MAX_TRANSFER (1024u * 1024u)
#define VPE_VID 0x2104
#define VPE_PID 0x020f

enum VpeOperation {
    VPE_PROBE = 1,
    VPE_OPEN,
    VPE_INTERFACE,
    VPE_READ,
    VPE_WRITE,
    VPE_CONTROL,
    /* Two replies on success. VPE_SUBMITTED follows libusb submission,
     * then the normal completion reply and optional input payload. */
    VPE_READ_RAW
};

/* Status values match libusb_error, with VPE_CANCELLED for cancelled requests. */
enum VpeStatus {
    VPE_SUBMITTED = 1,
    VPE_OK = 0,
    VPE_IO = -1,
    VPE_INVALID = -2,
    VPE_ACCESS = -3,
    VPE_NO_DEVICE = -4,
    VPE_NOT_FOUND = -5,
    VPE_BUSY = -6,
    VPE_TIMEOUT = -7,
    VPE_OVERFLOW = -8,
    VPE_PIPE = -9,
    VPE_INTERRUPTED = -10,
    VPE_NO_MEM = -11,
    VPE_NOT_SUPPORTED = -12,
    VPE_CANCELLED = -13,
    VPE_OTHER = -99
};

typedef struct VpeRequest {
    uint32_t magic;
    uint32_t operation;
    uint32_t length;
    uint32_t timeout_ms;
    uint32_t argument;
    uint8_t setup[8];
    uint8_t token[VPE_TOKEN_SIZE];
} VpeRequest;

typedef struct VpeReply {
    uint32_t magic;
    int32_t status;
    uint32_t length;
} VpeReply;

_Static_assert(sizeof(VpeRequest) == 60, "VpeRequest wire size");
_Static_assert(sizeof(VpeReply) == 12, "VpeReply wire size");

#endif
