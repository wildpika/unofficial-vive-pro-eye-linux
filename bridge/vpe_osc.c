/* Desktop SRanipal -> VRChat OSC sender. No code runs in VRChat.
 * Address and coordinate contract: https://docs.vrchat.com/docs/osc-eye-tracking
 * ABI cross-check: VRCFaceTracking/SRanipalTrackingModule at 374ee58,
 * SRanipalExtTrackingModule/Eye and SRanipalTrackingInterface.cs.
 */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <windows.h>
#include <winver.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { EYE_V2 = 2, VALID_DIRECTION = 2, VALID_OPENNESS = 8 };

/* Minimal view of the 240-byte x64 output of GetEyeData_v2 in the
 * SRanipal.dll 1.3.0.8 client shipped with HTC runtime 1.3.2.0. */
typedef struct {
    uint64_t valid;
    float origin_mm[3], direction[3], diameter_mm, openness, pupil[2];
} Eye;

typedef struct {
    uint8_t user_flag; /* HTC names this byte no_user. See convert(). */
    uint32_t sequence, timestamp;
    Eye left, right;
    uint8_t unused_combined_and_quality[104];
    float expressions[6];
} Frame;

_Static_assert(sizeof(void *) == 8 && sizeof(float) == 4, "x64 build required");
_Static_assert(sizeof(Eye) == 48 && sizeof(Frame) == 240, "SRanipal v2 ABI");
_Static_assert(offsetof(Frame, sequence) == 4 && offsetof(Frame, timestamp) == 8 &&
               offsetof(Frame, left) == 16 && offsetof(Frame, left.direction) == 36 &&
               offsetof(Frame, left.openness) == 52 && offsetof(Frame, right.openness) == 100 &&
               offsetof(Frame, expressions) == 216, "SRanipal field offsets");

typedef int (__cdecl *InitialFn)(int, void *);
typedef int (__cdecl *ReadFn)(Frame *);
typedef int (__cdecl *ReleaseFn)(int);

static volatile LONG stopping;
enum Stage { LOADING, INITIALIZING, READING, RELEASING };
static volatile LONG stage = LOADING;

/* The vendor DLL can block inside Initial, before the sampling loop's
 * timeout can run. Keep the diagnostic bounded even if the loader lock
 * is held or the vendor code never returns. Only end this probe process. */
static int extended_check;
static DWORD WINAPI probe_watchdog(void *done)
{
    static const char *const errors[] = {
        "40s probe timeout loading SRanipal.dll.\r\n",
        "40s probe timeout in SRanipal Initial(2). Check the runtime, headset and consent.\r\n",
        "40s probe timeout reading GetEyeData_v2.\r\n",
        "40s probe timeout in SRanipal Release(2).\r\n"
    };
    if (WaitForSingleObject((HANDLE)done, extended_check ? 65000 : 40000) != WAIT_OBJECT_0) {
        const char *error = errors[InterlockedCompareExchange(&stage, 0, 0)];
        if (extended_check) error = "65s live test timeout. Check the last client stage.\r\n";
        DWORD written;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), error, (DWORD)lstrlenA(error), &written, NULL);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    return 0;
}

static BOOL WINAPI stop(DWORD control)
{
    if (control != CTRL_C_EVENT && control != CTRL_BREAK_EVENT &&
        control != CTRL_CLOSE_EVENT && control != CTRL_SHUTDOWN_EVENT) return FALSE;
    InterlockedExchange(&stopping, 1);
    return TRUE;
}

static int direction(const Eye *eye, float *xyz)
{
    if (!(eye->valid & VALID_DIRECTION)) return 0;
    /* SRanipal's right-handed gaze uses +X to the wearer's left.
     * VRChat expects Unity headset-local +X right, +Y up, +Z forward. */
    float x = -eye->direction[0], y = eye->direction[1], z = eye->direction[2];
    float norm = sqrtf(x*x + y*y + z*z);
    if (!isfinite(norm) || norm < 1e-6f || z <= 0.0f) return 0;
    xyz[0] = x / norm;
    xyz[1] = y / norm;
    xyz[2] = z / norm;
    return 1;
}

