#!/usr/bin/env python3
# Usage: amiga_telnet_send_raw.py <host> <string>...
#
# Telnet to an Amiga and send each string as raw keystrokes (Python
# escapes such as \r, \x1b and \x03 are honoured; nothing is appended),
# printing what the Amiga sends back after each one. Use it to drive
# programs that do not return to a shell prompt, e.g. answering the
# reterm menu to reattach to a lost session or to cancel a requester:
#   amiga_telnet_send_raw.py amiga1 'reterm -A 11\r' 'E'
import socket, sys, time

if len(sys.argv) < 3:
    sys.exit(open(__file__).read().split('import')[0])
s = socket.create_connection((sys.argv[1], 23))
s.settimeout(0.3)


def rd(t):
    end = time.time() + t
    o = b''
    while time.time() < end:
        try:
            d = s.recv(4096)
            if not d:
                break
            o += d
        except socket.timeout:
            pass
    return o.replace(b'\xff', b'').decode('latin1')


print(rd(2))
for a in sys.argv[2:]:
    s.send(a.encode().decode('unicode_escape').encode('latin1'))
    print(rd(4))
