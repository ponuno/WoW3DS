#---------------------------------------------------------------------------------
# w3dproto вЂ” devkitARM / libctru / citro3d (based on the devkitPro 3DS template)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

# 7.24: OpenDSP (BSD-2-Clause) replaces the proprietary DSP firmware: no dspfirm.cdc dump on the SD card. The library
# is fetched and built on the first `make` (see the opendsp target below) and linked before libctru.
DEVKITARM := $(patsubst %/,%,$(DEVKITARM))
ifeq ($(strip $(DEVKITPRO)),)
export DEVKITPRO := $(patsubst %/devkitARM,%,$(DEVKITARM))
endif
OPENDSP_REL := extern/OpenDSP/library
OPENDSP_ROOT := $(CURDIR)/extern/OpenDSP
OPENDSP_ABS := $(CURDIR)/$(OPENDSP_REL)
OPENDSP_LIB := $(OPENDSP_ABS)/lib/libopendsp.a
OPENDSP_TAG ?= v1.3.1

TARGET		:=	w3dproto
BUILD		:=	build
FOREVER_DIR	:=	../net/forever
MBEDTLS_DIR	:=	$(FOREVER_DIR)/extern/mbedtls/library
MINIZ_DIR	:=	$(FOREVER_DIR)/extern/miniz
SOURCES		:=	source ../net ../net/offline ../net/offline/slm ../net/offline/events ../net/offline/movement ../net/offline/personality ../net/offline/emotions ../net/offline/memory ../net/offline/dialogue $(FOREVER_DIR) $(MBEDTLS_DIR) $(MINIZ_DIR)
DATA		:=	data
INCLUDES	:=	include ../common ../net $(FOREVER_DIR) $(FOREVER_DIR)/extern/mbedtls/include $(MINIZ_DIR) $(OPENDSP_REL)/include
GRAPHICS	:=
ROMFS		:=	romfs

APP_TITLE	:=	w3dproto
APP_DESCRIPTION	:=	WoW 1.12 -> 3DS render prototype
APP_AUTHOR	:=	wow3ds

#---------------------------------------------------------------------------------
ARCH	:=	-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

# Stage 6.10: -O3 and fast float maths (no errno from sqrtf, reassociation, reciprocals), but NaN / infinity stay
# real: the "!(x > a && x < b)" checks that catch bad numbers in game data must keep working.
OPT	:=	-O3 -ffast-math -fno-finite-math-only

CFLAGS	:=	-g -Wall $(OPT) -mword-relocations \
			-ffunction-sections \
			$(ARCH)

CFLAGS	+=	$(INCLUDE) -D__3DS__ -DMBEDTLS_CONFIG_FILE='"mbedtls_config_3ds.h"'

CXXFLAGS	:= $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++20 -Wno-psabi   # psabi: GCC 7.1 ABI notes, harmless

ASFLAGS	:=	-g $(ARCH)
# stage 6.6: libctru's linear allocator has no lock and the sound thread uses it too: every call goes through
# source/linear_lock.cpp (one recursive lock)
LINEAR_WRAP := -Wl,--wrap=linearAlloc,--wrap=linearMemAlign,--wrap=linearRealloc,--wrap=linearGetSize,--wrap=linearFree,--wrap=linearSpaceFree
LDFLAGS	=	-specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) $(LINEAR_WRAP)

LIBS	:= -lopendsp -lcitro3d -lctru -lm

LIBDIRS	:= $(OPENDSP_ABS) $(CTRULIB)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(filter-out net_sockets.c miniz_zip.c,$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c))))
CPPFILES	:=	$(filter-out w3dfprobe.cpp w3dfdata.cpp fdata.cpp,$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp))))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
PICAFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.v.pica)))
SHLISTFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.shlist)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

export LD	:=	$(CXX)

export OFILES_SOURCES	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES)) \
			$(PICAFILES:.v.pica=.shbin.o) $(SHLISTFILES:.shlist=.shbin.o)
export OFILES	:=	$(OFILES_BIN) $(OFILES_SOURCES)
export HFILES	:=	$(PICAFILES:.v.pica=_shbin.h) $(SHLISTFILES:.shlist=_shbin.h) \
			$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export _3DSXDEPS	:=	$(if $(NO_SMDH),,$(OUTPUT).smdh)

ifeq ($(strip $(ICON)),)
	icons := $(wildcard *.png)
	ifneq (,$(findstring $(TARGET).png,$(icons)))
		export APP_ICON := $(TOPDIR)/$(TARGET).png
	else
		ifneq (,$(findstring icon.png,$(icons)))
			export APP_ICON := $(TOPDIR)/icon.png
		endif
	endif
