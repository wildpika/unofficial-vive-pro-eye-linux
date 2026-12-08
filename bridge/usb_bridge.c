#define _GNU_SOURCE
#include "../protocol.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <libusb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The VPE wire format requires little-endian fields"
#endif

enum { WORKERS = 12, SOCKET_MS = 5000, CANCEL_MS = 50 };
static libusb_context *usb;
static int listener;
static uint8_t secret[VPE_TOKEN_SIZE];
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "Signal handling requires lock-free int atomics");
static atomic_int stopping;
static atomic_int workers;
static bool tracing;

static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}

/* One launcher token owns one claim. Keep the claim across short-lived RPCs.
 * A device removed during I/O is closed after the last callback has drained. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static libusb_device_handle *handle;
static struct libusb_config_descriptor *configuration;
static const struct libusb_interface *iface;
static const struct libusb_interface_descriptor *active;
static unsigned users;
static bool removed;

static void release_device(void)
{
    if (!handle) return;
    libusb_release_interface(handle, active->bInterfaceNumber);
    libusb_close(handle);
    libusb_free_config_descriptor(configuration);
    configuration = NULL;
    iface = NULL;
    active = NULL;
    handle = NULL;
    removed = false;
}

static bool bulk(const struct libusb_endpoint_descriptor *ep)
{
    return (ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) == LIBUSB_TRANSFER_TYPE_BULK;
}

static int claim(libusb_device *dev)
{
    struct libusb_config_descriptor *cfg;
    int rc = libusb_get_active_config_descriptor(dev, &cfg);
    if (rc < 0) return rc;
    const struct libusb_interface_descriptor *best = NULL;
    const struct libusb_interface *choice = NULL;
    int best_score = 0;
    for (int i = 0; i < cfg->bNumInterfaces; ++i) {
        const struct libusb_interface *it = &cfg->interface[i];
        for (int j = 0; j < it->num_altsetting; ++j) {
            const struct libusb_interface_descriptor *d = &it->altsetting[j];
            if (d->bAlternateSetting != 0) continue;
            bool in = false, out = false, eye_stream = false;
            for (int k = 0; k < d->bNumEndpoints; ++k) {
                const struct libusb_endpoint_descriptor *ep = &d->endpoint[k];
                if (!bulk(ep)) continue;
                /* VRU02 1.16.36 queues its streaming reads on 0x83. */
                if (ep->bEndpointAddress == 0x83) eye_stream = true;
                if (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) in = true;
                else out = true;
            }
            int score = in ? 1 + out + 2 * (d->bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC)
                               + 4 * eye_stream : 0;
            if (score > best_score) {
                best_score = score;
                best = d;
                choice = it;
            }
        }
    }
    if (!best) {
        libusb_free_config_descriptor(cfg);
        return LIBUSB_ERROR_NOT_FOUND;
    }
    libusb_device_handle *h;
    rc = libusb_open(dev, &h);
    if (rc == 0) {
        rc = libusb_claim_interface(h, best->bInterfaceNumber);
        if (rc < 0) libusb_close(h);
    }
    if (rc < 0) {
        libusb_free_config_descriptor(cfg);
        return rc;
    }
    configuration = cfg;
    handle = h;
    iface = choice;
    active = best;
    return 0;
}

static int discover(bool open_device)
{
    libusb_device **list;
    ssize_t count = libusb_get_device_list(usb, &list);
    if (count < 0) return (int)count;
    int rc = LIBUSB_ERROR_NO_DEVICE;
    libusb_device *candidate = NULL;
    for (ssize_t i = 0; i < count; ++i) {
        struct libusb_device_descriptor d;
        if (libusb_get_device_descriptor(list[i], &d) != 0 ||
            d.idVendor != VPE_VID || d.idProduct != VPE_PID) continue;
        if (!candidate) candidate = list[i];
        if (handle && list[i] == libusb_get_device(handle)) {
            candidate = list[i];
            break;
        }
    }
    if (handle && candidate != libusb_get_device(handle)) {
        removed = true;
        if (!users) release_device();
    }
    if (candidate) {
        if (!open_device) rc = 0;
        else if (!handle) rc = claim(candidate);
        else if (!removed) rc = 0;
    }
    libusb_free_device_list(list, 1);
    return rc;
}