static int valid_lid(const Eye *e)
{
    return (e->valid & VALID_OPENNESS) && isfinite(e->openness) &&
           e->openness >= 0 && e->openness <= 1;
}

/* Each OSC address and type tag string includes its NUL and 4-byte padding.
 * Both messages happen to have a 36-byte header. Floats are big endian. */
static const char gaze[] = "/tracking/eye/LeftRightVec\0\0,ffffff";
static const char lids[] = "/tracking/eye/EyesClosedAmount\0\0,f\0";
_Static_assert(sizeof(gaze) == 36 && sizeof(lids) == 36, "OSC string padding");

typedef struct {
    unsigned char vectors[60], blink[40];
    int has_vectors, has_blink;
} Packets;

static void encode(unsigned char *out, const char *header, const float *values, size_t n)
{
    memcpy(out, header, 36);
    for (size_t i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &values[i], 4);
        out[36 + 4*i] = (unsigned char)(bits >> 24);
        out[37 + 4*i] = (unsigned char)(bits >> 16);
        out[38 + 4*i] = (unsigned char)(bits >> 8);
        out[39 + 4*i] = (unsigned char)bits;
    }
}

static Packets convert(const Frame *frame)
{
    Packets p = {0};
    float v[6];
    /* The SDK field named no_user is not a per-channel veto. HTC's
     * SRanipal_Eye_v2.GetGazeRay/GetEyeOpenness and VRCFT use each
     * eye's validity bits. Keep numeric, freshness and API checks too. */
    if (direction(&frame->left, v) && direction(&frame->right, v+3)) {
        encode(p.vectors, gaze, v, 6);
        p.has_vectors = 1;
    }
    /* Blinking may invalidate gaze. Deliver eyelids independently. */
    if (valid_lid(&frame->left) && valid_lid(&frame->right)) {
        float closed = 1.0f - 0.5f * (frame->left.openness + frame->right.openness);
        encode(p.blink, lids, &closed, 1);
        p.has_blink = 1;
    }
    return p;
}

/* Private x86-64 loopback protocol. Integers and binary32 floats are
 * little endian. Each side has its own six validity bits and six floats:
 * gaze XY (bits 0 and 1 together), openness, pupil mm, wide, squeeze. */
typedef struct { char magic[4]; uint32_t mask; float values[12]; } ModuleFrame;
_Static_assert(sizeof(ModuleFrame)==56 && offsetof(ModuleFrame,values)==8,"VPE1 layout");
static ModuleFrame module_frame(const Frame *f)
{
    ModuleFrame packet = { .magic = {'V','P','E','1'} };
    for (unsigned side=0;side<2;side++) {
        const Eye *eye=side ? &f->right : &f->left;
        float *out=packet.values+6*side, xyz[3];
        unsigned mask=0;
        if (direction(eye,xyz)) { out[0]=xyz[0]; out[1]=xyz[1]; mask|=3; }
        if (valid_lid(eye)) { out[2]=eye->openness; mask|=4; }
        if ((eye->valid & 4) && isfinite(eye->diameter_mm) &&
            eye->diameter_mm>0 && eye->diameter_mm<=15) {
            out[3]=eye->diameter_mm; mask|=8;
        }
        if (mask & 7) for (unsigned i=0;i<2;i++) {
            float value=f->expressions[side*3+i];
            if (isfinite(value) && value>=0 && value<=1) {
                out[4+i]=value; mask|=16u<<i;
            }
        }
        packet.mask |= mask << (6*side);
    }
    return packet;
}

static int send_module(SOCKET sock, unsigned short port, const Frame *frame)
{
    ModuleFrame packet=module_frame(frame);
    if (!packet.mask) return 0;
    struct sockaddr_in dst={0};
    dst.sin_family=AF_INET;
    dst.sin_port=htons(port);
    dst.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if (sendto(sock,(const char *)&packet,sizeof packet,0,(const struct sockaddr *)&dst,sizeof dst)
        == (int)sizeof packet) return 0;
    fprintf(stderr,"VRCFT send failed (Winsock %d).\n",WSAGetLastError());
    return 1;
}

