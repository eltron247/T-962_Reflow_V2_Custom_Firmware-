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
HOST_SOURCES = $(filter-out $(addprefix Src/,main.c stm32f1xx_it.c stm32f1xx_hal_msp.c syscalls.c sysmem.c system_stm32f1xx.c),$(sort $(wildcard Src/*.c)))
TESTS = $(patsubst tests/%.c,build/host/%,$(sort $(wildcard tests/test_*.c)))

.PHONY: all test clean
all: build/fw.elf build/fw.bin
	$(CROSS)size build/fw.elf
build/fw.elf: $(OBJECTS) STM32F103RBTX_FLASH.ld
	$(CROSS)gcc $(CPU) $(OBJECTS) -T STM32F103RBTX_FLASH.ld --specs=nosys.specs --specs=nano.specs -Wl,--gc-sections -static -Wl,--build-id=none -lc -lm -o $@
build/fw.bin: build/fw.elf
	$(CROSS)objcopy -O binary $< $@
build/%.o: %.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(CFLAGS_FW) -MMD -MP -c $< -o $@
build/%.o: %.s
	@mkdir -p $(@D)
	$(CROSS)gcc $(CPU) -c $< -o $@
build/host/%: tests/%.c $(HOST_SOURCES) tests/host/hal_stub.c $(wildcard Inc/*.h Src/*.h tests/*.h tests/host/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Itests/host -IInc $< $(HOST_SOURCES) tests/host/hal_stub.c -lm -o $@
test: $(TESTS)
	@status=0; for test in $(TESTS); do $$test || status=1; done; exit $$status
clean:
	$(RM) -r build
-include $(OBJECTS:.o=.d)
