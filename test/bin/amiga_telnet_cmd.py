#!/usr/bin/env python3
# Usage: amiga_telnet_cmd.py <host> <timeout_sec> <cmd>...
#
# Telnet to an Amiga shell, send each cmd and wait for the "N.path:>"
# prompt before sending the next one. Output is copied to stdout.
# Exit status: 0 all commands done, 2 timeout waiting for a prompt,
# 3 an AmigaOS requester opened ("Select an item" from reterm); clear it
# with amiga_telnet_send_raw.py (see docs/amiga_access.md).
# Do not queue further commands after one that may block on a volume
# (home:), as they are typed into the requester's console.
import socket, sys, time, re
if len(sys.argv) < 4:
    sys.exit(__doc__ if __doc__ else open(__file__).read().split('import')[0])
host, tmo = sys.argv[1], float(sys.argv[2])
s = socket.create_connection((host, 23), timeout=10)
prompt = re.compile(rb'\n?\d+\.[^\n>]*:> ?$')

def rd(t):
    end = time.time() + t
    out = b''
    while time.time() < end:
        s.settimeout(max(0.05, min(1.0, end - time.time())))
        try:
            d = s.recv(4096)
        except socket.timeout:
            continue
        if not d:
            break
        clean = b''
        i = 0
        while i < len(d):
            if d[i] == 255 and i + 2 < len(d):
                if d[i+1] in (251, 252, 253, 254):
                    s.send(bytes([255, 252 if d[i+1] == 253 else 254, d[i+2]]))
                i += 3
                continue
            clean += d[i:i+1]
            i += 1
        out += clean
        sys.stdout.write(clean.decode('latin1')); sys.stdout.flush()
        if prompt.search(out.rstrip(b' ') + b' ') or prompt.search(out):
            return out, True
        if b'Select an item' in out:
            print('\n[amiga_telnet_cmd: REQUESTER OPEN - stopping]')
            s.close(); sys.exit(3)
    return out, False

rd(3)
for c in sys.argv[3:]:
    s.send(c.encode() + b'\n')
    out, ok = rd(tmo)
    if not ok:
        print('\n[amiga_telnet_cmd: TIMEOUT waiting for prompt after: %s]' % c)
        s.close(); sys.exit(2)
s.close()