else
	export APP_ICON := $(TOPDIR)/$(ICON)
endif

ifeq ($(strip $(NO_SMDH)),)
	export _3DSXFLAGS += --smdh=$(CURDIR)/$(TARGET).smdh
endif

ifneq ($(ROMFS),)
	export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif

.PHONY: all clean synth cia opendsp

# Stage 6.32: the CIA (cia/w3dproto.rsf: 178 MB on the New 3DS, 804 MHz + L2). Needs makerom and bannertool in the PATH
# (or MAKEROM= / BANNERTOOL=). The same .elf as the .3dsx; the romfs folder goes into the CIA itself.
MAKEROM		?=	makerom
BANNERTOOL	?=	bannertool
CIA_VERSION	?=	0 8 0
# 6.32b: the memory mode. 178MB (New 3DS "Dev1" mode, APPMEMTYPE 7) is the point of the CIA; 124MB (the normal New 3DS mode,
# what the .3dsx gets) is a test build with its own title id, installed next to it - if only the 178MB one stays black, the
# mode is the problem, not the CIA.
CIA_MEMORY	?=	178MB
ifeq ($(CIA_MEMORY),124MB)
CIA_ID		:=	0xF7D3B
CIA_NAME	:=	$(TARGET)-124
CIA_LABEL	:=	$(APP_TITLE) (124 MB)
else
CIA_ID		:=	0xF7D42
CIA_NAME	:=	$(TARGET)
CIA_LABEL	:=	$(APP_TITLE)
endif

cia: all
	@$(BANNERTOOL) makebanner -i cia/banner.png -a cia/audio.wav -o $(BUILD)/banner.bnr
	@$(BANNERTOOL) makesmdh -s "$(CIA_LABEL)" -l "$(APP_DESCRIPTION)" -p "$(APP_AUTHOR)" -i cia/icon.png -f visible,nosavebackups -o $(BUILD)/icon.icn
	@$(MAKEROM) -f cia -o $(CIA_NAME).cia -elf $(TARGET).elf -rsf cia/w3dproto.rsf -icon $(BUILD)/icon.icn -banner $(BUILD)/banner.bnr \
		-DAPP_MEMORY=$(CIA_MEMORY) -DAPP_UNIQUE_ID=$(CIA_ID) \
		-exefslogo -target t -major $(word 1,$(CIA_VERSION)) -minor $(word 2,$(CIA_VERSION)) -micro $(word 3,$(CIA_VERSION))
	@echo built ... $(CIA_NAME).cia "($(CIA_MEMORY))"

# 7.24: fetch and build OpenDSP once (git and the usual DEVKITPRO environment are needed). The library and its embedded
# firmware are BSD-2-Clause; see OPENDSP_LICENSE.txt. It replaces the proprietary dspfirm.cdc dump.
opendsp:
	@if [ ! -f "$(OPENDSP_LIB)" ]; then \
		if [ ! -f "$(OPENDSP_ABS)/Makefile" ]; then \
			echo "fetching OpenDSP ..."; \
			git clone --depth 1 --branch $(OPENDSP_TAG) https://github.com/Cellenseres/OpenDSP.git "$(OPENDSP_ROOT)" || exit 1; \
		fi; \
		$(MAKE) --no-print-directory -C "$(OPENDSP_ABS)" || exit 1; \
	fi

all: $(BUILD) opendsp
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

$(BUILD):
	@mkdir -p $@

# Regenerates the bundled synthetic pack with the PC converter.
synth:
	@mkdir -p $(ROMFS)
	../converter/build/w3dconv --synthetic -o $(ROMFS)/synth.w3dp

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).3dsx $(OUTPUT).smdh $(TARGET).elf $(TARGET).cia $(TARGET)-124.cia

#---------------------------------------------------------------------------------
else

$(OUTPUT).3dsx	:	$(OUTPUT).elf $(_3DSXDEPS)

$(OFILES_SOURCES) : $(HFILES)

$(OUTPUT).elf	:	$(OFILES)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

.PRECIOUS	:	%.shbin
%.shbin.o %_shbin.h : %.shbin
	$(SILENTMSG) $(notdir $<)
	$(bin2o)

%.shbin: %.v.pica
	@echo $(notdir $<)
	@picasso -o $@ $<

-include $(DEPSDIR)/*.d

#---------------------------------------------------------------------------------
endif
