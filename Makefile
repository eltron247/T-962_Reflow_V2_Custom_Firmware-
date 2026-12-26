CROSS ?= $(HOME)/.local/opt/arm-gcc-13.2/usr/bin/arm-none-eabi-
HOSTCC ?= gcc
CPU = -mcpu=cortex-m3 -mthumb -mfloat-abi=soft
HAL = Drivers/STM32F1xx_HAL_Driver
NANO = $(abspath $(dir $(CROSS))/../include/newlib/nano)
CFLAGS_FW = $(CPU) -std=gnu11 -Os -ffunction-sections -fdata-sections -Wall \
	-DUSE_HAL_DRIVER -DSTM32F103xB -IInc -I$(HAL)/Inc/Legacy -I$(HAL)/Inc \
	-IDrivers/CMSIS/Device/ST/STM32F1xx/Include -IDrivers/CMSIS/Include \
	$(if $(wildcard $(NANO)),-isystem $(NANO)) --specs=nano.specs \
	-ffile-prefix-map=$(CURDIR)=.
SOURCES = $(sort $(wildcard Src/*.c)) $(sort $(wildcard $(HAL)/Src/*.c))
OBJECTS = $(addprefix build/,$(SOURCES:.c=.o)) build/Startup/startup_stm32f103rbtx.o
FREEZE_OBJECTS = $(patsubst build/%,build-freeze/%,$(OBJECTS))
HOST_SOURCES = $(filter-out $(addprefix Src/,main.c stm32f1xx_it.c stm32f1xx_hal_msp.c syscalls.c sysmem.c system_stm32f1xx.c),$(sort $(wildcard Src/*.c)))
TESTS = $(patsubst tests/%.c,build/host/%,$(sort $(wildcard tests/test_*.c)))
COMMIT_HEADER = build/generated/build_commit.h

.PHONY: all freeze-check test test-window screens clean FORCE
all: build/fw.elf build/fw.bin
	$(CROSS)size build/fw.elf
freeze-check: build-freeze/fw-FREEZE-CHECK.elf build-freeze/fw-FREEZE-CHECK.bin
	$(CROSS)size build-freeze/fw-FREEZE-CHECK.elf
build/fw.elf: $(OBJECTS) STM32F103RBTX_FLASH.ld
build-freeze/fw-FREEZE-CHECK.elf: $(FREEZE_OBJECTS) STM32F103RBTX_FLASH.ld
build/fw.elf build-freeze/fw-FREEZE-CHECK.elf:
	$(CROSS)gcc $(CPU) $(filter %.o,$^) -T STM32F103RBTX_FLASH.ld --specs=nosys.specs --specs=nano.specs -Wl,--gc-sections -static -Wl,--build-id=none -lc -lm -o $@
build/fw.bin: build/fw.elf
build-freeze/fw-FREEZE-CHECK.bin: build-freeze/fw-FREEZE-CHECK.elf
build/fw.bin build-freeze/fw-FREEZE-CHECK.bin:
	$(CROSS)objcopy -O binary $< $@
build/Src/commands.o build-freeze/Src/commands.o: private CFLAGS_FW += -include $(COMMIT_HEADER)
build/Src/commands.o build-freeze/Src/commands.o: $(COMMIT_HEADER)
$(COMMIT_HEADER): FORCE
	@mkdir -p $(@D)
	@set -e; \
	if commit=$$(git rev-parse --short HEAD 2>/dev/null) && \
	   status=$$(git --no-optional-locks status --porcelain --untracked-files=all 2>/dev/null); then \
		if test -n "$$status"; then commit="$$commit-dirty"; fi; \
	else commit=unknown; fi; \
	temp=$$(mktemp "$@.XXXXXX"); \
	printf '#define FW_COMMIT "%s"\n' "$$commit" > "$$temp"; \
	if cmp -s "$$temp" "$@"; then $(RM) "$$temp"; else mv "$$temp" "$@"; fi
build/%.o: %.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(CFLAGS_FW) -MMD -MP -c $< -o $@
build/%.o: %.s
	@mkdir -p $(@D)
	$(CROSS)gcc $(CPU) -c $< -o $@
build-freeze/%.o: %.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(CFLAGS_FW) -DFREEZE_CHECK -MMD -MP -c $< -o $@
build-freeze/%.o: %.s
	@mkdir -p $(@D)
	$(CROSS)gcc $(CPU) -c $< -o $@
HOST_LDFLAGS = -Wl,--wrap=heat_model_lost -Wl,--wrap=control_preheated
build/host/test_freeze_check: private HOST_TEST_FLAGS = -DFREEZE_CHECK
# Says which built-ins are untested, to see the mark drawn: none is now.
build/host/test_settings: private HOST_LDFLAGS += -Wl,--wrap=profiles_marked_untested
# Includes ui.c, to see which screen and cursor is up.
build/host/test_heat_starts: private HOST_SOURCES := $(filter-out Src/ui.c,$(HOST_SOURCES))
# Watches what each plan is asked for.
build/host/test_plan: private HOST_LDFLAGS += -Wl,--wrap=heat_model_plan
build/host/%: tests/%.c $(HOST_SOURCES) tests/host/hal_stub.c $(wildcard Inc/*.h Src/*.h tests/*.h tests/host/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall $(HOST_TEST_FLAGS) -Itests/host -IInc $< $(HOST_SOURCES) tests/host/hal_stub.c $(HOST_LDFLAGS) -lm -o $@
build/host/oven: tests/host/oven.c $(HOST_SOURCES) tests/host/hal_stub.c $(wildcard Inc/*.h Src/*.h tests/*.h tests/host/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Itests/host -IInc $(filter %.c,$^) $(HOST_LDFLAGS) -lm -o $@
# The image marker test reads both built images, so the tests need the Arm toolchain too.
# The test programs are independent of each other: at most four run at once and every one that fails is named.
# The slowest come first.
test: $(TESTS) build/host/oven build/host/hold_log build/fw.bin build-freeze/fw-FREEZE-CHECK.bin
	python3 tests/run_parallel.py \
		'python3 tests/test_fit_heat_model.py build/host/hold_log' \
		'python3 tests/test_t962_gui.py build/host/oven' \
		$(TESTS) \
		'python3 tests/check_lcd_font.py $(HOSTCC)' \
		'python3 tests/test_builtin_count.py $(HOSTCC)' \
		'python3 tests/test_image_marker.py STM32F103RBTX_FLASH.ld build/fw.bin build-freeze/fw-FREEZE-CHECK.bin' \
		'python3 tests/test_t962.py build/host/oven'
# Drives the window's real widgets on a virtual display. Needs tkinter, pyserial, xvfb-run and xdotool.
test-window: build/host/oven
	xvfb-run -a -s "-screen 0 1280x800x24" python3 tests/test_t962_window.py build/host/oven
# Pictures of the real LCD buffer, for judging the look. Not a test and not part of make test.
build/host/screens: tests/host/screens.c $(HOST_SOURCES) tests/host/hal_stub.c $(wildcard Inc/*.h Src/*.h tests/*.h tests/host/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Itests/host -IInc $(filter %.c,$^) $(HOST_LDFLAGS) -lm -o $@
screens: build/host/screens
	@test -n "$(SCREENS_DIR)" || { echo 'usage: make screens SCREENS_DIR=<dir>'; exit 2; }
	build/host/screens build/host/screens.raw
	python3 tests/host/screens.py build/host/screens.raw "$(SCREENS_DIR)"
clean:
	$(RM) -r build build-freeze
-include $(OBJECTS:.o=.d) $(FREEZE_OBJECTS:.o=.d)
