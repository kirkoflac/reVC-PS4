#---------------------------------------------------------------------------------
# reVC-PS4 -- reVC (GTA Vice City) for PS4 homebrew (OpenOrbis toolchain),
# rendered with librw's GL3 backend on PS4GL_GNM (a GLES2-style driver on GNM),
# installed as a game (CATEGORY gd).
#
#   make -C ps4            -> ps4/IV0000-REVC00001_00-REVCPS4000000000.pkg
#   make -C ps4 DEBUG=1    debug build (-O0 -g, asserts)
#   make -C ps4 GNM=0      the old build on Sony's Piglet, as an application
#                          (CATEGORY gde) -> ps4/IV0000-REVC00003_00-REVCPS4PIGLET000.pkg
#   make -C ps4 clean
#
# Needs: clang + ld.lld (LLVM), the OpenOrbis PS4 toolchain (OO_PS4_TOOLCHAIN),
# and the .NET runtime for PkgTool (any version >= 3.0, rolled forward).
#---------------------------------------------------------------------------------

ROOT      := $(abspath $(CURDIR)/..)
OO_PS4_TOOLCHAIN ?= $(abspath $(ROOT)/../toolchain/OpenOrbis/PS4Toolchain)
TC        := $(OO_PS4_TOOLCHAIN)
ifeq ($(wildcard $(TC)/link.x),)
  $(error OpenOrbis toolchain not found: set OO_PS4_TOOLCHAIN)
endif

VERSION   := 1.00
TITLE     ?= reVC
TITLE_ID  ?= REVC00001
CONTENT_ID?= IV0000-REVC00001_00-REVCPS4000000000
DEBUG     ?= 0

ifeq ($(DEBUG),1)
  VARIANT := debug
else
  VARIANT := release
endif
ifneq ($(VULKAN_SDK),)
  VARIANT := $(VARIANT)-vulkan
  TITLE := reVC Vulkan Test
  TITLE_ID := RVVK00002
  CONTENT_ID := IV0000-RVVK00002_00-REVCVULKANTEST00
endif
# GAME_CATEGORY=1: the same game installed as a game (CATEGORY gd) rather
# than an application (gde), under its own title ID so both can be installed.
# Tested on hardware (build d6897a86): as gd, eglGetDisplay returns
# EGL_NO_DISPLAY (0x3000), as with the early gd builds. Piglet only works in
# an application (gde): keep gde for the real PKG
SFO_CATEGORY := gde
ifeq ($(GAME_CATEGORY),1)
  VARIANT := $(VARIANT)-game
  SFO_CATEGORY := gd
  TITLE := reVC (game mode test)
  TITLE_ID := REVC00002
  CONTENT_ID := IV0000-REVC00002_00-REVCPS4GAMEMODE0
endif
# GNM=1: PS4GL_GNM (ps4/gnm: a GLES2-style driver on GNM, MIT) instead of
# Piglet, so the game runs as a game (CATEGORY gd: ~4.5 GB of memory; Piglet
# gives no EGL display there). Shaders are precompiled on the PC
# (ps4/gnm/revc, ps4/gnm/README.md) and built into the eboot. Signed and
# described as PS4GL_GNM's cube sample, which ran on hardware as a game:
# PAID 0x3800000000000011, ATTRIBUTE 0x800000, SYSTEM_VER 0 (the authinfo
# stays ours: the gd build d6897a86 started with it on hardware).
# The main build since it ran on hardware (REVC00004, build 0de2adfa): it is now
# reVC, REVC00001. The Vulkan test and GAME_CATEGORY=1 are Piglet-era builds.
ifneq ($(VULKAN_SDK)$(filter 1,$(GAME_CATEGORY)),)
  GNM ?= 0
else
  GNM ?= 1