static Frame test_frame(void)
{
    return (Frame){ .left = { .valid = 10, .direction = {-3, 0, 4}, .openness = 0.25f },
                    .right = { .valid = 10, .direction = {4, 0, 3}, .openness = 0.75f } };
}

typedef struct {
    uint32_t sequence, timestamp;
    ULONGLONG changed_at;
    int seen;
} FrameClock;

enum Sample { BASELINE, STALE, FRESH };

/* GetEyeData_v2 may return cached data even on success. Require forward
 * progress from a baseline before driving the avatar. Either counter may
 * stay still, but neither may go backwards (32-bit wrap is normal). After
 * a stall, establish a new baseline so a device restart can recover. */
static enum Sample freshness(FrameClock *clock, const Frame *f, ULONGLONG now)
{
    int baseline = !clock->seen || now - clock->changed_at >= 1000;
    if (!baseline) {
        uint32_t ds = f->sequence - clock->sequence;
        uint32_t dt = f->timestamp - clock->timestamp;
        if ((!ds && !dt) || ds > INT32_MAX || dt > INT32_MAX) return STALE;
    }
    *clock = (FrameClock){f->sequence, f->timestamp, now, 1};
    return baseline ? BASELINE : FRESH;
}

static int self_test(void)
{
    Frame f = test_frame();
    f.left.valid |= 4; f.left.diameter_mm=3.5f;
    f.expressions[0]=0.7f; f.expressions[4]=0.4f;
    ModuleFrame m=module_frame(&f);
    if (memcmp(m.magic,"VPE1",4) || m.mask!=(63u|(55u<<6)) ||
        m.values[0]!=0.6f || m.values[6]!=-0.8f || m.values[2]!=0.25f ||
        m.values[8]!=0.75f || m.values[3]!=3.5f || m.values[4]!=0.7f ||
        m.values[11]!=0.4f) return 1;
    f.left.valid=0;
    if (module_frame(&f).mask & 63) return 1;
    f=test_frame();
    FrameClock clock = {0};
    f.sequence = UINT32_MAX;
    f.timestamp = 123;
    if (freshness(&clock, &f, 0) != BASELINE || freshness(&clock, &f, 5) != STALE) return 1;
    f.sequence = 0;
    if (freshness(&clock, &f, 10) != FRESH) return 1;
    f.timestamp = 122;
    if (freshness(&clock, &f, 15) != STALE) return 1;
    f.timestamp = 123;
    if (freshness(&clock, &f, 20) != STALE) return 1;
    f.timestamp = 131;
    if (freshness(&clock, &f, 25) != FRESH) return 1;
    f.timestamp = 0;
    if (freshness(&clock, &f, 1025) != BASELINE) return 1;
    f.sequence = 1;
    f.timestamp = 8;
    if (freshness(&clock, &f, 1030) != FRESH) return 1;
    static const unsigned char expected[] = {
        0x3f,0x19,0x99,0x9a, 0,0,0,0, 0x3f,0x4c,0xcc,0xcd,
        0xbf,0x4c,0xcc,0xcd, 0,0,0,0, 0x3f,0x19,0x99,0x9a
    };
    Packets p = convert(&f);
    if (!p.has_vectors || !p.has_blink ||
        strcmp((char *)p.vectors, "/tracking/eye/LeftRightVec") ||
        p.vectors[27] || strcmp((char *)p.vectors + 28, ",ffffff") ||
        memcmp(p.vectors + 36, expected, sizeof(expected)) ||
        strcmp((char *)p.blink, "/tracking/eye/EyesClosedAmount") ||
        p.blink[31] || memcmp(p.blink + 32, ",f\0\0\x3f\0\0\0", 8)) return 1;
    f.left.direction[1] = 4;
    f.left.direction[0] = 0;
    f.left.direction[2] = 3;
    p = convert(&f);
    if (!p.has_vectors || memcmp(p.vectors + 40, "\x3f\x4c\xcc\xcd", 4)) return 1;
    f.right.valid = VALID_OPENNESS;
    p = convert(&f);
    if (p.has_vectors || !p.has_blink) return 1;
    f.right.valid = VALID_OPENNESS | VALID_DIRECTION;
    f.left.openness = NAN;
    p = convert(&f);
    if (!p.has_vectors || p.has_blink) return 1;
    f.left.direction[2] = NAN;
    if (convert(&f).has_vectors) return 1;
    f.left.direction[2] = 3;
    f.left.openness = 0;
    f.user_flag = 1;
    p = convert(&f);
    if (!p.has_vectors || !p.has_blink) return 1;
    f.left.valid = 0;
    p = convert(&f);
    if (p.has_vectors || p.has_blink) return 1;
    f.left.valid = VALID_DIRECTION;
    p = convert(&f);
    if (!p.has_vectors || p.has_blink) return 1;
    f.left.valid = VALID_OPENNESS;
    p = convert(&f);
    return p.has_vectors || !p.has_blink;
}

