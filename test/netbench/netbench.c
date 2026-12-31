/*
 * netbench - TCP throughput and transaction rate test for an Amiga
 *            TCP/IP stack (bsdsocket.library), e.g. over smashnet.
 *
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * The other end is ../bin/netbench_server.py, on any host that the Amiga
 * can reach. Each test uses its own TCP connection, and starts with an
 * 8-byte request: test letter, three zero bytes, 32-bit big-endian value.
 *   'S' value = byte count. The Amiga sends that many bytes; the server
 *       then answers with the count it received (4 bytes).
 *   'R' value = byte count. The server sends that many bytes.
 *   'E' value = message size. The server echoes every message of that
 *       size until the Amiga closes the connection.
 *
 * Usage: netbench <host> [-p port] [-s KB] [-r KB] [-i secs] [-m bytes]
 *                 [-b bytes]
 * See usage() below. docs/netbench.md describes how to run it.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/bsdsocket.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_PORT 5201

const char version_id[] = "$VER: netbench 1.0 (2026-12-30)";

struct Library *SocketBase;
struct Device  *TimerBase;
static struct timerequest timer_req;
static ULONG   eclock_freq;

static void
usage(void)
{
    printf("Usage: netbench <host> [options]\n"
           "    -p <port>   server TCP port (default %d)\n"
           "    -s <KB>     send test size (default 1024, 0 = skip)\n"
           "    -r <KB>     receive test size (default 1024, 0 = skip)\n"
           "    -i <secs>   transaction test time (default 10, 0 = skip)\n"
           "    -m <bytes>  transaction message size (default 64)\n"
           "    -b <bytes>  send/receive call size (default 8192)\n",
           DEFAULT_PORT);
}

/* Time in EClock ticks. A 32-bit count wraps after about 100 minutes. */
static ULONG
now(void)
{
    struct EClockVal ev;

    eclock_freq = ReadEClock(&ev);
    return (ev.ev_lo);
}

/* Converts EClock ticks to milliseconds, without 32-bit overflow */
static ULONG
ticks_to_ms(ULONG ticks)
{
    return ((ticks / eclock_freq) * 1000 +
            (ticks % eclock_freq) * 1000 / eclock_freq);
}

static int
user_abort(void)
{
    return ((SetSignal(0, 0) & SIGBREAKF_CTRL_C) != 0);
}

/* Opens a connection and sends the test request. Returns -1 on failure. */
static LONG
bench_connect(const struct sockaddr_in *addr, char test, ULONG value)
{
    LONG  sock;
    LONG  one = 1;
    UBYTE req[8];

    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        printf("socket failed: errno %ld\n", Errno());
        return (-1);
    }
    if (connect(sock, (struct sockaddr *) addr, sizeof (*addr)) < 0) {
        printf("connect failed: errno %ld\n", Errno());
        CloseSocket(sock);
        return (-1);
    }
    (void) setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one));
    req[0] = test;
    req[1] = req[2] = req[3] = 0;
    req[4] = value >> 24;
    req[5] = value >> 16;
    req[6] = value >> 8;
    req[7] = value;
    if (send(sock, req, sizeof (req), 0) != sizeof (req)) {
        printf("request send failed: errno %ld\n", Errno());
        CloseSocket(sock);
        return (-1);
    }
    return (sock);
}

/* Receives exactly len bytes. Returns 0 on success. */
static int
recv_all(LONG sock, UBYTE *buf, ULONG len)
{
    LONG got;

    while (len > 0) {
        got = recv(sock, buf, len, 0);
        if (got <= 0)
            return (1);
        buf += got;
        len -= got;
    }
    return (0);
}

static void
report_rate(const char *name, ULONG bytes, ULONG ticks)
{
    ULONG ms = ticks_to_ms(ticks);

    if (ms == 0)
        ms = 1;
    /* bytes * 1000 / 1024 / ms, ordered to stay within 32 bits */
    printf("%-8s %lu KB in %lu.%02lu sec  %lu KB/sec\n", name,
           bytes >> 10, ms / 1000, (ms % 1000) / 10,
           (bytes / ms) * 1000 / 1024 +
           (bytes % ms) * 1000 / ms / 1024);
}

static int
test_send(const struct sockaddr_in *addr, ULONG total, UBYTE *buf, ULONG blen)
{
    LONG  sock;
    LONG  sent;
    ULONG left = total;
    ULONG len;
    ULONG start;
    ULONG ticks;
    UBYTE ack[4];
    int   rc = 1;

    sock = bench_connect(addr, 'S', total);
    if (sock < 0)
        return (1);
    start = now();
    while (left > 0) {
        if (user_abort())
            goto done;
        len = (left < blen) ? left : blen;
        sent = send(sock, buf, len, 0);
        if (sent <= 0) {
            printf("send failed: errno %ld\n", Errno());
            goto done;
        }
        left -= sent;
    }
    /* The server's count shows that all of the data arrived there */
    if (recv_all(sock, ack, sizeof (ack))) {
        printf("send: no reply from server: errno %ld\n", Errno());
        goto done;
    }
    ticks = now() - start;
    if (*(ULONG *) ack != total) {
        printf("send: server received %lu of %lu bytes\n",
               *(ULONG *) ack, total);
        goto done;
    }
    report_rate("send", total, ticks);
    rc = 0;
done:
    CloseSocket(sock);
    return (rc);
}