static int describe(uint32_t alt, uint8_t *data, uint32_t *count)
{
    for (int i = 0; i < iface->num_altsetting; ++i) {
        const struct libusb_interface_descriptor *d = &iface->altsetting[i];
        if (d->bAlternateSetting != alt) continue;
        const uint8_t bytes[] = {
            9, LIBUSB_DT_INTERFACE, d->bInterfaceNumber, d->bAlternateSetting,
            d->bNumEndpoints, d->bInterfaceClass, d->bInterfaceSubClass,
            d->bInterfaceProtocol, d->iInterface
        };
        memcpy(data, bytes, sizeof bytes);
        *count = sizeof bytes;
        return 0;
    }
    return LIBUSB_ERROR_NOT_FOUND;
}

static bool has_pipe(uint32_t address)
{
    for (int i = 0; i < active->bNumEndpoints; ++i) {
        const struct libusb_endpoint_descriptor *ep = &active->endpoint[i];
        if (ep->bEndpointAddress == address && bulk(ep)) return true;
    }
    return false;
}

static bool disconnected(int fd)
{
    struct pollfd p = { .fd = fd, .events = POLLRDHUP };
    return poll(&p, 1, 0) > 0 && p.revents != 0;
}

struct completion {
    int fd;
    sem_t done;
};

static bool exact(int fd, void *data, size_t size, bool writing);

static void LIBUSB_CALL complete(struct libusb_transfer *t)
{
    struct completion *c = t->user_data;
    while (eventfd_write(c->fd, 1) != 0 && errno == EINTR) {}
    /* Publish the result and finish using the eventfd before it is closed. */
    sem_post(&c->done);
}

/* Submit once, including for a zero-timeout request. Cancelling the socket
 * cancels the URB, but its buffer stays alive until the completion callback. */
static int transfer(int fd, const VpeRequest *r, uint8_t *buf, uint32_t *count)
{
    if (stopping || disconnected(fd)) return LIBUSB_ERROR_INTERRUPTED;
    struct libusb_transfer *t = libusb_alloc_transfer(0);
    if (!t) return LIBUSB_ERROR_NO_MEM;
    struct completion c = { .fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK) };
    if (c.fd < 0 || sem_init(&c.done, 0, 0) != 0) {
        if (c.fd >= 0) close(c.fd);
        libusb_free_transfer(t);
        return LIBUSB_ERROR_OTHER;
    }
    if (r->operation == VPE_CONTROL) {
        memcpy(buf, r->setup, LIBUSB_CONTROL_SETUP_SIZE);
        libusb_fill_control_transfer(t, handle, buf, complete, &c, r->timeout_ms);
    } else {
        libusb_fill_bulk_transfer(t, handle, (uint8_t)r->argument,
            buf + LIBUSB_CONTROL_SETUP_SIZE, (int)r->length, complete, &c, r->timeout_ms);
    }
    int rc = libusb_submit_transfer(t);
    if (rc == 0) {
        /* Only release the next RAW_IO read after this URB is in the USB
         * queue. TCP accepts on separate workers can otherwise reorder reads. */
        VpeReply ack = { .magic = VPE_MAGIC, .status = VPE_SUBMITTED };
        bool accepted = r->operation != VPE_READ_RAW || exact(fd, &ack, sizeof ack, true);
        /* Watch EOF concurrently with USB completion. A timer-only check
         * can otherwise let an abandoned read consume the next sample. */
        struct pollfd wait[] = {
            { .fd = c.fd, .events = POLLIN },
            { .fd = fd, .events = POLLRDHUP }
        };
        while (accepted && !stopping) {
            int n = poll(wait, 2, CANCEL_MS);
            if (n < 0 && errno == EINTR) continue;
            if (n != 0) break;
        }
        if (!(wait[0].revents & POLLIN)) libusb_cancel_transfer(t);
        while (sem_wait(&c.done) != 0 && errno == EINTR) {}
        switch (t->status) {
        case LIBUSB_TRANSFER_COMPLETED: break;
        case LIBUSB_TRANSFER_TIMED_OUT: rc = LIBUSB_ERROR_TIMEOUT; break;
        case LIBUSB_TRANSFER_CANCELLED: rc = VPE_CANCELLED; break;
        case LIBUSB_TRANSFER_STALL: rc = LIBUSB_ERROR_PIPE; break;
        case LIBUSB_TRANSFER_NO_DEVICE: rc = LIBUSB_ERROR_NO_DEVICE; break;
        case LIBUSB_TRANSFER_OVERFLOW: rc = LIBUSB_ERROR_OVERFLOW; break;
        default: rc = LIBUSB_ERROR_IO; break;
        }
        if (rc == 0) {
            if ((uint32_t)t->actual_length > r->length) rc = LIBUSB_ERROR_OVERFLOW;
            else *count = (uint32_t)t->actual_length;
        }
    }
    sem_destroy(&c.done);
    close(c.fd);
    libusb_free_transfer(t);
    return rc;
}

