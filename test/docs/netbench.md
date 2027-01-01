# TCP benchmark (netbench)

netbench measures what an Amiga TCP/IP stack delivers over a network
interface: send throughput, receive throughput, and small request/reply
transactions per second ("IOPS"). It was written to compare smashnet
builds, but works over any interface.

| Part | Where |
|------|-------|
| `netbench/netbench.c` | Amiga program (bsdsocket.library); `make` in `netbench/` with the cross compiler in `PATH` (building.md) |
| `bin/netbench_server.py` | any host the Amiga can reach; needs only Python 3 |

## Running

On the host (TCP port 5201 must be reachable from the Amiga):

    bin/netbench_server.py

On the Amiga, with the interface under test as its only route to the
host (for smashnet, set it up as in smashnet_test.md):

    netbench <host-address>

Output:

    send     1024 KB in 47.34 sec  21 KB/sec
    receive  1024 KB in 18.32 sec  55 KB/sec
    iops     449 x 64 bytes in 10.01 sec  45 IOPS

- send: the Amiga sends 1024 KB; the time ends when the server confirms
  that it received all of it.
- receive: the server sends 1024 KB.
- iops: for 10 seconds the Amiga sends a 64-byte message and waits for
  the server to echo it (TCP_NODELAY on both ends). The reply is compared
  with the request.

Options: `-s <KB>` and `-r <KB>` set the sizes (0 skips the test),
`-i <secs>` the transaction test time, `-m <bytes>` the message size,
`-b <bytes>` the size of each send/receive call, `-p <port>` the port.
The return code is 5 or more if a test failed. The server logs one line
per test with its own measurement.

To compare two smashnet builds, reboot the Amiga between them: the
interface can not be removed once it is configured (smashnet_test.md).
Run each build three times; the results repeat within a few percent.

## What limits smashnet

smashnet polls Kicksmash for received frames and takes one frame per
poll, so the poll interval sets the speed. Up to 2026-12-30 the interval
was fixed at 20 ms: 50 frames per second, which is where 45 transactions
per second and 55-59 KB/sec receive came from. The speed of a single
Kicksmash message, and the CPU, made no measurable difference.

The interval now adapts (`SMASHNET_POLL_START_MS` and
`SMASHNET_POLL_MAX_MS` in `amiga/smashnet.h`): it is halved after a poll
that found a frame, down to 0 (poll again at once), and doubled after a
poll that found none, up to 128 ms.

## Results 2026-12-30

"Before" is release 2.2 plus the smashnet fixes; "after" adds the faster
CRC, the CRC done outside the cache-off code, and the send flow control.
Three runs each, smashnet as the only interface:

| Test | 68060 50 MHz before | after | 68040 before | after |
|------|---------------------|-------|--------------|-------|
| send KB/sec | 21-23 | 20 | 21 | 20-21 |
| receive KB/sec | 58-59 | 58-59 | 55-56 | 55-56 |
| IOPS (64 bytes) | 45 | 45 | 44-45 | 44-45 |

## Results 2026-12-31: adaptive poll interval

Same setup; "fixed" is the "after" column above.

| Test | 68060 50 MHz fixed 20 ms | adaptive | 68040 fixed 20 ms | adaptive |
|------|--------------------------|----------|-------------------|----------|
| send KB/sec | 20 | 135 | 20-21 | 108-112 |
| receive KB/sec | 58-59 | 184-192 | 55-56 | 159-161 |
| IOPS (64 bytes) | 45 | 43 | 44-45 | 37 |

Ping on an idle link: 66-284 ms (68060) and 22-500 ms (68040) round
trip, no loss in 10 packets.

Dropping the interval straight to 0 after a poll that found a frame
(instead of halving it) was slower in every test, so halving was kept:

| Test | 68060 50 MHz | 68040 |
|------|--------------|-------|
| send KB/sec | 107-111 | 83-87 |
| receive KB/sec | 170-176 | 140-145 |
| IOPS (64 bytes) | 36-38 | 25-26 |

## Post-send poll (2026-12-31)

Polling again a fixed time after each transmit was swept from 1 to 20 ms
on a 68060, a 68040 and a 68000 (`../tcp_sweep.txt`). It made no
measurable difference, because with the adaptive interval there is
rarely a later poll to bring forward, and the code was removed. On the
68000 (7 MHz) the adaptive poll gives 20 KB/sec send, 31 KB/sec receive
and 13 IOPS.

`netbench/smashnet_stat` prints the driver's poll counters (polls,
polls which found a frame, frames sent, current interval).