static HMODULE open_client(void)
{
    static const WCHAR name[] = L"SRanipal.dll";
    WCHAR path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return NULL;
    WCHAR *base = wcsrchr(path, L'\\');
    if (!base || ++base - path + ARRAYSIZE(name) > ARRAYSIZE(path)) return NULL;
    memcpy(base, name, sizeof(name));
    DWORD dummy, len = GetFileVersionInfoSizeW(path, &dummy);
    void *info = len ? malloc(len) : NULL;
    VS_FIXEDFILEINFO *version = NULL;
    UINT bytes = 0;
    int matches = info && GetFileVersionInfoW(path, 0, len, info) &&
        VerQueryValueW(info, L"\\", (void **)&version, &bytes) && bytes >= sizeof(*version) &&
        version->dwSignature == VS_FFI_SIGNATURE &&
        version->dwFileVersionMS == 0x00010003 && version->dwFileVersionLS == 8;
    free(info);
    if (!matches) {
        fputs("Expected HTC's x64 SRanipal.dll 1.3.0.8 next to vpe-osc.exe (runtime 1.3.2.0).\n", stderr);
        return NULL;
    }
    HMODULE dll = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) fprintf(stderr, "SRanipal.dll or a dependency could not load (error %lu).\n", GetLastError());
    return dll;
}

static SOCKET open_osc_socket(void)
{
    WSADATA data;
    int rc = WSAStartup(MAKEWORD(2, 2), &data);
    if (rc) {
        fprintf(stderr, "Winsock startup failed (%d).\n", rc);
        return INVALID_SOCKET;
    }
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        fprintf(stderr, "UDP socket failed (%d).\n", WSAGetLastError());
        WSACleanup();
    }
    return sock;
}

static int send_packets(SOCKET sock, unsigned short port, const Packets *p)
{
    struct sockaddr_in dest = {0};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(port);
    dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const struct sockaddr *address = (const struct sockaddr *)&dest;
    if ((p->has_vectors && sendto(sock, (const char *)p->vectors, sizeof(p->vectors),
            0, address, sizeof(dest)) != (int)sizeof(p->vectors)) ||
        (p->has_blink && sendto(sock, (const char *)p->blink, sizeof(p->blink),
            0, address, sizeof(dest)) != (int)sizeof(p->blink))) {
        fprintf(stderr, "OSC send failed (Winsock %d).\n", WSAGetLastError());
        return 1;
    }
    return 0;
}

/* Independently flushed so Linux can report progress even if Proton
 * suppresses stderr or holds a pipe open after the client exits. */
static FILE *status_file;
static void progress(const char *state, int rc)
{
    if (status_file) {
        fprintf(status_file, "Client stage=%s rc=%d\n", state, rc);
        fflush(status_file);
    }
}
typedef struct {
    unsigned left_gaze, right_gaze, left_lids, right_lids, flagged_gaze, flagged_lids;
} Validity;

