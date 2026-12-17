TARGET = supercow-psp
OBJS   = main.o sc_level.o sc_tex.o sc_game.o sc_camera.o sc_character.o sc_sprite.o sc_audio.o sc_prof.o

BUILD_NUM ?= 1
START_STAGE ?= 1
START_LEVEL ?= level01.lev
# DEBUG=1: per-phase profiler on (sc_prof.c -> ms0:/supercow_prof.log on the
# device) + -g. Keep -O2: a -O0 build measures nothing representative;
# use -O0 only for single-stepping a PSPLink PRX (BUILD_PRX=1). The
# unstripped ELF always keeps debug_info for psp-addr2line on the PC.
DEBUG ?= 0
ifeq ($(DEBUG),1)
PROFILE ?= 1
else
PROFILE ?= 0
endif
CFLAGS   = -O2 -G0 -g -Wall -MMD -DBUILD_NUM=$(BUILD_NUM) -DSC_ENABLE_AUDIO=1 -DSC_PROFILE=$(PROFILE)
CFLAGS += -DSTART_STAGE='"$(START_STAGE)"' -DSTART_LEVEL='"$(START_LEVEL)"'
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS  = $(CFLAGS)

LIBS = -lpspgum_vfpu -lpspvfpu -lpspgu -lpspaudio -lvorbisfile -lvorbis -logg -lpsppower -lm

EXTRA_TARGETS   = EBOOT.PBP
PSP_EBOOT_TITLE = Supercow
# XMB artwork is optional in the public source tree (game art is not
# committed).  Drop local files into port/xmb/ or build without them.
PSP_EBOOT_ICON = $(if $(wildcard xmb/ICON0.PNG),xmb/ICON0.PNG,NULL)
PSP_EBOOT_ICON1 = $(if $(wildcard xmb/ICON1.PMF),xmb/ICON1.PMF,NULL)
PSP_EBOOT_SND0 = $(if $(wildcard xmb/SND0.AT3),xmb/SND0.AT3,NULL)
PSP_EBOOT_PIC0 = $(if $(wildcard xmb/PIC0.PNG),xmb/PIC0.PNG,NULL)
PSP_EBOOT_PIC1 = $(if $(wildcard xmb/PIC1.PNG),xmb/PIC1.PNG,NULL)
# PSP-1000: no 64 MB mode, 24 MB user partition.
PSP_LARGE_MEMORY = 0

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

# PSPLink/gdb build: unencrypted .prx + ELF with symbols (see DEBUG_PSP.md).
# Run `make clean` afterwards before returning to the EBOOT build.
.PHONY: prx
prx:
	$(MAKE) clean
	$(MAKE) BUILD_PRX=1 DEBUG=$(DEBUG) BUILD_NUM=$(BUILD_NUM)

-include $(OBJS:.o=.d)

# Refresh XMB metadata and artwork even on an incremental build.
$(PSP_EBOOT_SFO): Makefile
$(PSP_EBOOT): $(wildcard xmb/ICON0.PNG xmb/ICON1.PMF xmb/SND0.AT3 xmb/PIC0.PNG xmb/PIC1.PNG)
