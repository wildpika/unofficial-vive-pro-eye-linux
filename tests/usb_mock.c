/* Fault injection for the actual transfer() path. libusb_submit_transfer and
 * libusb_cancel_transfer are replaced locally, without touching real USB. */
#define main bridge_main
#include "../bridge/usb_bridge.c"
#undef main
#undef NDEBUG
#include <assert.h>

static struct libusb_transfer *pending;
static pthread_mutex_t mock_lock = PTHREAD_MUTEX_INITIALIZER;

int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer *t)
{
    if (t->timeout == 1) return LIBUSB_ERROR_BUSY;
    pthread_mutex_lock(&mock_lock);
    assert(!pending);
    pending = t;
    pthread_mutex_unlock(&mock_lock);
    return 0;
}

static void finish(enum libusb_transfer_status status)
{
    pthread_mutex_lock(&mock_lock);
    struct libusb_transfer *t = pending;
    assert(t && t->endpoint == 0x83 && t->length == 16384);
    pending = NULL;
    t->status = status;
    t->actual_length = 4;
    memcpy(t->buffer, "gaze", 4);
    t->callback(t);
    pthread_mutex_unlock(&mock_lock);
}

int LIBUSB_CALL libusb_cancel_transfer(struct libusb_transfer *t)
{
    assert(t == pending);
    finish(LIBUSB_TRANSFER_CANCELLED);
    return 0;
}

static void *serve_once(void *p)
{
    int fd = *(int *)p;
    serve(fd);
    close(fd);
    return NULL;
}

static void check(int mode)
{
    pthread_t thread;
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    assert(!pthread_create(&thread, NULL, serve_once, &pair[1]));
    VpeRequest req = { .magic = VPE_MAGIC, .operation = VPE_READ_RAW,
        .argument = 0x83, .length = 16384, .timeout_ms = mode == 1 ? 1 : 0 };
    VpeReply reply;
    assert(exact(pair[0], &req, sizeof req, true));
    assert(exact(pair[0], &reply, sizeof reply, false));
    assert(reply.magic == VPE_MAGIC && !reply.length);
    if (mode == 1) assert(reply.status == VPE_BUSY);
    else {
        assert(reply.status == VPE_SUBMITTED);
        if (mode != 2) {
            finish(mode == 3 ? LIBUSB_TRANSFER_TIMED_OUT : LIBUSB_TRANSFER_COMPLETED);
            assert(exact(pair[0], &reply, sizeof reply, false));
            if (mode == 3) assert(reply.status == VPE_TIMEOUT && !reply.length);
            else {
                char buf[4];
                assert(reply.status == VPE_OK && reply.length == 4);
                assert(exact(pair[0], buf, sizeof buf, false));
                assert(!memcmp(buf, "gaze", 4));
            }
        }
    }
    close(pair[0]);
    assert(!pthread_join(thread, NULL));
    assert(!pending && !users);
}

int main(void)
{
    const struct libusb_endpoint_descriptor ep = {
        .bEndpointAddress = 0x83, .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK
    };
    const struct libusb_interface_descriptor desc = { .bNumEndpoints = 1, .endpoint = &ep };
    active = &desc;
    handle = (libusb_device_handle *)&desc;
    for (int i = 0; i < 100; ++i)
        for (int mode = 0; mode < 4; ++mode) check(mode);
    puts("Native USB mock submitted, busy, disconnected and timed-out cases passed.");
}