static int dispatch(int fd, const VpeRequest *r, uint8_t *buf, uint32_t *count)
{
    int rc;
    pthread_mutex_lock(&lock);
    if (r->operation == VPE_PROBE || r->operation == VPE_OPEN) {
        rc = discover(r->operation == VPE_OPEN);
        /* Service stderr can disappear under Wine's service manager. Report
         * state changes here, without logging serials, tokens or payloads. */
        static int last_probe = 1, last_open = 1;
        int *last = r->operation == VPE_PROBE ? &last_probe : &last_open;
        if (tracing && *last != rc) {
            fprintf(stderr, "USB bridge: authenticated EyeChip %s: %s\n",
                    r->operation == VPE_PROBE ? "discovery" : "open", libusb_error_name(rc));
            *last = rc;
            if (rc == LIBUSB_ERROR_NO_DEVICE) last_open = 1;
        }
    } else if (!handle || removed) {
        rc = LIBUSB_ERROR_NO_DEVICE;
    } else if (r->operation == VPE_INTERFACE) {
        rc = describe(r->argument, buf + LIBUSB_CONTROL_SETUP_SIZE, count);
    } else if (r->operation != VPE_CONTROL && !has_pipe(r->argument)) {
        rc = LIBUSB_ERROR_PIPE;
    } else {
        ++users;
        pthread_mutex_unlock(&lock);
        rc = transfer(fd, r, buf, count);
        pthread_mutex_lock(&lock);
        if (rc == LIBUSB_ERROR_NO_DEVICE) removed = true;
        if (!--users && removed) release_device();
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static int validate(const VpeRequest *r)
{
    unsigned diff = 0;
    for (size_t i = 0; i < sizeof secret; ++i) diff |= secret[i] ^ r->token[i];
    if (diff) return VPE_ACCESS;
    if (r->magic != VPE_MAGIC || r->length > VPE_MAX_TRANSFER) return VPE_INVALID;
    switch (r->operation) {
    case VPE_PROBE:
    case VPE_OPEN:
        return r->length == 0 ? VPE_OK : VPE_INVALID;
    case VPE_INTERFACE:
        return r->length == 9 && r->argument <= 255 ? VPE_OK : VPE_INVALID;
    case VPE_READ:
    case VPE_READ_RAW:
    case VPE_WRITE:
        if ((r->argument & ~0x8fu) || !(r->argument & 15)) return VPE_INVALID;
        return ((r->argument & 0x80) != 0) == (r->operation != VPE_WRITE) ? VPE_OK : VPE_INVALID;
    case VPE_CONTROL:
        if (r->length != (uint32_t)(r->setup[6] | (r->setup[7] << 8))) return VPE_INVALID;
        if ((r->setup[0] & 0x60) == 0x60) return VPE_INVALID;
        return VPE_OK;
    default:
        return VPE_INVALID;
    }
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Bound the entire frame, even if an unauthenticated peer trickles bytes. */
static bool exact(int fd, void *data, size_t size, bool writing)
{
    uint8_t *p = data;
    int64_t deadline = now_ms() + SOCKET_MS;
    struct pollfd wait = { .fd = fd, .events = writing ? POLLOUT : POLLIN };
    while (size) {
        if (stopping || now_ms() >= deadline) return false;
        int ready = poll(&wait, 1, CANCEL_MS);
        if (!ready || (ready < 0 && errno == EINTR)) continue;
        if (ready < 0 || !(wait.revents & wait.events)) return false;
        ssize_t n = writing ? send(fd, p, size, MSG_DONTWAIT | MSG_NOSIGNAL)
                            : recv(fd, p, size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

static void serve(int fd)
{
    VpeRequest r;
    if (!exact(fd, &r, sizeof r, false)) return;
    VpeReply reply = { .magic = VPE_MAGIC, .status = validate(&r) };
    bool in = r.operation == VPE_READ || r.operation == VPE_READ_RAW || r.operation == VPE_INTERFACE ||
              (r.operation == VPE_CONTROL && (r.setup[0] & LIBUSB_ENDPOINT_IN));
    uint8_t *buf = NULL;
    if (reply.status == VPE_OK) {
        buf = malloc(LIBUSB_CONTROL_SETUP_SIZE + r.length);
        if (!buf) reply.status = VPE_NO_MEM;
        else if (!in && !exact(fd, buf + LIBUSB_CONTROL_SETUP_SIZE, r.length, false))
            reply.status = VPE_INVALID;
        else reply.status = dispatch(fd, &r, buf, &reply.length);
    }
    if (exact(fd, &reply, sizeof reply, true) && reply.status == 0 && in && reply.length)
        exact(fd, buf + LIBUSB_CONTROL_SETUP_SIZE, reply.length, true);
    free(buf);
}

static void *worker(void *arg)
{
    (void)arg;
    struct pollfd p = { .fd = listener, .events = POLLIN };
    while (!stopping) {
        int rc = poll(&p, 1, CANCEL_MS);
        if (!rc || (rc < 0 && errno == EINTR)) continue;
        if (rc < 0 || !(p.revents & POLLIN)) {
            stopping = 1;
            break;
        }
        int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) continue;
            perror("accept");
            stopping = 1;
            break;
        }
        /* RAW submission acknowledgments and short completions can be a
         * fraction of a frame apart. Do not wait for a delayed TCP ACK. */
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        serve(fd);
        close(fd);
    }
    atomic_fetch_sub(&workers, 1);
    return NULL;
}

static int bind_local(unsigned port)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        .sin_port = htons((uint16_t)port)
    };
    socklen_t len = sizeof addr;
    listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, len) != 0 ||
        listen(listener, WORKERS * 2) != 0 ||
        getsockname(listener, (struct sockaddr *)&addr, &len) != 0) return -1;
    return ntohs(addr.sin_port);
}

