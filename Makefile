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

.PHONY: all freeze-check test clean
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
build/host/test_freeze_check: private HOST_TEST_FLAGS = -DFREEZE_CHECK
build/host/%: tests/%.c $(HOST_SOURCES) tests/host/hal_stub.c $(wildcard Inc/*.h Src/*.h tests/*.h tests/host/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall $(HOST_TEST_FLAGS) -Itests/host -IInc $< $(HOST_SOURCES) tests/host/hal_stub.c -lm -o $@
test: $(TESTS)
	@status=0; for test in $(TESTS); do $$test || status=1; done; exit $$status
	python3 tests/check_lcd_font.py $(HOSTCC)
clean:
	$(RM) -r build build-freeze
-include $(OBJECTS:.o=.d) $(FREEZE_OBJECTS:.o=.d)
