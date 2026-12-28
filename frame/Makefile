CC ?= gcc
HOST_ARCH := $(shell uname -m 2>/dev/null)
ifeq ($(HOST_ARCH),aarch64)
AARCH64_CC ?= $(CC)
else
AARCH64_CC ?= aarch64-linux-gnu-gcc
endif

COMMON_CFLAGS := -std=c11 -Os -flto -Wall -Wextra -Werror -fPIC -fvisibility=hidden \
	-ffunction-sections -fdata-sections
AARCH64_CPU_FLAG := $(shell $(AARCH64_CC) -mcpu=cortex-a720+nosve -x c -c /dev/null -o /dev/null 2>/dev/null && echo -mcpu=cortex-a720+nosve || echo -march=armv8.2-a)
CFLAGS ?= $(COMMON_CFLAGS) $(AARCH64_CPU_FLAG)
LDFLAGS ?= -shared -Wl,--version-script=src/layer.map -Wl,--as-needed -Wl,--gc-sections \
	-Wl,-O1 -Wl,-z,max-page-size=4096 -Wl,--strip-all -lpthread -lm

SRCS := src/layer.c src/spirv_patch.c
OUT := dist/libVkLayer_frame_passtrue.so

PYTHON ?= python3
SHADERS ?= /opt/steamvr/resources/shaders/vulkan

.PHONY: all test test-ci clean

all: $(OUT)

dist:
	mkdir -p dist

$(OUT): $(SRCS) src/spirv_patch.h src/layer.map ../version.h | dist
	$(AARCH64_CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

test test-ci:
	set -eu; tmp_dir="$$(mktemp -d)"; trap 'rm -rf "$$tmp_dir"' EXIT; \
	shaders="$(SHADERS)"; \
	if [ "$@" = test-ci ]; then \
		shaders="$$tmp_dir/fixtures"; \
		$(PYTHON) tests/fixtures.py "$$shaders"; \
	fi; \
	$(CC) -std=c11 -O1 -Wall -Wextra -Werror -o "$$tmp_dir/test_spirv_patch" tests/test_spirv_patch.c src/spirv_patch.c -lm; \
	"$$tmp_dir/test_spirv_patch" "$$shaders" "$$tmp_dir"; \
	for f in "$$tmp_dir"/*.spv; do spirv-val "$$f"; done; \
	if [ "$@" = test-ci ]; then $(PYTHON) -B tests/test_pixels.py "$$tmp_dir"; fi

clean:
	rm -rf dist