static void counts(unsigned fresh, unsigned flagged, unsigned good, unsigned blink, int rc, const Validity *v)
{
    if (status_file) {
        fprintf(status_file, "Frames fresh=%u flagged=%u gaze=%u lids=%u read=%d\n",
                fresh, flagged, good, blink, rc);
        fprintf(status_file, "Valid left_gaze=%u right_gaze=%u left_lids=%u right_lids=%u flagged_gaze=%u flagged_lids=%u\n",
                v->left_gaze, v->right_gaze, v->left_lids, v->right_lids, v->flagged_gaze, v->flagged_lids);
        fflush(status_file);
    }
}
static int stream(ReadFn read_frame, SOCKET sock, int probe, unsigned short port, int verify, int module)
{
    ULONGLONG start = GetTickCount64(), last_report = start, first_gaze = 0;
    Validity valid = {0};
    unsigned good = 0, blink = 0, fresh = 0, flagged = 0, probe_run = 0;
    FrameClock clock = {0};
    int last_error = 0;
    while (!InterlockedCompareExchange(&stopping, 0, 0)) {
        Frame frame = {0};
        int rc = read_frame(&frame);
        if (rc != last_error) {
            fprintf(stderr, "GetEyeData_v2 returned %d.\n", rc);
            last_error = rc;
        }
        ULONGLONG now = GetTickCount64();
        if (verify && ((first_gaze && now - first_gaze >= 15000) ||
                       (!first_gaze && now - start >= 25000) || now - start >= 40000)) {
            counts(fresh, flagged, good, blink, last_error, &valid);
            return good >= 2 ? 0 : 1;
        }
        if (probe && now - start >= 15000) {
            fprintf(stderr, "Probe timed out after 15s. Fresh frames: %u, flag set: %u, valid gaze: %u, eyelids: %u, last API result: %d.\n",
                    fresh, flagged, good, blink, last_error);
            return 1;
        }
        enum Sample sample = rc ? STALE : freshness(&clock, &frame, now);
        if (sample == BASELINE) probe_run = 0;
        if (sample == FRESH) {
            Packets p = convert(&frame);
            fresh++;
            flagged += !!frame.user_flag;
            if (verify) {
                float v[3];
                valid.left_gaze += direction(&frame.left, v);
                valid.right_gaze += direction(&frame.right, v);
                valid.left_lids += valid_lid(&frame.left);
                valid.right_lids += valid_lid(&frame.right);
                if (frame.user_flag) {
                    valid.flagged_gaze += p.has_vectors;
                    valid.flagged_lids += p.has_blink;
                }
                if (!first_gaze && p.has_vectors) {
                    first_gaze = now;
                    progress("first_gaze",0);
                }
            }
            good += p.has_vectors;
            blink += p.has_blink;
            if (probe && p.has_vectors && ++probe_run >= 2) {
                printf("Two fresh binocular gaze samples received. Valid eyelid frames: %u. No OSC sent.\n", blink);
                return 0;
            }
            if (module) {
                if (send_module(sock,port,&frame)) return 1;
            } else if (!probe && send_packets(sock, port, &p)) return 1;
        }
        if (verify && now - last_report >= 1000) {
            counts(fresh, flagged, good, blink, last_error, &valid);
            last_report = now;
        }
        if (!probe && !verify && now - last_report >= 10000) {
            fprintf(stderr, "Fresh frames: %u, flag set: %u. Valid binocular samples: gaze %u, eyelids %u.\n",
                    fresh, flagged, good, blink);
            fresh = flagged = good = blink = 0;
            last_report = now;
        }
        Sleep(5);
    }
    return (probe || verify) ? 1 : 0;
}

