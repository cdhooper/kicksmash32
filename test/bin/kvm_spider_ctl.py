#!/usr/bin/env python3
"""Lantronix Spider KVM (e-RIC RFB) client: screenshot, keyboard, mouse.

usage: kvm_spider_ctl.py -H host [-u user] [-p password] cmd...
  shot:FILE.png        save screenshot, upscaled 3x to 960x720 (needs ImageMagick)
  type:TEXT            type US-layout text (\n = Enter, \t = Tab)
  key:NAME             tap a key: enter esc tab bs del space up down left right
                       shift ctrl alt ralt lamiga ramiga help f1..f12
  combo:A+B+KEY[*N]    hold A,B (e.g. lamiga, shift, alt), tap KEY N times;
                       KEY may also be a letter or digit (combo:ramiga+p);
                       lamiga+right*N moves the Amiga pointer, lamiga+alt = left click
  move:X,Y             move pointer; X,Y in 640x480 (= shot pixel * 2/3)
  click:X,Y[,MASK]     move + click (MASK 1=left 4=right, default 1)
  wait:SECS            pause
  sync                 ask the KVM to resync the mouse
Commands run in order in one session, e.g.
  kvm_spider_ctl.py -H spider1 combo:lamiga+right*20 wait:1 shot:/tmp/s.png
Keys go to the active Amiga window: click it first. Absolute moves and
clicks are unreliable on an Amiga (mouse acceleration); prefer the keyboard
mouse (kvm_move_pointer.py, docs/kvm_control.md).
The user and password default to <host>_USER and <host>_PASS from the lab
configuration (lab_config.py), else SPIDERKVM_USER / SPIDERKVM_PASS.
The session id is cached in ~/.cache/kvm_spider_ctl_<host>.session because
the Spider allows only 25 open sessions and has no logout request.
"""
import os
import http.client, asyncio, hashlib, ssl, struct, sys, time, urllib.parse, urllib.request, http.cookiejar
import websockets

# JS keyCode -> Spider key number (from client/core/input/util.js)
JSMAP = {8:13,9:14,13:27,16:41,17:54,18:55,19:74,20:28,27:59,32:56,33:77,34:80,35:79,36:76,
 37:82,38:81,39:84,40:83,44:72,45:75,46:78,48:10,49:1,50:2,51:3,52:4,53:5,54:6,55:7,56:8,57:9,
 59:38,61:12,65:29,66:47,67:45,68:31,69:17,70:32,71:33,72:34,73:22,74:35,75:36,76:37,77:49,
 78:48,79:23,80:24,81:15,82:18,83:30,84:19,85:21,86:46,87:16,88:44,89:20,90:43,112:60,113:61,
 114:62,115:63,116:64,117:65,118:66,119:67,120:68,121:69,122:70,123:71,173:11,186:38,187:12,
 188:50,189:11,190:51,191:52,192:0,219:25,220:40,221:26,222:39}
SHIFT = 41
NAMED = {'enter':27,'return':27,'esc':59,'tab':14,'bs':13,'backspace':13,'del':78,'space':56,
 'up':81,'down':83,'left':82,'right':84,'shift':41,'ctrl':54,'alt':55,'ralt':57,
 'lamiga':105,'ramiga':107,'help':106, **{f'f{i}':59+i for i in range(1,13)}}
# US layout: char -> (JS keyCode, shifted)
CH = {}
for c in 'abcdefghijklmnopqrstuvwxyz': CH[c]=(ord(c.upper()),0); CH[c.upper()]=(ord(c.upper()),1)
for i,c in enumerate('0123456789'): CH[c]=(48+i,0)
for i,c in enumerate(')!@#$%^&*('): CH[c]=(48+i,1)
for k,(a,b) in {186:(';',':'),187:('=','+'),188:(',','<'),189:('-','_'),190:('.','>'),
                191:('/','?'),192:('`','~'),219:('[','{'),220:('\\','|'),221:(']','}'),
                222:("'",'"')}.items(): CH[a]=(k,0); CH[b]=(k,1)
CH[' ']=(32,0); CH['\n']=(13,0); CH['\t']=(9,0)

