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

smashnet polls Kicksmash for a received frame every 20 ms
(`SMASHNET_POLL_US` in `amiga/smashnet.h`) and takes one frame per poll.
That is 50 frames per second, which is where 45 transactions per second
and 55-59 KB/sec receive come from. The speed of a single Kicksmash
message, and the CPU, make no measurable difference to these numbers.

## Results 2026-12-30

"Before" is release 2.2 plus the smashnet fixes; "after" adds the faster
CRC, the CRC done outside the cache-off code, and the send flow control.
Three runs each, smashnet as the only interface:

| Test | 68060 50 MHz before | after | 68040 before | after |
|------|---------------------|-------|--------------|-------|
| send KB/sec | 21-23 | 20 | 21 | 20-21 |
| receive KB/sec | 58-59 | 58-59 | 55-56 | 55-56 |
| IOPS (64 bytes) | 45 | 45 | 44-45 | 44-45 |
