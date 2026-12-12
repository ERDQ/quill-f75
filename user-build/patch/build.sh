#!/bin/sh
set -e
cd "$(dirname "$0")"
arm-none-eabi-gcc -mcpu=cortex-m0 -mthumb -Os -ffreestanding -nostdlib -fno-pic -Wall -Wextra \
  -ffunction-sections -Wl,--gc-sections -Wl,-Ttext=0x2e000 -Wl,-e,fx_wave -Wl,--no-undefined -o fx.elf fx.c -lgcc
arm-none-eabi-objcopy -O binary fx.elf fx.bin
arm-none-eabi-nm fx.elf | grep -i " t "
arm-none-eabi-size fx.elf