def login(host, user, pw):
    """
    Return (pp_session_id, opener). The session id is cached in
    ~/.cache/kvm_spider_ctl_<host>.session and reused while the KVM
    still accepts it. The Spider allows only 25 open sessions and has no
    logout request, so logging in on every run soon locks out all logins.
    """
    ctx = ssl._create_unverified_context()
    cache = os.path.expanduser(f'~/.cache/kvm_spider_ctl_{host}.session')

    def opener(tok=None):
        cj = http.cookiejar.CookieJar()
        if tok:
            cj.set_cookie(http.cookiejar.Cookie(0, 'pp_session_id', tok, None,
                          False, host, False, False, '/', True, False, None,
                          True, None, None, {}))
        return cj, urllib.request.build_opener(
            urllib.request.HTTPCookieProcessor(cj),
            urllib.request.HTTPSHandler(context=ctx))

    try:
        tok = open(cache).read().strip()
        _, op = opener(tok)
        page = op.open(f'https://{host}/home.asp', timeout=10).read()
        if tok and b'auth.asp' not in page[:400]:
            return tok, op              # Cached session is still valid
    except Exception:
        pass

    cj, op = opener()
    data = urllib.parse.urlencode({'login':user,'password':pw,'nickname':'','action_login':'Login'}).encode()
    try: op.open(f'https://{host}/auth.asp', data, timeout=10).read()
    except Exception: pass
    for c in cj:
        if c.name == 'pp_session_id':
            try:
                os.makedirs(os.path.dirname(cache), exist_ok=True)
                fd = os.open(cache, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                os.write(fd, c.value.encode()); os.close(fd)
            except OSError:
                pass
            return c.value, op
    raise SystemExit('login failed: no pp_session_id')

class Spider:
    def __init__(s, ws): s.ws=ws; s.buf=b''
    async def recv(s, n, timeout=5):
        while len(s.buf) < n:
            s.buf += await asyncio.wait_for(s.ws.recv(), timeout)
        r, s.buf = s.buf[:n], s.buf[n:]; return r
    async def drain(s, t=0.3):
        try:
            while True: s.buf += await asyncio.wait_for(s.ws.recv(), t)
        except asyncio.TimeoutError: pass
    async def key(s, code, down):
        await s.ws.send(struct.pack('>BBH', 4, 0, code | (0x8000 if down else 0)))
    async def tap(s, code, shift=False):
        if shift: await s.key(SHIFT, 1)
        await s.key(code, 1); await asyncio.sleep(0.03); await s.key(code, 0)
        if shift: await s.key(SHIFT, 0)
        await asyncio.sleep(0.05)
    async def ptr(s, x, y, mask=0, wheel=0):
        await s.ws.send(struct.pack('>BBHHH', 5, mask, x, y, wheel & 0xffff))

async def main(argv):
    host = user = pw = None
    while argv and argv[0] in ('-H','-u','-p'):
        o, v = argv[0], argv[1]; argv = argv[2:]
        if o=='-H': host=v
        elif o=='-u': user=v
        else: pw=v
    if not argv or argv[0] in ('-h', '--help') or not host:
        print(__doc__); return
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import lab_config
    conf = lab_config.load()
    user = user or lab_config.get(host, 'USER', conf=conf) or os.environ.get('SPIDERKVM_USER')
    pw = pw or lab_config.get(host, 'PASS', conf=conf) or os.environ.get('SPIDERKVM_PASS')
    if user is None or pw is None:
        raise SystemExit(f'{host}: no user/password: set {lab_config.host_key(host, "USER")} '
                         f'and {lab_config.host_key(host, "PASS")} in {lab_config.conf_path()}')
    tok, op_http = login(host, user, pw)
    ctx = ssl._create_unverified_context()
    async with websockets.connect(f'wss://{host}:443/ws', ssl=ctx, subprotocols=['binary'],
                                  additional_headers={'Cookie': f'pp_session_id={tok}'},
                                  max_size=None, open_timeout=10) as ws:
        sp = Spider(ws)
        await ws.send(b'e-RIC AUTH=')
        ver = await sp.recv(16); print('server', ver)
        await ws.send(b'e-RIC RFB 01.23\n')
        hdr, caps = await sp.recv(2)
        assert hdr == 32, hdr
        await ws.send(bytes([32, 1, 1, 0, 0,0,0,0, 0]))           # session-id auth
        h, ln = await sp.recv(2); assert h == 33, h
        salt = (await sp.recv(ln))[:-1].decode('latin1')
        md = hashlib.md5((salt + tok).encode()).hexdigest()
        await ws.send(bytes([33, len(md)+1]) + md.encode() + b'\0')
        r = await sp.recv(8)
        if r[0] != 34: raise SystemExit(f'auth failed {r!r}')
        await sp.drain(1.0)                 # name, OSD, kbd layout, cap table
        await ws.send(bytes([1, 0]))        # ClientInit, shared
        await sp.drain(1.0)
        sp.buf = b''      # pointer coords are in the 640x480 framebuffer (2x screenshot.jpg)
        for cmd in argv:
            op, _, arg = cmd.partition(':')
            opener = op_http
            if op == 'type':
                for c in arg.encode().decode('unicode_escape'):
                    kc, sh = CH[c]; await sp.tap(JSMAP[kc], sh)
            elif op == 'key':
                await sp.tap(NAMED[arg.lower()])
            elif op == 'combo':
                # combo:mod+mod+key[*N]  hold modifiers, tap last key N times
                keys, _, cnt = arg.lower().partition('*')
                names = keys.split('+')
                mods, last = names[:-1], names[-1]
                kn = lambda n: NAMED[n] if n in NAMED else JSMAP[CH[n][0]]
                for m in mods:
                    await sp.key(kn(m), 1); await asyncio.sleep(0.03)
                for _ in range(int(cnt) if cnt else 1):
                    await sp.key(kn(last), 1); await asyncio.sleep(0.04)
                    await sp.key(kn(last), 0); await asyncio.sleep(0.04)
                for m in reversed(mods):
                    await sp.key(kn(m), 0); await asyncio.sleep(0.03)
            elif op == 'move':
                x, y = map(int, arg.split(',')); await sp.ptr(x, y)
            elif op == 'click':
                a = list(map(int, arg.split(','))); m = a[2] if len(a)>2 else 1
                await sp.ptr(a[0], a[1]); await asyncio.sleep(0.1)
                await sp.ptr(a[0], a[1], m); await asyncio.sleep(0.1)
                await sp.ptr(a[0], a[1], 0)
            elif op == 'sync':
                await ws.send(bytes([134, 2]))
            elif op == 'shot':
                import subprocess, tempfile
                try: jpg = opener.open(f'https://{host}/screenshot.jpg', timeout=10).read()
                except http.client.IncompleteRead as e: jpg = e.partial
                with tempfile.NamedTemporaryFile(suffix='.jpg') as f:
                    f.write(jpg); f.flush()
                    subprocess.run(['magick', f.name, '-resize', '300%', arg], check=True)
                print('saved', arg)
            elif op == 'wait':
                await asyncio.sleep(float(arg))
            await sp.drain(0.05)
        await asyncio.sleep(0.3)

asyncio.run(main(sys.argv[1:]))