static int
test_recv(const struct sockaddr_in *addr, ULONG total, UBYTE *buf, ULONG blen)
{
    LONG  sock;
    LONG  got;
    ULONG left = total;
    ULONG start;
    ULONG ticks;
    int   rc = 1;

    sock = bench_connect(addr, 'R', total);
    if (sock < 0)
        return (1);
    start = now();
    while (left > 0) {
        if (user_abort())
            goto done;
        got = recv(sock, buf, (left < blen) ? left : blen, 0);
        if (got <= 0) {
            printf("recv failed with %lu bytes left: errno %ld\n",
                   left, Errno());
            goto done;
        }
        left -= got;
    }
    ticks = now() - start;
    report_rate("receive", total, ticks);
    rc = 0;
done:
    CloseSocket(sock);
    return (rc);
}

static int
test_iops(const struct sockaddr_in *addr, ULONG secs, ULONG msglen,
          UBYTE *buf)
{
    LONG  sock;
    ULONG count = 0;
    ULONG start;
    ULONG ticks = 0;
    ULONG ms;
    ULONG pos;
    int   rc = 1;

    sock = bench_connect(addr, 'E', msglen);
    if (sock < 0)
        return (1);
    for (pos = 0; pos < msglen; pos++)
        buf[pos] = pos;
    start = now();
    while (ticks_to_ms(ticks) < secs * 1000) {
        if (user_abort())
            goto done;
        buf[0] = count;
        if (send(sock, buf, msglen, 0) != (LONG) msglen) {
            printf("iops: send failed: errno %ld\n", Errno());
            goto done;
        }
        if (recv_all(sock, buf + msglen, msglen)) {
            printf("iops: receive failed: errno %ld\n", Errno());
            goto done;
        }
        if (memcmp(buf, buf + msglen, msglen) != 0) {
            printf("iops: reply %lu differs from request\n", count);
            goto done;
        }
        count++;
        ticks = now() - start;
    }
    ms = ticks_to_ms(ticks);
    printf("%-8s %lu x %lu bytes in %lu.%02lu sec  %lu IOPS\n", "iops",
           count, msglen, ms / 1000, (ms % 1000) / 10,
           (count * 1000 + ms / 2) / ms);
    rc = 0;
done:
    CloseSocket(sock);
    return (rc);
}

int
main(int argc, char **argv)
{
    struct sockaddr_in addr;
    struct hostent    *he;
    const char *host = NULL;
    ULONG  port     = DEFAULT_PORT;
    ULONG  send_kb  = 1024;
    ULONG  recv_kb  = 1024;
    ULONG  secs     = 10;
    ULONG  msglen   = 64;
    ULONG  blen     = 8192;
    ULONG  bufsize;
    UBYTE *buf;
    int    arg;
    int    rc = RETURN_FAIL;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if ((ptr[0] == '-') && (ptr[1] != '\0') && (arg + 1 < argc)) {
            ULONG val = strtoul(argv[++arg], NULL, 0);
            switch (ptr[1]) {
                case 'p': port    = val; break;
                case 's': send_kb = val; break;
                case 'r': recv_kb = val; break;
                case 'i': secs    = val; break;
                case 'm': msglen  = val; break;
                case 'b': blen    = val; break;
                default:
                    usage();
                    return (RETURN_FAIL);
            }
        } else if ((ptr[0] != '-') && (host == NULL)) {
            host = ptr;
        } else {
            usage();
            return (RETURN_FAIL);
        }
    }
    if ((host == NULL) || (blen == 0) || (msglen == 0) || (msglen > 32768) ||
        (send_kb > 0x3fffff) || (recv_kb > 0x3fffff)) {
        usage();
        return (RETURN_FAIL);
    }

    SocketBase = OpenLibrary((STRPTR) "bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("Can't open bsdsocket.library: is the TCP/IP stack running?\n");
        return (RETURN_FAIL);
    }
    if (OpenDevice((STRPTR) TIMERNAME, UNIT_ECLOCK,
                   (struct IORequest *) &timer_req, 0) != 0) {
        printf("Can't open timer.device\n");
        goto fail_timer;
    }
    TimerBase = timer_req.tr_node.io_Device;

    bufsize = (blen > msglen * 2) ? blen : msglen * 2;
    buf = AllocMem(bufsize, MEMF_PUBLIC | MEMF_CLEAR);
    if (buf == NULL) {
        printf("Can't allocate %lu bytes\n", bufsize);
        goto fail_alloc;
    }

    memset(&addr, 0, sizeof (addr));
    addr.sin_len    = sizeof (addr);
    addr.sin_family = AF_INET;
    addr.sin_port   = port;
    addr.sin_addr.s_addr = inet_addr((STRPTR) host);
    if (addr.sin_addr.s_addr == INADDR_NONE) {
        he = gethostbyname((STRPTR) host);
        if (he == NULL) {
            printf("Unknown host %s\n", host);
            goto fail_host;
        }
        memcpy(&addr.sin_addr, he->h_addr, sizeof (addr.sin_addr));
    }

    rc = RETURN_OK;
    if ((send_kb != 0) && test_send(&addr, send_kb << 10, buf, blen))
        rc = RETURN_ERROR;
    if ((recv_kb != 0) && test_recv(&addr, recv_kb << 10, buf, blen))
        rc = RETURN_ERROR;
    if ((secs != 0) && test_iops(&addr, secs, msglen, buf))
        rc = RETURN_ERROR;

fail_host:
    FreeMem(buf, bufsize);
fail_alloc:
    CloseDevice((struct IORequest *) &timer_req);
fail_timer:
    CloseLibrary(SocketBase);
    return (rc);
}
