# KickSmash test area

This directory collects what is needed to test KickSmash firmware and
the Amiga tools (smash, smashftp, smashfs, smashnet, smashtool) on real Amigas:
procedures, helper programs that drive the Amigas remotely (telnet, KVM
keyboard/mouse/screen), and AmigaDOS test scripts. It is written for
people and for coding agents who need to run or extend these tests.

## Layout

| Path | Contents |
|------|----------|
| `README.md` | This overview |
| `docs/` | One document per topic (below) |
| `bin/` | Helper programs that run on the Linux host |
| `amiga/` | AmigaDOS scripts that run on the Amiga under test |
| `sample_local_*` | Examples of the local, uncommitted files |
| `local_*` | Your own lab details: host names, devices, passwords, quirks. Ignored by git (`.gitignore`) |

Committed files stay generic. Anything about a particular lab goes in a
`local_*` file, modelled on the matching `sample_local_*` file:

- `local_hosts.conf` (from `sample_local_hosts.conf`): machine-readable
  settings that the helpers and the test runner read.
- `local_lab_notes.md` (from `sample_local_lab_notes.md`): notes for
  people and agents about each machine. Read it first if it exists.

## Helper naming

Each helper name starts with what it talks to:

- `amiga_*` drives an Amiga shell (telnet).
- `kvm_*` drives an Amiga through a KVM (screen, keyboard, mouse).
- `kstest_*` is part of the KickSmash test suite.
- `lab_config.py` reads `local_hosts.conf` for the other helpers.

| Helper | Purpose |
|--------|---------|
| `bin/kstest_run.sh` | Run the scripted tests on one or more Amigas; prints PASS/FAIL per step |
| `bin/amiga_telnet_cmd.py` | Run shell commands on an Amiga over telnet, waiting for each prompt |
| `bin/amiga_telnet_send_raw.py` | Send raw keystrokes over telnet (reterm menus, requesters) |
| `bin/kvm_spider_ctl.py` | Lantronix Spider KVM: screenshot, typing, key combos, mouse |
| `bin/kvm_pikvm_ctl.sh` | PiKVM: screenshot, typing, key combos |
| `bin/kvm_find_pointer.py` | Find the Amiga mouse pointer in a screenshot |
| `bin/kvm_move_pointer.py` | Move the pointer to a point with the keyboard mouse, optionally click |
| `amiga/kstest_basic` | smash test, smashftp get/put, bank read/write/verify |
| `amiga/kstest_fwwrite` | Firmware update with `smash -y fwwrite` |

Each helper prints its usage when run without arguments.

## Documentation

- [docs/lab_setup.md](docs/lab_setup.md): how a test Amiga is connected
  (KickSmash USB, hostsmash server, serial consoles, BEC, KVM) and the
  local configuration files.
- [docs/amiga_access.md](docs/amiga_access.md): running commands on an
  Amiga (telnet, reterm, requesters, typing through a KVM), and resets.
- [docs/kvm_control.md](docs/kvm_control.md): screenshots, the keyboard
  mouse, finding the pointer, and Spider/PiKVM quirks.
- [docs/test_plan.md](docs/test_plan.md): the tests, how to run them
  (scripted and manual), and how to record results.
- [docs/smashnet_test.md](docs/smashnet_test.md): testing smashnet
  (host network helper privilege, Amiga bring-up, checks, known problems).
- [docs/netbench.md](docs/netbench.md): TCP send/receive throughput and
  transaction rate benchmark (netbench), with smashnet results.
- [docs/firmware_update.md](docs/firmware_update.md): updating KickSmash
  firmware with smash and hostsmash, and recovering a board.
- [docs/building.md](docs/building.md): building and installing the
  Amiga tools, firmware and hostsmash.
- [docs/troubleshooting.md](docs/troubleshooting.md): failures seen
  before and what fixed them.

## Quick start

1. `cp sample_local_hosts.conf local_hosts.conf; chmod 600 local_hosts.conf`
   and describe your Amigas and KVMs in it.
2. Start the hostsmash server for each Amiga (docs/lab_setup.md).
3. `bin/kstest_run.sh -n myamiga1` to see the commands, then
   `bin/kstest_run.sh myamiga1` to run them. This overwrites the scratch
   bank (4 by default) on that Amiga's KickSmash.
