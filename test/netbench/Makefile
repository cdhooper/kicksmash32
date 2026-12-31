#
# Builds netbench, the Amiga side of the TCP benchmark (see
# ../docs/netbench.md). Needs the m68k-amigaos-gcc cross compiler in PATH.
#
CC     := m68k-amigaos-gcc
CFLAGS := -Wall -Wextra -Os -m68000 -fomit-frame-pointer -mcrt=clib2
LDLIBS := -lgcc -lc -lamiga

netbench: netbench.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f netbench
