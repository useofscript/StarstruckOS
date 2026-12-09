BUILD := build
NASM := nasm
CC := gcc
LD := ld
OBJCOPY := objcopy
QEMU := qemu-system-i386

CFLAGS := -m32 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding \
          -fno-pie -fno-pic -fno-stack-protector -fno-builtin \
          -fno-asynchronous-unwind-tables -fno-unwind-tables -nostdinc

.PHONY: all run test test-boot-abi test-boot-state test-crash-record test-recovery-validate audio-assets test-audio install-audio clean

all: $(BUILD)/starstruckos.img

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/stage1.bin: boot/stage1.asm | $(BUILD)
	$(NASM) -f bin $< -o $@
	test "$$(wc -c < $@)" -eq 512

$(BUILD)/stage2.bin: boot/stage2.asm | $(BUILD)
	$(NASM) -f bin $< -o $@
	test "$$(wc -c < $@)" -le 8192
	truncate -s 8192 $@

$(BUILD)/entry.o: kernel/entry.asm | $(BUILD)
	$(NASM) -f elf32 $< -o $@

$(BUILD)/kernel.o: kernel/kernel.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(BUILD)/entry.o $(BUILD)/kernel.o kernel/linker.ld
	$(LD) -m elf_i386 -T kernel/linker.ld -nostdlib -o $@ $(BUILD)/entry.o $(BUILD)/kernel.o

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@
	test "$$(wc -c < $@)" -le 32768
	truncate -s 32768 $@

$(BUILD)/starstruckos.img: $(BUILD)/stage1.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin
	dd if=/dev/zero of=$@ bs=512 count=81 status=none
	dd if=$(BUILD)/stage1.bin of=$@ conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=1 conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=17 conv=notrunc status=none

run: $(BUILD)/starstruckos.img
	$(QEMU) -drive format=raw,file=$(BUILD)/starstruckos.img

test: test-boot-abi test-boot-state test-crash-record test-recovery-validate $(BUILD)/starstruckos.img
	@set +e; timeout 5s $(QEMU) -drive format=raw,file=$(BUILD)/starstruckos.img -display none -serial stdio -monitor none -no-reboot -no-shutdown > $(BUILD)/serial.log 2>&1; result=$$?; set -e; \
	if [ "$$result" -ne 124 ]; then cat $(BUILD)/serial.log; echo "QEMU exited unexpectedly: $$result"; exit 1; fi
	@grep -q "STARSTRUCKOS: kernel online" $(BUILD)/serial.log
	@grep -q "STARSTRUCKOS: VGA console initialized" $(BUILD)/serial.log
	@echo "QEMU boot smoke test passed."

test-boot-abi:
	$(CC) -std=c11 -Wall -Wextra -Werror -ffreestanding -fsyntax-only -Iboot/include boot/tests/boot_info_abi_test.c

test-boot-state: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/state \
		boot/state/boot_state.c boot/tests/boot_state_test.c \
		-o $(BUILD)/boot_state_test
	$(BUILD)/boot_state_test

test-crash-record: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/state \
		boot/state/boot_state.c boot/state/crash_record.c \
		boot/tests/crash_record_test.c -o $(BUILD)/crash_record_test
	$(BUILD)/crash_record_test

test-recovery-validate: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/state \
		boot/state/recovery_validate.c boot/tests/recovery_validate_test.c \
		-o $(BUILD)/recovery_validate_test
	$(BUILD)/recovery_validate_test

audio-assets:
	./scripts/build-audio.sh

test-audio: audio-assets
	./scripts/test-audio.sh

install-audio: audio-assets
	./scripts/install-audio.sh

clean:
	rm -rf $(BUILD)