int main(int argc, char **argv)
{
    int probe = argc == 2 && !strcmp(argv[1], "--probe");
    int module = argc == 3 && !strcmp(argv[1], "--vrcft");
    int verify = argc == 3 && !strcmp(argv[1], "--verify");
    int test_send = argc == 3 && !strcmp(argv[1], "--test-send");
    unsigned short port = 9000;
    if (argc == 2 && !strcmp(argv[1], "--self-test")) {
        int failed = self_test();
        puts(failed ? "OSC self-test FAILED." : "OSC packet, gaze-axis, validity and freshness self-tests passed.");
        return failed;
    }
    if (argc == 3 && (module || verify || test_send || !strcmp(argv[1], "--port"))) {
        char *end;
        unsigned long value = strtoul(argv[2], &end, 10);
        if (end == argv[2] || *end || !value || value > 65535) {
            fputs("Expected a UDP port between 1 and 65535.\n", stderr);
            return 2;
        }
        if (module && (value<1024 || value==9000 || value==9001)) return 2;
        port = (unsigned short)value;
    } else if (argc != 1 && !probe) {
        fputs("Usage: vpe-osc.exe [--vrcft PORT | --port PORT | --probe | --self-test | --test-send PORT]\n", stderr);
        return 2;
    }
    if (test_send) {
        SOCKET test_socket = open_osc_socket();
        if (test_socket == INVALID_SOCKET) return 1;
        Frame frame = test_frame();
        Packets packets = convert(&frame);
        int rc = send_packets(test_socket, port, &packets);
        closesocket(test_socket);
        WSACleanup();
        return rc;
    }
    if (verify) {
        extended_check = 1;
        if (port < 1024 || port == 9000 || port == 9100) return 2;
        status_file = fopen("C:\\vpe-logs\\live.txt", "w");
        if (!status_file) return 1;
        progress("loading",0);
    }
    HANDLE done = NULL, watchdog = NULL;
    if (probe || verify) {
        done = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (done) watchdog = CreateThread(NULL, 0, probe_watchdog, done, 0, NULL);
        if (!watchdog) {
            fprintf(stderr, "Cannot start probe watchdog (error %lu).\n", GetLastError());
            if (done) CloseHandle(done);
            return 1;
        }
    }
    int result = 1;
    HMODULE dll = open_client();
    if (!dll) goto finish;
    InitialFn initial = (InitialFn)(void *)GetProcAddress(dll, "Initial");
    ReadFn read_frame = (ReadFn)(void *)GetProcAddress(dll, "GetEyeData_v2");
    ReleaseFn release = (ReleaseFn)(void *)GetProcAddress(dll, "Release");
    SOCKET sock = INVALID_SOCKET;
    if (!initial || !read_frame || !release) {
        fputs("SRanipal v2 exports missing.\n", stderr);
        goto finish;
    }
    if (!SetConsoleCtrlHandler(stop, TRUE)) {
        fprintf(stderr, "Cannot register console handler (error %lu).\n", GetLastError());
        goto finish;
    }
    if (!probe) {
        sock = open_osc_socket();
        if (sock == INVALID_SOCKET) goto finish;
    }
    if (probe) fputs("Starting SRanipal Initial(2) (40s overall probe limit).\n", stderr);
    progress("initializing",0);
    InterlockedExchange(&stage, INITIALIZING);
    int rc = initial(EYE_V2, NULL);
    progress("initial",rc);
    if (rc) {
        fprintf(stderr, "SRanipal Initial(2) failed (%d). Check the runtime, headset and consent.\n", rc);
    } else {
        if (probe) fputs("Waiting for live gaze (15s, no OSC).\n", stderr);
        else if (module) fprintf(stderr,"VRCFT per-eye feed active on 127.0.0.1:%u. Ctrl+C stops tracking.\n",port);
        else fprintf(stderr, "Forwarding valid frames to UDP 127.0.0.1:%u. Press Ctrl+C to stop.\n", port);
        InterlockedExchange(&stage, READING);
        progress("reading",0);
        result = stream(read_frame, sock, probe, port, verify, module);
        progress("releasing",result);
        InterlockedExchange(&stage, RELEASING);
        rc = release(EYE_V2);
        progress("release",rc);
        if (rc) {
            fprintf(stderr, "SRanipal Release(2) failed (%d).\n", rc);
            result = 1;
        }
    }
    if (sock != INVALID_SOCKET) {
        closesocket(sock);
        WSACleanup();
    }
finish:
    progress("done",result);
    if (status_file) fclose(status_file);
    /* Even failed Initial calls can leave HTC worker threads running.
     * Keep the DLL mapped until Windows stops them on process exit. */
    if (watchdog) {
        SetEvent(done);
        WaitForSingleObject(watchdog, INFINITE);
        CloseHandle(watchdog);
        CloseHandle(done);
    }
    return result;
}