endif
ifeq ($(GNM),1)
  ifneq ($(VULKAN_SDK),)
    $(error GNM=1 and VULKAN_SDK don't go together)
  endif
  VARIANT := $(VARIANT)-gnm
  SFO_CATEGORY := gd
  TITLE := reVC
  TITLE_ID := REVC00001
  CONTENT_ID := IV0000-REVC00001_00-REVCPS4000000000
  # GNM_AUTH=default: the eboot signed as PS4GL_GNM's cube sample is (create-fself's
  # default authinfo, only the PAID), installed beside REVC00001 as REVC00005
  ifeq ($(GNM_AUTH),default)
    VARIANT := $(VARIANT)-defauth
    TITLE := reVC (GNM, default auth)
    TITLE_ID := REVC00005
    CONTENT_ID := IV0000-REVC00005_00-REVCPS4GNMAUTH00
  endif
else ifeq ($(VULKAN_SDK)$(filter 1,$(GAME_CATEGORY)),)
  # GNM=0: the Piglet application, beside the main build
  TITLE := reVC (Piglet)
  TITLE_ID := REVC00003
  CONTENT_ID := IV0000-REVC00003_00-REVCPS4PIGLET000
endif
OBJDIR    := $(CURDIR)/build/$(VARIANT)/obj
STAGE     := $(CURDIR)/build/$(VARIANT)/pkg
ELF       := $(CURDIR)/build/$(VARIANT)/revc.elf
OUT_PKG   := $(CURDIR)/$(CONTENT_ID).pkg

CC        := clang
CXX       := clang++
LD        := ld.lld
STRIP     := llvm-strip
# PkgTool: the framework-dependent build of the toolchain (the self-contained
# Linux one needs OpenSSL 1.x), run on whatever .NET is installed.
PKGTOOL   := DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 DOTNET_ROLL_FORWARD=Major dotnet $(TC)/bin/windows/PkgTool.Core.dll
FSELF     := OO_PS4_TOOLCHAIN=$(TC) $(TC)/bin/linux/create-fself

#---------------------------------------------------------------------------------
# Sources
#---------------------------------------------------------------------------------
SRC := $(ROOT)/src
RW  := $(ROOT)/vendor/librw/src
OAL := $(ROOT)/vendor/openal-soft-src

LIBRW_SRCS := $(wildcard $(RW)/*.cpp) $(wildcard $(RW)/d3d/*.cpp) $(wildcard $(RW)/gl/*.cpp) \
  $(wildcard $(RW)/ps2/*.cpp) $(RW)/lodepng/lodepng.cpp
LIBRW_C_SRCS := $(RW)/gl/glad/glad.c

GAME_DIRS := animation audio audio/oal audio/eax buildings collision control core entities extras \
  fakerw math modelinfo objects peds renderer rw save skel text vehicles weapons
GAME_SRCS := $(foreach d,$(GAME_DIRS),$(wildcard $(SRC)/$(d)/*.cpp))
GAME_SRCS := $(filter-out \
  $(SRC)/core/CdStream.cpp $(SRC)/core/CdStream_posix.cpp \
  $(SRC)/audio/sampman_miles.cpp $(SRC)/audio/sampman_null.cpp \
  $(SRC)/extras/custompipes_d3d9.cpp, $(GAME_SRCS))
# ps4_gl.cpp (Piglet) or ps4_gnm.cpp (PS4GL_GNM): the same API
ifeq ($(GNM),1)
PS4_SRCS  := $(filter-out $(SRC)/skel/ps4/ps4_gl.cpp,$(wildcard $(SRC)/skel/ps4/*.cpp))
else
PS4_SRCS  := $(filter-out $(SRC)/skel/ps4/ps4_gnm.cpp,$(wildcard $(SRC)/skel/ps4/*.cpp))
endif
PS4_C_SRCS:= $(wildcard $(SRC)/skel/ps4/*.c)

GAME_INCS := $(foreach d,$(GAME_DIRS),-I$(SRC)/$(d)) -I$(SRC)/skel/ps4 -I$(SRC)/audio/eax -I$(SRC)/extras/shaders

include $(CURDIR)/openal.mk

#---------------------------------------------------------------------------------
# Flags
#---------------------------------------------------------------------------------
TARGET_FLAGS := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables \
  -isysroot $(TC) -isystem $(TC)/include
# PIGLET_CONFIG=1: call scePigletSetConfigurationVSH with sizes that fit
# beside the heap (src/skel/ps4/ps4_gl.cpp). ioQuake3-PS4's bigger sizes left
# eglGetDisplay without a display on hardware; Piglet's defaults (no call,
# sm64-port's way) run out of memory in the game. If Piglet fails with them,
# the next start goes without the call (a marker file).
PIGLET_CONFIG ?= 1
# AUDIO_SELFTEST=1: an OpenAL test at start-up, before the graphics (src/skel/ps4/ps4_audiotest.cpp)
AUDIO_SELFTEST ?= 0
COMMON_FLAGS := $(TARGET_FLAGS) $(EXTRA_DEFS) -DPS4_PIGLET_CONFIG=$(PIGLET_CONFIG) -DPS4_AUDIO_SELFTEST=$(AUDIO_SELFTEST) -MMD -MP -fno-strict-aliasing -fsigned-char -fno-common \
  -D__PS4__ -D__ORBIS__ -DLIBRW -DRW_GL3 -DLIBRW_PS4 -DAUDIO_OAL -DAL_LIBTYPE_STATIC \
  -DUSE_OUR_VERSIONING -Wno-everything
ifeq ($(DEBUG),1)
  COMMON_FLAGS += -O0 -g -DDEBUG -DPS4_DEBUG
else
  # frame pointers: the crash handler's call stack (src/skel/ps4/ps4_crash.cpp)
  COMMON_FLAGS += -O2 -DNDEBUG -fno-omit-frame-pointer
endif
CXX_STD      := -std=gnu++14 -isystem $(TC)/include/c++/v1 -fexceptions -fcxx-exceptions

LIBRW_FLAGS := $(COMMON_FLAGS) -I$(RW) -I$(ROOT)/vendor/librw
GAME_FLAGS  := $(COMMON_FLAGS) -I$(ROOT)/vendor/librw -I$(SRC) $(GAME_INCS) -I$(OAL)/include \
  -I$(ROOT)/vendor/minimp3

LIBS := -lc -lkernel -lc++ -lc++abi -lSceSysmodule -lSceSystemService -lSceUserService \
  -lScePad -lSceAudioOut -lScePigletv2VSH -lSceLibcInternal -lSceMsgDialog -lSceCommonDialog

# GNM=1: the driver (ps4/gnm/src/ps4gl.cpp, unchanged; its ps4gl_heap.c is
# NOT linked: it would be a second malloc beside ps4_mem.c's, which already
# puts the heap on direct memory), the precompiled shaders, no Piglet
GNM_DIR := $(ROOT)/ps4/gnm
ifeq ($(GNM),1)
  LIBRW_FLAGS += -DPS4_GNM -DLIBRW_PS4_GNM
  GAME_FLAGS += -DPS4_GNM -DLIBRW_PS4_GNM -I$(GNM_DIR)/include
  GNM_FLAGS := $(COMMON_FLAGS) -I$(GNM_DIR)/include -I$(GNM_DIR)/src
  LIBS := $(filter-out -lScePigletv2VSH,$(LIBS)) -lSceVideoOut -lSceGnmDriver
endif

ifneq ($(VULKAN_SDK),)
include $(CURDIR)/vulkan/renderer.mk
endif

#---------------------------------------------------------------------------------
# Objects
#---------------------------------------------------------------------------------
obj = $(OBJDIR)/$(subst $(ROOT)/,,$(basename $(1))).o
LIBRW_OBJS := $(foreach s,$(LIBRW_SRCS) $(LIBRW_C_SRCS),$(call obj,$(s)))
GAME_OBJS  := $(foreach s,$(GAME_SRCS) $(PS4_SRCS) $(PS4_C_SRCS),$(call obj,$(s))) $(OBJDIR)/GitSHA1.o
OAL_OBJS   := $(foreach s,$(OAL_SRCS) $(OAL_C_SRCS),$(call obj,$(s)))
ALL_OBJS   := $(GAME_OBJS) $(LIBRW_OBJS) $(OAL_OBJS)
ifeq ($(GNM),1)
GNM_SHADERS_CPP := $(OBJDIR)/gnm_shaders.cpp
GNM_OBJS := $(call obj,$(GNM_DIR)/src/ps4gl.cpp) $(OBJDIR)/gnm_shaders.o
ALL_OBJS += $(GNM_OBJS)
endif
ifneq ($(VULKAN_SDK),)
$(GAME_OBJS) $(LIBRW_OBJS): $(VULKAN_RW_STAMP)
endif

.DEFAULT_GOAL := all
.PHONY: all clean objs elf oal rw game
oal: $(OAL_OBJS)
rw: $(LIBRW_OBJS)
game: $(GAME_OBJS)
all: $(OUT_PKG)
elf: $(ELF)
objs: $(ALL_OBJS)

define cxx_rule
$(call obj,$(1)): $(1)
	@mkdir -p $$(dir $$@)
	@echo "  CXX $(subst $(ROOT)/,,$(1))"
	@$(CXX) $(CXX_STD) $(2) -c $(1) -o $$@
endef
define c_rule
$(call obj,$(1)): $(1)
	@mkdir -p $$(dir $$@)
	@echo "  CC  $(subst $(ROOT)/,,$(1))"
	@$(CC) -std=gnu11 $(2) -c $(1) -o $$@
endef

$(foreach s,$(LIBRW_SRCS),$(eval $(call cxx_rule,$(s),$(LIBRW_FLAGS))))
$(foreach s,$(LIBRW_C_SRCS),$(eval $(call c_rule,$(s),$(LIBRW_FLAGS))))
$(foreach s,$(GAME_SRCS) $(PS4_SRCS),$(eval $(call cxx_rule,$(s),$(GAME_FLAGS))))
$(foreach s,$(PS4_C_SRCS),$(eval $(call c_rule,$(s),$(GAME_FLAGS))))
$(foreach s,$(OAL_SRCS),$(eval $(call cxx_rule,$(s),$(OAL_FLAGS))))
$(foreach s,$(OAL_C_SRCS),$(eval $(call c_rule,$(s),$(OAL_FLAGS))))

ifeq ($(GNM),1)
$(eval $(call cxx_rule,$(GNM_DIR)/src/ps4gl.cpp,$(GNM_FLAGS)))
# reVC's shaders, precompiled (ps4/gnm/revc/sb) and embedded, keyed by the
# hash of their source (ps4/gnm/tools/revcshaders.py; no LLVM needed here)
GNM_SHADER_FILES := $(wildcard $(GNM_DIR)/revc/fallback/*) $(wildcard $(GNM_DIR)/revc/src/*) $(wildcard $(GNM_DIR)/revc/sb/*.sb)
.PHONY: check-gnm-shaders
check-gnm-shaders:
	@python3 $(GNM_DIR)/tools/revcshaders.py check
$(GNM_SHADERS_CPP): $(GNM_SHADER_FILES) $(GNM_DIR)/tools/shader_recipes.py $(GNM_DIR)/tools/revcshaders.py | check-gnm-shaders
	@mkdir -p $(dir $@)
	@echo "  GEN $(notdir $@) ($(words $(wildcard $(GNM_DIR)/revc/sb/*.sb)) shaders)"
	@python3 $(GNM_DIR)/tools/revcshaders.py embed $@
$(OBJDIR)/gnm_shaders.o: $(GNM_SHADERS_CPP)
	@$(CXX) $(CXX_STD) $(TARGET_FLAGS) -O1 -c $< -o $@
endif

GIT_SHA1 := $(shell git -C $(ROOT) rev-parse --short HEAD 2>/dev/null || echo unknown)
GIT_DIRTY := $(shell git -C $(ROOT) diff --quiet HEAD -- src ps4/Makefile 2>/dev/null || echo +)
# the build stamp (the log's first line); the GNM build names its renderer
ifeq ($(GNM),1)
BUILD_STAMP = $(GIT_SHA1)$(GIT_DIRTY) $(TITLE_ID) category=$(SFO_CATEGORY) GNM (PS4GL_GNM, no Piglet) $(VARIANT) paid $(PAID) $(SFO_CATEGORY) attr $(SFO_ATTRIBUTE) sysver $(SFO_SYSTEM_VER)
else
BUILD_STAMP = $(GIT_SHA1)$(GIT_DIRTY) $(TITLE_ID) paid $(PAID) $(SFO_CATEGORY) attr $(SFO_ATTRIBUTE) sysver $(SFO_SYSTEM_VER) pglconfig $(PIGLET_CONFIG)
endif
$(OBJDIR)/GitSHA1.o: FORCE
	@mkdir -p $(OBJDIR)
	@printf '#define GIT_SHA1 "%s"\nconst char* g_GIT_SHA1 = GIT_SHA1;\nextern "C" const char* g_PS4_BUILD = "%s %s";\n' '$(GIT_SHA1)' '$(BUILD_STAMP)' "$$(date -u '+%Y-%m-%d %H:%M:%S UTC')" > $(OBJDIR)/GitSHA1.cpp
	@$(CXX) $(CXX_STD) $(GAME_FLAGS) -c $(OBJDIR)/GitSHA1.cpp -o $@
FORCE:

# The --wrap list: the path functions go through the PS4 layer's emulated
# working directory (src/skel/ps4/ps4_fs.cpp). malloc & co. are replaced by
# the big flexible-memory mspace (ps4_mem.c) by symbol interposition.
WRAPS := fopen open stat lstat access opendir mkdir rmdir remove unlink rename chdir getcwd realpath
ifneq ($(VULKAN_SDK),)
WRAPS += pthread_once
endif
ifeq ($(GNM),1)
# every glShaderSource (glad's and the direct callers') -> the precompiled
# binary for that source (src/skel/ps4/ps4_gnm.cpp)
WRAPS += glShaderSource glTexImage2D glCompressedTexImage2D glTexSubImage2D glCompressedTexSubImage2D glDrawElements glDrawArrays
endif
$(ELF): $(ALL_OBJS)
	@echo "  LD  $(notdir $@)"
	@$(LD) -m elf_x86_64 -pie --script $(TC)/link.x --eh-frame-hdr \
	  $(addprefix --wrap=,$(WRAPS)) -o $@ $(TC)/lib/crt1.o $(ALL_OBJS) -L$(TC)/lib $(LIBS)

#---------------------------------------------------------------------------------
# Package
#---------------------------------------------------------------------------------
# Signing and param.sfo exactly as the toolchain's Piglet sample
# (samples/piglet; PacBrew's apps and Recomp-to-PS4-FPKG sign the same way):
# PAID 0x3800000000000035, CATEGORY gde, FORMAT obs, ATTRIBUTE 0, no
# ATTRIBUTE2, SYSTEM_VER 1020. With gd, then with ATTRIBUTE 0x42 /
# ATTRIBUTE2 0x2 / SYSTEM_VER 0, Piglet's eglGetDisplay gave no display and
# the message dialog crashed on hardware.
ifeq ($(GNM),1)
PAID ?= 0x3800000000000011
SFO_ATTRIBUTE  := 8388608
SFO_SYSTEM_VER := 0
else
PAID ?= 0x3800000000000035
SFO_ATTRIBUTE  := 0
SFO_SYSTEM_VER := 1020
endif
AUTHINFO := 000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
PKG_ASSETS := $(shell cd $(CURDIR)/pkg && find . -type f | sed 's|^\./||' | sort)
GAMEFILES  := $(shell cd $(ROOT)/gamefiles && find . -type f ! -name 'gamecontrollerdb.txt' | sed 's|^\./||' | sort)

$(STAGE)/eboot.bin: $(ELF)
	@mkdir -p $(STAGE)
ifeq ($(DEBUG),1)
	@cp $(ELF) $(ELF).s
else
	@$(STRIP) --strip-debug $(ELF) -o $(ELF).s
endif
	@$(FSELF) -in=$(ELF).s -out=$(ELF).oelf --eboot "$@" --paid $(PAID) $(if $(filter default,$(GNM_AUTH)),,--authinfo $(AUTHINFO))

$(STAGE)/sce_sys/param.sfo: Makefile
	@mkdir -p $(dir $@) && rm -f $@
	@$(PKGTOOL) sfo_new $@ >/dev/null
	@$(PKGTOOL) sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1 >/dev/null
	@$(PKGTOOL) sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value $(SFO_ATTRIBUTE) >/dev/null
	@$(PKGTOOL) sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value '$(SFO_CATEGORY)' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0 >/dev/null
	@$(PKGTOOL) sfo_setentry $@ FORMAT --type Utf8 --maxsize 4 --value 'obs' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ PARENTAL_LEVEL --type Integer --maxsize 4 --value 1 >/dev/null
	@$(PKGTOOL) sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value $(SFO_SYSTEM_VER) >/dev/null
	@$(PKGTOOL) sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)' >/dev/null
	@$(PKGTOOL) sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)' >/dev/null
	@for i in 1 2 3 4 5 6 7; do $(PKGTOOL) sfo_setentry $@ SERVICE_ID_ADDCONT_ADD_$$i --type Utf8 --maxsize 20 --value '' >/dev/null; done

STAGED := eboot.bin sce_sys/param.sfo $(PKG_ASSETS) $(addprefix gamefiles/,$(GAMEFILES))

$(STAGE)/pkg.gp4: $(STAGE)/eboot.bin $(STAGE)/sce_sys/param.sfo $(addprefix $(CURDIR)/pkg/,$(PKG_ASSETS)) $(addprefix $(ROOT)/gamefiles/,$(GAMEFILES)) $(CURDIR)/mkgp4.py
	@cd $(CURDIR)/pkg && for f in $(PKG_ASSETS); do mkdir -p $(STAGE)/$$(dirname $$f); cp $$f $(STAGE)/$$f; done
	@cd $(ROOT)/gamefiles && for f in $(GAMEFILES); do mkdir -p $(STAGE)/gamefiles/$$(dirname $$f); cp $$f $(STAGE)/gamefiles/$$f; done
	@python3 $(CURDIR)/mkgp4.py $(CONTENT_ID) $(STAGE) $@ $(STAGED)

$(OUT_PKG): $(STAGE)/pkg.gp4
	@echo "  PKG $(notdir $@)"
	@cd $(STAGE) && $(PKGTOOL) pkg_build pkg.gp4 $(CURDIR) >/dev/null
	@$(PKGTOOL) pkg_validate $@ | tail -1

clean:
	rm -rf $(CURDIR)/build $(OUT_PKG)

-include $(ALL_OBJS:.o=.d)
