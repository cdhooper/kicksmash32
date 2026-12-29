# Testing smashnet

smashnet.device is a SANA-II Ethernet driver that carries the Amiga's
network traffic over the KickSmash message link to a hostsmash server
started with `-n`. Background: `../../doc/sw_smashnet.txt`.

This test is manual. Run it with smashnet as the Amiga's only network
interface: with a second Ethernet card up on the same subnet, a TCP
connection to the smashnet address stopped the whole TCP/IP stack (see
"Known problems"). That means the Amiga has no telnet until smashnet is
up, so the first commands are typed through a KVM (kvm_control.md) or a
serial shell.

## What is involved

| Part | Where | Notes |
|------|-------|-------|
| `hostsmash -n macvtap` | host that owns the KickSmash USB port | starts the helper `hostsmash_netif` |
| `hostsmash_netif` | same host | needs network-admin privilege (below) |
| `amiga-vtap0` | same host | macvtap interface on the uplink, with its own MAC; created by the helper and removed when hostsmash exits |
| `smashnet` (program) or `smashnet.device` in `Devs:Networks` | Amiga | the program creates the device in memory and runs until Ctrl-C |
| `Devs:NetInterfaces/smashnet` | Amiga | Roadshow interface file (`amiga/smashnet.netif`): `device=smashnet.device`, `configure=dhcp` |

## Host setup (Linux)

`hostsmash_netif` must be able to create the macvtap interface. Without
privilege it re-executes itself through `pkexec`, which needs a terminal
and a password, so a server started over ssh fails with "Error creating
textual authentication agent". Give a copy of the helper the capability
once, as root:

    mkdir -p ~/ksnet
    cp sw/objs.x86_64/hostsmash sw/objs.x86_64/hostsmash_netif ~/ksnet/
    sudo setcap cap_dac_override,cap_net_admin+ep ~/ksnet/hostsmash_netif
    getcap ~/ksnet/hostsmash_netif

- The copy must be on a local filesystem that is not mounted `nosuid`.
  File capabilities are ignored on `/tmp` when it is `nosuid`, and on NFS.
- The capability is lost when the file is replaced; repeat `setcap` after
  copying a new build.
- hostsmash runs the first `hostsmash_netif` in `PATH`, so put the
  directory of the privileged copy first, or an unprivileged one (e.g. a
  symlink to the build directory) is used instead.

Start the server (stop the normal one for that board first, by PID):

    cd ~/ksnet
    PATH=$HOME/ksnet:$PATH setsid nohup ./hostsmash -d <dev> -n macvtap \
        -M home <dir> </dev/null >/tmp/hostsmash_<amiga>.log 2>&1 & disown

The log must show, within a few seconds:

    Network mode: macvtap
    Created macvtap interface amiga-vtap0 on eth0 (netlink)
    Created host shim amiga-shim0 on eth0
    HW MAC is 02:..

and `ip -br link` lists `amiga-vtap0` and `amiga-shim0`. The shim lets
the server host itself reach the Amiga's smashnet address.

## Amiga setup

1. Keep the normal network from starting at boot. With Roadshow that is
   `S:Network-Startup`; rename it (`rename S:Network-Startup
   S:Network-Startup.off`) and reboot. Rename it back afterwards.
2. Make sure the `-n` server is running on the host (above). It must be
   up before smashnet starts: smashnet asks the host for its MAC address
   when it starts, and if the server is not there it makes one up
   ("ngetmac fail", "Use MAC 02:80:..."), which does not match
   `amiga-vtap0`. DHCP then still succeeds (broadcast) but nothing
   addressed to the Amiga arrives.
3. Through the KVM, in a shell window:

       run <NIL: >NIL: SYS:Util/smashnet
       AddNetInterface smashnet
       ShowNetStatus INTERFACES
       run >NIL: <NIL: Sys:Util/Reterm -p 23 -d 20

   The last line is whatever the disabled startup file used to start the
   telnet shell. AddNetInterface with DHCP takes up to a minute and
   reports `Interface "smashnet" configured, address = ...`; the server
   log shows `Amiga IP is <address>; host route via amiga-shim0`.

Notes:

- `smashnet` takes no arguments (`smashnet -h` starts the driver). Start
  it with `run <NIL: >NIL:`, or it blocks the shell.
- `AddNetInterface smashnet` needs `Devs:NetInterfaces/smashnet`. A path
  also works, so the file can be fetched first without a network:
  `smashftp get <path>/amiga/smashnet.netif RAM:smashnet`, then
  `AddNetInterface RAM:smashnet`.
- The interface's Received/Sent counters in `ShowNetStatus INTERFACES`
  stay at 0; they are no indication of traffic.

## Checks

From another machine on the same network (`<ip>` from the server log):

    ping -c 10 <ip>
    ping -c 10 -s 1400 <ip>
    ip neigh | grep <ip>          # must show the HW MAC from the server log
    bin/amiga_telnet_cmd.py <ip> 30 "version" "smash -i"
    bin/amiga_telnet_cmd.py <ip> 150 "list SYS: ALL" | wc -c

then smashftp and ping at the same time, since both share the KickSmash
message link:

    ping -c 30 -i 0.3 <ip> &
    bin/amiga_telnet_cmd.py <ip> 100 \
        "smashftp get <dir>/ftp_src.bin RAM:n.bin" \
        "smashftp put RAM:n.bin <dir>/<amiga>_net_put.bin" "delete RAM:n.bin"
    cmp ftp_src.bin <amiga>_net_put.bin

Pass when:

- ping has no loss while the link is otherwise idle (round trips of
  15-350 ms are normal), and the neighbour entry carries the macvtap MAC;
- the telnet commands return, and the long listing arrives complete
  (a few hundred KB);
- both smashftp transfers finish and the file compares equal. Some ping
  loss during the transfers is acceptable (20% seen on one machine).

Do not use `smash test` as a check while smashnet is running: its
"Message buffer" step fails with "message buffers should be empty",
because smashnet's packets are in those buffers.

## Stopping

- Rename the startup file back and reboot the Amiga. `RemoveNetInterface
  smashnet` fails with "Device busy" once the interface has been
  configured, and `break <cli> C` on the smashnet process then only waits
  for the client to close.
- On the host, stop the `-n` server by PID (`pgrep -a -x hostsmash`); the
  helper exits with it and removes `amiga-vtap0` and `amiga-shim0`.
  Restart the normal server.
- The first smashftp after that may print a few `Removed <addr> tag=...`
  lines (left-over network frames being discarded); it is harmless.

## Known problems

With smashnet added as a second interface next to an Ethernet card on
the same subnet (A3000, Roadshow, A2065), on firmware with and without
the 2026-12-28 USB transmit fix:

- DHCP and ping on the smashnet address work, but opening a TCP
  connection (telnet) to it stops the Amiga's TCP/IP stack on all
  interfaces. The Amiga itself keeps running (a serial shell still
  answers). Only a reboot recovers it.
- `ConfigureNetInterface <other-interface> DOWN` with smashnet up did not
  return and also left the stack dead.
- AddNetInterface ends with `Interface "smashnet" not configured; IP
  address could not be changed` although the interface has an address.

The same machine passes every check when smashnet is its only interface.

Other pitfalls:

- A carriage return typed on the KickSmash console ends its message
  service and the hostsmash server exits ("Kicksmash message interface
  terminated"). After `reset amiga` from that console, restart the server
  before starting smashnet. Rebooting from the Amiga shell (`reboot`)
  leaves the server running.
- A serial shell at 9600 baud drops typed characters when a whole line
  is sent at once; send characters about 80 ms apart.

## Results 2026-12-28

Firmware with the USB transmit fix, smashnet as the only interface:

| Check | A3000 68060, KS32 rev 4 | A4000T, KS32 rev 7 |
|-------|-------------------------|--------------------|
| DHCP address | pass | pass |
| ping, 10 packets | 10/10 | 10/10 |
| ping -s 1400, 10 packets | 10/10 | 10/10 |
| neighbour entry has the macvtap MAC | yes | yes |
| telnet commands over smashnet | pass | pass |
| `list SYS: ALL` over telnet | 348 KB received | 228 KB received |
| smashftp get + put during ping | files equal, ping 30/30 | files equal, ping 24/30 |
