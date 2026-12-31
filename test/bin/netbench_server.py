#!/usr/bin/env python3
"""Usage: netbench_server.py [-p PORT] [-b ADDRESS]

Host side of the Amiga TCP benchmark netbench (../netbench/netbench.c).
Listens on PORT (default 5201) and serves any number of connections until
interrupted. Each connection is one test, started by an 8-byte request:
test letter, three zero bytes, 32-bit big-endian value.
  S  value = byte count: read that many bytes, then answer with the count
     received (4 bytes).
  R  value = byte count: send that many bytes.
  E  value = message size: echo every message of that size until the
     client closes the connection.
One line is logged per finished test. See ../docs/netbench.md.
"""
import argparse
import socket
import struct
import sys
import threading
import time


def recv_exact(conn, count):
    """Read exactly count bytes; return None if the peer closed first."""
    data = bytearray()
    while len(data) < count:
        chunk = conn.recv(min(65536, count - len(data)))
        if not chunk:
            return None
        data += chunk
    return bytes(data)


def serve(conn, peer):
    name = "%s:%d" % peer
    try:
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        req = recv_exact(conn, 8)
        if req is None:
            return
        test = chr(req[0])
        value = struct.unpack(">I", req[4:8])[0]
        start = time.monotonic()
        if test == "S":
            got = 0
            while got < value:
                chunk = conn.recv(min(65536, value - got))
                if not chunk:
                    break
                got += len(chunk)
            conn.sendall(struct.pack(">I", got))
            secs = time.monotonic() - start
            log("%s send    %d of %d bytes in %.2f sec, %d KB/sec" %
                (name, got, value, secs, got / 1024 / max(secs, 1e-6)))
        elif test == "R":
            block = bytes(range(256)) * 256
            left = value
            while left > 0:
                conn.sendall(block[:min(left, len(block))])
                left -= min(left, len(block))
            secs = time.monotonic() - start
            log("%s receive %d bytes in %.2f sec, %d KB/sec" %
                (name, value, secs, value / 1024 / max(secs, 1e-6)))
        elif test == "E":
            count = 0
            while value > 0:
                msg = recv_exact(conn, value)
                if msg is None:
                    break
                conn.sendall(msg)
                count += 1
            secs = time.monotonic() - start
            log("%s iops    %d x %d bytes in %.2f sec, %d IOPS" %
                (name, count, value, secs, count / max(secs, 1e-6)))
        else:
            log("%s unknown test %r" % (name, test))
    except OSError as err:
        log("%s error: %s" % (name, err))
    finally:
        conn.close()


def log(text):
    print(time.strftime("%H:%M:%S"), text, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[1])
    parser.add_argument("-p", "--port", type=int, default=5201)
    parser.add_argument("-b", "--bind", default="",
                        help="local address to listen on (default: all)")
    args = parser.parse_args()
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((args.bind, args.port))
        srv.listen(8)
        log("netbench server listening on port %d" % args.port)
        try:
            while True:
                conn, peer = srv.accept()
                threading.Thread(target=serve, args=(conn, peer),
                                 daemon=True).start()
        except KeyboardInterrupt:
            return 0


if __name__ == "__main__":
    sys.exit(main())
