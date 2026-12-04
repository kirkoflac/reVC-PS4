# Opt-in native Vulkan build, with a separate package and build directory.
VULKAN_PORT := $(CURDIR)/vulkan
VULKAN_LIBRW_SRC := $(abspath $(VULKAN_SDK)/librw)
VULKAN_RW := $(CURDIR)/build/$(VARIANT)/librw
MESA_BUILD := $(abspath $(VULKAN_SDK)/ps4/build/mesa)
PACBREW_LIB := $(abspath $(VULKAN_SDK)/opt/pacbrew/ps4/openorbis/usr/lib)

# The source list mirrors the pinned librw checkout. Prepare a patched copy below.
VULKAN_RW_SOURCES := $(wildcard $(VULKAN_LIBRW_SRC)/src/*.cpp) \
  $(wildcard $(VULKAN_LIBRW_SRC)/src/d3d/*.cpp) \
  $(wildcard $(VULKAN_LIBRW_SRC)/src/d3d11/*.cpp) \
  $(wildcard $(VULKAN_LIBRW_SRC)/src/gl/*.cpp) \
  $(wildcard $(VULKAN_LIBRW_SRC)/src/ps2/*.cpp) \
  $(wildcard $(VULKAN_LIBRW_SRC)/src/vulkan/*.cpp) \
  $(VULKAN_LIBRW_SRC)/src/lodepng/lodepng.cpp
LIBRW_SRCS := $(patsubst $(VULKAN_LIBRW_SRC)/%,$(VULKAN_RW)/%,$(VULKAN_RW_SOURCES))
# Glad is used by the platform UI and error reporting.
PS4_SRCS += $(wildcard $(VULKAN_PORT)/*.cpp)
COMMON_FLAGS += -DREVC_PS4_VULKAN
VULKAN_FLAGS := -DRW_VULKAN -DREVC_PS4_VULKAN -DVK_NO_PROTOTYPES \
  -I$(VULKAN_RW) -I$(VULKAN_PORT) -isystem $(VULKAN_SDK)/headers/include
GAME_FLAGS := $(VULKAN_FLAGS) $(filter-out -DRW_GL3,$(GAME_FLAGS))
LIBRW_FLAGS := $(VULKAN_FLAGS) $(filter-out -DRW_GL3,$(LIBRW_FLAGS))

RADV_DRIVER := $(MESA_BUILD)/src/amd/vulkan/libvulkan_radeon.a
RADV_ARCHIVES := src/amd/common/libamd_common.a \
  src/amd/compiler/libaco.a src/amd/addrlib/libaddrlib.a src/vulkan/util/libvulkan_util.a \
  src/compiler/spirv/libvtn.a src/compiler/nir/libnir.a src/compiler/libcompiler.a \
  src/util/libxmlconfig.a src/util/libmesa_util.a src/util/libmesa_util_simd.a \
  src/util/libmesa_util_clflush.a src/util/libmesa_util_clflushopt.a src/util/libparson.a \
  src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a
# Mesa's generated dispatch tables contain weak references. Extracting only
# objects with strong references leaves core Vulkan commands missing.
LIBS := --start-group --whole-archive $(RADV_DRIVER) --no-whole-archive \
  $(addprefix $(MESA_BUILD)/,$(RADV_ARCHIVES)) \
  $(PACBREW_LIB)/libz.a -lSceVideoOut -lclang_rt.builtins-x86_64 -lunwind $(VULKAN_SDK)/ps4/sysroot/lib/libc++.a $(VULKAN_SDK)/ps4/sysroot/lib/libc++abi.a $(filter-out -lc++ -lc++abi,$(LIBS)) --end-group

VULKAN_RW_STAMP := $(VULKAN_RW)/.prepared
$(VULKAN_RW_STAMP): $(VULKAN_PORT)/librw-ps4.patch
	@mkdir -p $(VULKAN_RW)
	@test "$$(git -C $(VULKAN_LIBRW_SRC) rev-parse HEAD)" = 7f481fd7c619856dee6baa48c1f6f2cc8cc2eb2e
	@git -C $(VULKAN_LIBRW_SRC) archive HEAD | tar -x -C $(VULKAN_RW)
	@patch -s -d $(VULKAN_RW) -p1 < $<
	@touch $@

$(LIBRW_SRCS): $(VULKAN_RW_STAMP)
