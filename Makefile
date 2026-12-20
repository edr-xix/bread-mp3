CC = arm-linux-gnueabihf-gcc
STRIP = arm-linux-gnueabihf-strip
BREAD_SDK ?= bread-sdk
EXTRA_CFLAGS ?=
EXTRA_LDFLAGS ?=
ARMFLAGS = -mcpu=cortex-a5 -mfpu=vfpv3-d16 -mfloat-abi=hard -fno-tree-vectorize -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=32
CFLAGS = -std=gnu11 -O2 -Wall -Wextra -I$(BREAD_SDK)/runtime/source -Isrc $(ARMFLAGS) $(EXTRA_CFLAGS)
WRAP = -Wl,--wrap=__libc_start_main,--wrap=pthread_create,--wrap=pthread_join
LDFLAGS = -L$(BREAD_SDK)/dist -L$(BREAD_SDK)/dist/obj/imports -Wl,-rpath,/opt/lib/bread-app-runtime $(EXTRA_LDFLAGS) $(WRAP) -lbread-app -lasound -Wl,--no-as-needed -l:libdl.so.2 -Wl,--as-needed -lm

.PHONY: all release check-glibc ipk clean

all: bread-mp3

bread-mp3: src/main.c src/audio.c src/audio.h src/compat.c src/minimp3.h src/minimp3_ex.h
	$(CC) $(CFLAGS) src/main.c src/audio.c src/compat.c -o bread-mp3 $(LDFLAGS)

release: bread-mp3
	$(STRIP) --strip-unneeded bread-mp3
	$(MAKE) check-glibc

check-glibc: bread-mp3
	@if arm-linux-gnueabihf-readelf -V bread-mp3 | grep -E 'GLIBC_2\.3[0-9]'; then \
		echo 'ERROR: GLIBC_2.3x symbol found'; exit 1; \
	else \
		echo 'GLIBC check: CLEAN'; \
	fi

ipk: release package.py bread-mp3.registry
	python3 package.py --binary bread-mp3 --registry bread-mp3.registry

clean:
	rm -rf bread-mp3 dist
