#---------------------------------------------------------------------------------
# hosttest -- the PS4 build's code, built for Linux to test it with real game
# files: the game and librw with the PS4 defines (__PS4__, LIBRW_PS4: the
# GLES 2.0 paths, the screen FBO, the set-up screen ...), the PS4 layer
# (src/skel/ps4, the same --wrap'ed path functions), against the toolchain's
# orbis/ headers. Only the bottom is the host's: Sony's functions are stubs
# (host_stubs.cpp), Piglet is Mesa's GLES 2.0 (host_gl.cpp), the heap is
# glibc's, sound goes through the system's OpenAL Soft.
#
#   make -C ps4/hosttest -j$(nproc)   -> ps4/hosttest/build/revc-host
#   ps4/hosttest/run.sh ...           (see there)
#---------------------------------------------------------------------------------

ROOT   := $(abspath $(CURDIR)/../..)
SRC    := $(ROOT)/src
RW     := $(ROOT)/vendor/librw/src
OBJDIR := $(CURDIR)/build/obj
BIN    := $(CURDIR)/build/revc-host
HOSTDATA ?= $(CURDIR)/build/data

CC  := clang
CXX := clang++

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
# the PS4 layer without the Piglet driver, the heap and the libc gaps
PS4_SRCS  := $(filter-out $(SRC)/skel/ps4/ps4_gl.cpp $(SRC)/skel/ps4/ps4_gnm.cpp,$(wildcard $(SRC)/skel/ps4/*.cpp))
HOST_SRCS := $(CURDIR)/host_stubs.cpp $(CURDIR)/host_gl.cpp $(CURDIR)/host_save.cpp
PS4_C_SRCS := $(SRC)/skel/ps4/ps4_plmpeg.c
GAME_INCS := $(foreach d,$(GAME_DIRS),-I$(SRC)/$(d)) -I$(SRC)/skel/ps4 -I$(SRC)/audio/eax -I$(SRC)/extras/shaders

COMMON := -MMD -MP -O1 -g -fno-strict-aliasing -fsigned-char -fno-common -fsanitize=address -fno-omit-frame-pointer \
  -D__PS4__ -D__ORBIS__ -DLIBRW -DRW_GL3 -DLIBRW_PS4 -DAUDIO_OAL -DUSE_OUR_VERSIONING \
  -DPS4_DATA_DIR='"$(HOSTDATA)/reVC"' -DPS4_BUNDLE_DIR='"$(HOSTDATA)/app0/gamefiles"' \
  -I$(CURDIR)/include -Wno-everything
CXXSTD := -std=gnu++14
LIBRW_FLAGS := $(COMMON) -I$(RW) -I$(ROOT)/vendor/librw
GAME_FLAGS  := $(COMMON) -I$(ROOT)/vendor/librw -I$(SRC) $(GAME_INCS) -I$(ROOT)/vendor/minimp3

WRAPS := fopen open stat lstat access opendir mkdir rmdir remove unlink rename chdir getcwd realpath
LDFLAGS := -fsanitize=address $(foreach w,$(WRAPS),-Wl,--wrap=$(w))
GL_LDFLAGS := -Wl,--wrap=glShaderSource	# host_gl.cpp: REVC_SHADERDUMP's <hash>.vert/.frag
LIBS := -lSDL2 -lGLESv2 -lopenal -lpthread -lm

ifneq ($(VULKAN_LIBRW),)
OBJDIR := $(CURDIR)/build/vulkan-obj
BIN := $(CURDIR)/build/revc-host-vulkan
LIBRW_SRCS :=
LIBRW_C_SRCS :=
HOST_SRCS := $(CURDIR)/host_stubs.cpp $(CURDIR)/host_vulkan.cpp $(CURDIR)/host_save.cpp
COMMON := $(filter-out -DRW_GL3,$(COMMON)) -DRW_VULKAN -DLIBRW_SDL3 -DREVC_HOST_VULKAN
GAME_FLAGS := $(filter-out -DRW_GL3,$(GAME_FLAGS)) -DRW_VULKAN -DLIBRW_SDL3 -DREVC_HOST_VULKAN
GAME_FLAGS := -I$(VULKAN_LIBRW) -isystem $(VULKAN_HEADERS) $(GAME_FLAGS)
LIBS := $(VULKAN_LIBRW_ARCHIVE) -lSDL3 -lvulkan -lGLESv2 -lopenal -lpthread -lm
endif

# HOST_GNM=1: the GNM build's graphics (make -C ps4 GNM=1): the real driver
# ps4/gnm/src/ps4gl.cpp with its address checks (PS4GL_HOSTCHECK), the real
# ps4_gnm.cpp and its precompiled shaders, over host_gnm.cpp's stand-ins for
# VideoOut/GNM (a "GPU" thread that checks and fences, draws nothing)
#   -> build/revc-host-gnm (run.sh: HOST_GNM=1)
ifeq ($(HOST_GNM),1)
GNM_DIR := $(ROOT)/ps4/gnm
OBJDIR := $(CURDIR)/build/gnm-obj
BIN := $(CURDIR)/build/revc-host-gnm
PS4_SRCS := $(filter-out $(SRC)/skel/ps4/ps4_gl.cpp,$(wildcard $(SRC)/skel/ps4/*.cpp))
HOST_SRCS := $(CURDIR)/host_stubs.cpp $(CURDIR)/host_gnm.cpp $(CURDIR)/host_save.cpp
LIBRW_FLAGS += -DPS4_GNM -DLIBRW_PS4_GNM
GAME_FLAGS += -DPS4_GNM -DLIBRW_PS4_GNM -I$(GNM_DIR)/include
LIBS := -lSDL2 -lopenal -lpthread -lm
GNM_SHADERS_CPP := $(OBJDIR)/gnm_shaders.cpp
# the same GL entry points ps4/Makefile wraps for GNM=1 (ps4_gnm.cpp counts them)
GL_LDFLAGS += $(foreach w,glTexImage2D glCompressedTexImage2D glTexSubImage2D glCompressedTexSubImage2D glDrawElements glDrawArrays,-Wl,--wrap=$(w))
endif

obj = $(OBJDIR)/$(subst $(ROOT)/,,$(basename $(1))).o
OBJS := $(foreach s,$(LIBRW_SRCS) $(LIBRW_C_SRCS) $(GAME_SRCS) $(PS4_SRCS) $(PS4_C_SRCS) $(HOST_SRCS),$(call obj,$(s))) $(OBJDIR)/GitSHA1.o
ifeq ($(HOST_GNM),1)
OBJS += $(call obj,$(GNM_DIR)/src/ps4gl.cpp) $(OBJDIR)/gnm_shaders.o
endif

.PHONY: all clean
all: $(BIN)

define cxx_rule
$(call obj,$(1)): $(1)
	@mkdir -p $$(dir $$@)
	@$(CXX) $(CXXSTD) $(2) -c $$< -o $$@
endef
define c_rule
$(call obj,$(1)): $(1)
	@mkdir -p $$(dir $$@)
	@$(CC) -std=gnu11 $(2) -c $$< -o $$@
endef
$(foreach s,$(LIBRW_SRCS),$(eval $(call cxx_rule,$(s),$(LIBRW_FLAGS))))
$(foreach s,$(LIBRW_C_SRCS),$(eval $(call c_rule,$(s),$(LIBRW_FLAGS))))
$(foreach s,$(PS4_C_SRCS),$(eval $(call c_rule,$(s),$(GAME_FLAGS))))
$(foreach s,$(GAME_SRCS) $(PS4_SRCS) $(HOST_SRCS),$(eval $(call cxx_rule,$(s),$(GAME_FLAGS))))
ifeq ($(HOST_GNM),1)
$(eval $(call cxx_rule,$(GNM_DIR)/src/ps4gl.cpp,$(GAME_FLAGS) -I$(GNM_DIR)/src -DPS4GL_HOSTCHECK))
$(GNM_SHADERS_CPP): $(wildcard $(GNM_DIR)/revc/src/*) $(wildcard $(GNM_DIR)/revc/sb/*.sb) $(GNM_DIR)/tools/revcshaders.py
	@mkdir -p $(dir $@)
	@python3 $(GNM_DIR)/tools/revcshaders.py embed $@
$(OBJDIR)/gnm_shaders.o: $(GNM_SHADERS_CPP)
	@$(CXX) $(CXXSTD) -O1 -c $< -o $@
endif

$(OBJDIR)/GitSHA1.o:
	@mkdir -p $(OBJDIR)
	@printf 'const char* g_GIT_SHA1 = "hosttest";\nextern "C" const char* g_PS4_BUILD = "hosttest";\n' > $(OBJDIR)/GitSHA1.cpp
	@$(CXX) -c $(OBJDIR)/GitSHA1.cpp -o $@

$(BIN): $(OBJS)
	@echo "  LD  $@"
	@$(CXX) $(LDFLAGS) $(if $(VULKAN_LIBRW),,$(GL_LDFLAGS)) $^ $(LIBS) -o $@

clean:
	rm -rf $(CURDIR)/build/obj $(BIN)

-include $(OBJS:.o=.d)
