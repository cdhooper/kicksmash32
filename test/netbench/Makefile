#
# Builds netbench, the Amiga side of the TCP benchmark (see
# ../docs/netbench.md). Needs the m68k-amigaos-gcc cross compiler in PATH.
#
CC     := m68k-amigaos-gcc
CFLAGS := -Wall -Wextra -Os -m68000 -fomit-frame-pointer -mcrt=clib2
LDLIBS := -lgcc -lc -lamiga

all: netbench smashnet_stat

netbench: netbench.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

# Test tool which shows the poll statistics of a running smashnet
smashnet_stat: smashnet_stat.c ../../amiga/smashnet.h
	$(CC) $(CFLAGS) -Wno-pointer-sign -I../../amiga -I../../fw \
	    -DVERSION=\"\" -DBUILD_DATE=\"\" -o $@ $< $(LDLIBS)

clean:
	rm -f netbench smashnet_stat