int main(int argc, char **argv)
{
    const char *token = argc == 3 ? argv[2] : getenv("VPE_BRIDGE_TOKEN");
    if ((argc != 2 && argc != 3) || !token || strlen(token) != sizeof secret ||
        !*argv[1] || strspn(argv[1], "0123456789") != strlen(argv[1])) {
        fprintf(stderr, "usage: usb-bridge PORT [TOKEN] (default: VPE_BRIDGE_TOKEN)\n");
        return 2;
    }
    unsigned long port = strtoul(argv[1], NULL, 10);
    if (port > 65535) return 2;
    for (size_t i = 0; i < sizeof secret; ++i) {
        if (!isxdigit((unsigned char)token[i])) return 2;
        secret[i] = (uint8_t)token[i];
    }
    unsetenv("VPE_BRIDGE_TOKEN");
    const char *trace = getenv("VPE_TRACE");
    tracing = trace && !strcmp(trace, "1");
    struct sigaction sa = { .sa_handler = stop };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    int rc = libusb_init(&usb);
    if (rc < 0) {
        fprintf(stderr, "libusb_init: %s\n", libusb_error_name(rc));
        return 1;
    }
    int bound = bind_local((unsigned)port);
    if (bound < 0) {
        perror("loopback listener");
        libusb_exit(usb);
        return 1;
    }
    pthread_t threads[WORKERS];
    int started = 0;
    for (; started < WORKERS; ++started) {
        atomic_fetch_add(&workers, 1);
        int err = pthread_create(&threads[started], NULL, worker, NULL);
        if (err) {
            fprintf(stderr, "pthread_create: %s\n", strerror(err));
            atomic_fetch_sub(&workers, 1);
            stopping = 1;
            break;
        }
    }
    if (!stopping) {
        printf("READY %d\n", bound);
        fflush(stdout);
    }
    while (atomic_load(&workers)) {
        struct timeval tv = { .tv_usec = CANCEL_MS * 1000 };
        rc = libusb_handle_events_timeout(usb, &tv);
        if (rc < 0 && rc != LIBUSB_ERROR_INTERRUPTED) {
            fprintf(stderr, "USB event loop: %s\n", libusb_error_name(rc));
            stopping = 1;
        }
    }
    for (int i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    close(listener);
    release_device();
    libusb_exit(usb);
    return started == WORKERS ? 0 : 1;
}
