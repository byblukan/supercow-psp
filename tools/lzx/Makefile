CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c99 -D_FILE_OFFSET_BITS=64
# Vendored libmspack headers (mspack.h, lzx.h, system.h, macros.h,
# readbits.h, readhuff.h) copied verbatim from
# https://github.com/kyz/libmspack (libmspack/mspack/), retained
# in ./libmspack/ as the unfetched-patch reference clone.
INCLUDES := -Imspack

all: xnb_lzx

# lzxd_xnb.c is a vendored copy of upstream lzxd.c with one local patch
# (stop frame loop when requested output is produced; see top of that file).
# Diff vs. upstream: diff -u libmspack/libmspack/mspack/lzxd.c lzxd_xnb.c
xnb_lzx: xnb_lzx.c lzxd_xnb.c mspack/lzx.h mspack/mspack.h \
         mspack/system.h mspack/readbits.h mspack/readhuff.h \
         mspack/macros.h
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ xnb_lzx.c lzxd_xnb.c

clean:
	rm -f xnb_lzx

.PHONY: all clean
