BUILD := build
NASM := nasm
CC := gcc
LD := ld
OBJCOPY := objcopy
QEMU := qemu-system-i386

CFLAGS := -m32 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding \
          -fno-pie -fno-pic -fno-stack-protector -fno-builtin \
          -fno-asynchronous-unwind-tables -fno-unwind-tables -nostdinc

KERNEL64_CFLAGS := -m64 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding \
                   -fno-pie -fno-pic -fno-stack-protector -fno-stack-check \
                   -fno-asynchronous-unwind-tables -fno-unwind-tables \
                   -mno-red-zone -mno-sse -mno-mmx -mno-80387 \
                   -ffunction-sections -fdata-sections

UEFI_CFLAGS := -std=gnu11 -O2 -Wall -Wextra -Werror -ffreestanding \
               -fpic -fshort-wchar -mno-red-zone -maccumulate-outgoing-args \
               -fno-stack-protector -fno-stack-check -DEFI_FUNCTION_WRAPPER \
               -I/usr/include/efi -I/usr/include/efi/x86_64 \
               -I/usr/include/efi/protocol
# Host tests that link the Rust archive without stubbing every C symbol the
# rest of the archive calls: drop unused sections so only reachable code links.
RUST_HOST_GC_LDFLAGS := -Wl,--gc-sections

UEFI_LDS := /usr/lib/elf_x86_64_efi.lds
UEFI_CRT := /usr/lib/crt0-efi-x86_64.o

.PHONY: all run test test-pci test-boot-abi test-boot-state test-crash-record test-recovery-validate test-boot-manifest \
        uefi-app test-uefi test-perf-budget test-uefi-config test-uefi-elf64 test-uefi-memory-map test-uefi-frame-metadata test-uefi-boot-info test-uefi-framebuffer test-uefi-stack test-uefi-paging test-uefi-handoff-map test-uefi-pe-sections test-uefi-transition test-x64-tss test-x64-pmm test-x64-vmm test-x64-address-space test-x64-vrange test-x64-heap test-x64-heap-memory test-x64-interrupts test-x64-syscall-gate test-x64-syscall-entry test-x64-syscall-dispatch test-x64-syscall-args test-x64-handle-table test-x64-program-spawn test-x64-spawn-real-memory test-x64-channel test-x64-exception-policy test-x64-user-fault test-x64-user-iret-frame test-x64-user-range test-x64-user-process test-x64-user-process-private test-x64-user-process-launch test-x64-user-process-elf-launch test-x64-user-stack test-x64-user-elf test-x64-xstate test-x64-boot-metadata test-x64-keyboard test-x64-display test-x64-ps2 test-x64-terminal test-x64-event-loop test-x64-shell test-x64-renderer2d test-x64-compositor test-x64-mouse test-x64-ps2-mouse test-x64-pointer test-x64-desktop-layout test-x64-desktop-manager test-x64-explorer-paging test-x64-rtc test-x64-task-manager test-x64-task-context test-x64-task-runtime test-x64-scheduler test-x64-kernel-stack test-x64-kernel-stack-backing test-x64-vfs test-x64-terminal-output test-x64-audio-engine audio-assets test-audio install-audio clean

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

test: test-pci test-boot-abi test-boot-state test-crash-record test-recovery-validate test-boot-manifest test-uefi-config test-uefi-elf64 test-uefi-memory-map test-uefi-frame-metadata test-uefi-boot-info test-uefi-framebuffer test-uefi-stack test-uefi-paging test-uefi-handoff-map test-uefi-pe-sections test-uefi-transition test-x64-tss test-x64-interrupts test-x64-syscall-gate test-x64-syscall-entry test-x64-syscall-dispatch test-x64-syscall-args test-x64-handle-table test-x64-program-spawn test-x64-spawn-real-memory test-x64-channel test-x64-interrupt-frame test-x64-exception-policy test-x64-user-fault test-x64-user-iret-frame test-x64-user-range test-x64-user-process test-x64-user-process-private test-x64-user-process-launch test-x64-user-process-elf-launch test-x64-user-stack test-x64-user-elf test-x64-xstate test-x64-boot-metadata test-x64-pmm test-x64-vmm test-x64-address-space test-x64-vrange test-x64-heap test-x64-heap-memory test-x64-terminal test-x64-event-loop test-x64-shell test-x64-renderer2d test-x64-display test-x64-compositor test-x64-mouse test-x64-ps2-mouse test-x64-pointer test-x64-desktop-layout test-x64-desktop-manager test-x64-explorer-paging test-x64-rtc test-x64-vfs test-x64-terminal-output test-x64-task-manager test-x64-task-context test-x64-task-runtime test-x64-scheduler test-x64-kernel-stack test-x64-kernel-stack-backing $(BUILD)/starstruckos.img
	@set +e; timeout 5s $(QEMU) -drive format=raw,file=$(BUILD)/starstruckos.img -display none -serial stdio -monitor none -no-reboot -no-shutdown > $(BUILD)/serial.log 2>&1; result=$$?; set -e; \
	if [ "$$result" -ne 124 ]; then cat $(BUILD)/serial.log; echo "QEMU exited unexpectedly: $$result"; exit 1; fi
	@grep -q "STARSTRUCKOS: kernel online" $(BUILD)/serial.log
	@grep -q "STARSTRUCKOS: VGA console initialized" $(BUILD)/serial.log
	@echo "QEMU BIOS boot smoke test passed."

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

# A/B release slots with a trial boot: host tests (with a power-cut
# simulation) under ASan/UBSan, plus a freestanding build that must not need
# any outside symbol, so the UEFI loader can link it.
.PHONY: test-update-slots
test: test-update-slots
test-update-slots: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state \
		boot/state/boot_state.c boot/state/update_slots.c \
		boot/tests/update_slots_test.c -o $(BUILD)/update_slots_test
	$(BUILD)/update_slots_test
	$(CC) $(UEFI_CFLAGS) -Iboot/state -c boot/state/update_slots.c \
		-o $(BUILD)/update_slots_freestanding.o
	$(CC) $(UEFI_CFLAGS) -Iboot/state -c boot/state/boot_state.c \
		-o $(BUILD)/boot_state_freestanding.o
	$(LD) -r -o $(BUILD)/update_slots_combined.o \
		$(BUILD)/update_slots_freestanding.o $(BUILD)/boot_state_freestanding.o
	@if nm -u $(BUILD)/update_slots_combined.o | grep -q .; then \
		nm -u $(BUILD)/update_slots_combined.o; \
		echo "update slot logic must not depend on outside symbols"; exit 1; fi

test-recovery-validate: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/state \
		boot/state/recovery_validate.c boot/tests/recovery_validate_test.c \
		-o $(BUILD)/recovery_validate_test
	$(BUILD)/recovery_validate_test

# Boot manifest format checker: host tests under AddressSanitizer and
# UndefinedBehaviorSanitizer, plus a freestanding build that must not need
# any outside symbol (so the UEFI loader can link it later).
test-boot-manifest: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state \
		boot/state/boot_manifest.c boot/tests/boot_manifest_test.c \
		-o $(BUILD)/boot_manifest_test
	$(BUILD)/boot_manifest_test
	$(CC) $(KERNEL64_CFLAGS) -c boot/state/boot_manifest.c \
		-o $(BUILD)/boot_manifest_freestanding.o
	@if nm -u $(BUILD)/boot_manifest_freestanding.o | grep -q .; then \
		nm -u $(BUILD)/boot_manifest_freestanding.o; \
		echo "boot_manifest.c must not depend on outside symbols"; exit 1; fi

MONOCYPHER_SRCS := third_party/monocypher/monocypher.c \
                   third_party/monocypher/monocypher-ed25519.c

.PHONY: test-boot-verify
test: test-boot-verify
test-boot-verify: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state -Ithird_party/monocypher \
		boot/state/boot_manifest.c boot/state/boot_verify.c $(MONOCYPHER_SRCS) \
		boot/tests/boot_verify_test.c -o $(BUILD)/boot_verify_test
	$(BUILD)/boot_verify_test
	$(CC) $(UEFI_CFLAGS) -Ithird_party/monocypher -c boot/state/boot_verify.c \
		-o $(BUILD)/boot_verify_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher.c \
		-o $(BUILD)/monocypher_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher-ed25519.c \
		-o $(BUILD)/monocypher_ed25519_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c boot/state/boot_manifest.c \
		-o $(BUILD)/boot_manifest_uefi_freestanding.o
	$(LD) -r -o $(BUILD)/boot_verify_combined.o $(BUILD)/boot_verify_freestanding.o \
		$(BUILD)/monocypher_freestanding.o $(BUILD)/monocypher_ed25519_freestanding.o \
		$(BUILD)/boot_manifest_uefi_freestanding.o
	@if nm -u $(BUILD)/boot_verify_combined.o | grep -q .; then \
		nm -u $(BUILD)/boot_verify_combined.o; \
		echo "boot verification must not depend on outside symbols"; exit 1; fi

# Fyxa WRAITH, the built-in antivirus (docs/security/WRAITH.md): pure-logic
# host tests for the no_std library.
.PHONY: test-wraith
test: test-wraith
test-wraith:
	cargo +1.100.1 test --manifest-path rust/Cargo.toml --locked -p starstruck-wraith --target x86_64-unknown-linux-gnu

# Signed update manifest (docs/security/UPDATE_MANIFEST.md).
.PHONY: test-update-manifest
test: test-update-manifest
test-update-manifest: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state -Iboot/tools -Ithird_party/monocypher \
		boot/state/boot_manifest.c boot/state/boot_verify.c boot/state/update_manifest.c \
		boot/tools/boot_manifest_writer.c boot/tools/update_manifest_writer.c \
		$(MONOCYPHER_SRCS) boot/tests/update_manifest_test.c -o $(BUILD)/update_manifest_test
	$(BUILD)/update_manifest_test
	$(CC) $(UEFI_CFLAGS) -Iboot/state -Ithird_party/monocypher -c boot/state/update_manifest.c \
		-o $(BUILD)/update_manifest_freestanding.o
	$(CC) $(UEFI_CFLAGS) -Ithird_party/monocypher -c boot/state/boot_verify.c \
		-o $(BUILD)/update_boot_verify_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher.c \
		-o $(BUILD)/update_monocypher_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher-ed25519.c \
		-o $(BUILD)/update_monocypher_ed25519_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c boot/state/boot_manifest.c \
		-o $(BUILD)/update_boot_manifest_freestanding.o
	$(LD) -r -o $(BUILD)/update_manifest_combined.o $(BUILD)/update_manifest_freestanding.o \
		$(BUILD)/update_boot_verify_freestanding.o $(BUILD)/update_monocypher_freestanding.o \
		$(BUILD)/update_monocypher_ed25519_freestanding.o \
		$(BUILD)/update_boot_manifest_freestanding.o
	@if nm -u $(BUILD)/update_manifest_combined.o | grep -q .; then \
		nm -u $(BUILD)/update_manifest_combined.o; \
		echo "update manifest checks must not depend on outside symbols"; exit 1; fi

# Signed key list: which release keys the offline root key allows
# (docs/security/KEY_LIST.md, SECURITY_DESIGN.md §5.2).
.PHONY: test-key-list
test: test-key-list
test-key-list: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state -Iboot/tools -Ithird_party/monocypher \
		boot/state/key_list.c boot/state/boot_manifest.c boot/state/boot_verify.c \
		boot/state/update_manifest.c boot/tools/key_list_writer.c \
		boot/tools/boot_manifest_writer.c boot/tools/update_manifest_writer.c \
		$(MONOCYPHER_SRCS) boot/tests/key_list_test.c -o $(BUILD)/key_list_test
	$(BUILD)/key_list_test
	$(CC) $(UEFI_CFLAGS) -Iboot/state -Ithird_party/monocypher -c boot/state/key_list.c \
		-o $(BUILD)/key_list_freestanding.o
	$(CC) $(UEFI_CFLAGS) -Ithird_party/monocypher -c boot/state/boot_verify.c \
		-o $(BUILD)/key_list_boot_verify_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher.c \
		-o $(BUILD)/key_list_monocypher_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher-ed25519.c \
		-o $(BUILD)/key_list_monocypher_ed25519_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c boot/state/boot_manifest.c \
		-o $(BUILD)/key_list_boot_manifest_freestanding.o
	$(LD) -r -o $(BUILD)/key_list_combined.o $(BUILD)/key_list_freestanding.o \
		$(BUILD)/key_list_boot_verify_freestanding.o $(BUILD)/key_list_monocypher_freestanding.o \
		$(BUILD)/key_list_monocypher_ed25519_freestanding.o \
		$(BUILD)/key_list_boot_manifest_freestanding.o
	@if nm -u $(BUILD)/key_list_combined.o | grep -q .; then \
		nm -u $(BUILD)/key_list_combined.o; \
		echo "key list checks must not depend on outside symbols"; exit 1; fi

# Root key rotation (docs/security/KEY_LIST.md#replacing-the-root-key).
.PHONY: test-root-rotation
test: test-root-rotation
test-root-rotation: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state -Iboot/tools -Ithird_party/monocypher \
		boot/state/root_rotation.c boot/state/key_list.c boot/state/boot_manifest.c \
		boot/state/boot_verify.c boot/tools/root_rotation_writer.c boot/tools/key_list_writer.c \
		$(MONOCYPHER_SRCS) boot/tests/root_rotation_test.c -o $(BUILD)/root_rotation_test
	$(BUILD)/root_rotation_test
	$(CC) $(UEFI_CFLAGS) -Iboot/state -Ithird_party/monocypher -c boot/state/root_rotation.c \
		-o $(BUILD)/root_rotation_freestanding.o
	$(CC) $(UEFI_CFLAGS) -Ithird_party/monocypher -c boot/state/boot_verify.c \
		-o $(BUILD)/root_rotation_boot_verify_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher.c \
		-o $(BUILD)/root_rotation_monocypher_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c third_party/monocypher/monocypher-ed25519.c \
		-o $(BUILD)/root_rotation_monocypher_ed25519_freestanding.o
	$(CC) $(UEFI_CFLAGS) -c boot/state/boot_manifest.c \
		-o $(BUILD)/root_rotation_boot_manifest_freestanding.o
	$(LD) -r -o $(BUILD)/root_rotation_combined.o $(BUILD)/root_rotation_freestanding.o \
		$(BUILD)/root_rotation_boot_verify_freestanding.o \
		$(BUILD)/root_rotation_monocypher_freestanding.o \
		$(BUILD)/root_rotation_monocypher_ed25519_freestanding.o \
		$(BUILD)/root_rotation_boot_manifest_freestanding.o
	@if nm -u $(BUILD)/root_rotation_combined.o | grep -q .; then \
		nm -u $(BUILD)/root_rotation_combined.o; \
		echo "root rotation checks must not depend on outside symbols"; exit 1; fi

# Recovery loop guard (docs/security/RECOVERY_GUARD.md).
.PHONY: test-recovery-guard
test: test-recovery-guard
test-recovery-guard: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state \
		boot/state/recovery_guard.c boot/tests/recovery_guard_test.c -o $(BUILD)/recovery_guard_test
	$(BUILD)/recovery_guard_test
	$(CC) $(UEFI_CFLAGS) -Iboot/state -c boot/state/recovery_guard.c \
		-o $(BUILD)/recovery_guard_freestanding.o
	@if nm -u $(BUILD)/recovery_guard_freestanding.o | grep -q .; then \
		nm -u $(BUILD)/recovery_guard_freestanding.o; \
		echo "recovery guard must not depend on outside symbols"; exit 1; fi

$(BUILD)/uefi-main.o: boot/uefi/main.c boot/uefi/config.h boot/uefi/elf64.h boot/uefi/memory_map.h boot/uefi/boot_info_builder.h boot/uefi/x64_stack.h boot/uefi/pe_sections.h boot/uefi/x64_handoff_map.h boot/uefi/x64_paging.h boot/uefi/x64_transition.h boot/uefi/framebuffer.h boot/uefi/gop.h boot/uefi/boot_menu.h boot/uefi/frame_metadata.h boot/uefi/boot_signature.h boot/uefi/trusted_keys.h boot/state/boot_verify.h boot/state/boot_manifest.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -Iboot/state -c $< -o $@

# Boot signature checks (docs/security/CRYPTO_DECISION.md, BOOT_MANIFEST.md).
$(BUILD)/uefi-boot-signature.o: boot/uefi/boot_signature.c boot/uefi/boot_signature.h boot/state/boot_verify.h boot/state/boot_manifest.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/state -c $< -o $@

$(BUILD)/uefi-boot-verify.o: boot/state/boot_verify.c boot/state/boot_verify.h boot/state/boot_manifest.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Ithird_party/monocypher -c $< -o $@

$(BUILD)/uefi-boot-manifest.o: boot/state/boot_manifest.c boot/state/boot_manifest.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi-monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi-monocypher-ed25519.o: third_party/monocypher/monocypher-ed25519.c third_party/monocypher/monocypher-ed25519.h third_party/monocypher/monocypher.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

.PHONY: test-boot-signature test-uefi-signed-boot boot-sign-tool FORCE
test: test-boot-signature

# Host signing tool: keygen, keys-c, sign, verify.
BOOT_SIGN_TOOL := $(BUILD)/starstruck-boot-sign

$(BOOT_SIGN_TOOL): boot/tools/boot_manifest_tool.c boot/tools/boot_manifest_writer.c boot/tools/boot_manifest_writer.h boot/tools/update_manifest_writer.c boot/tools/update_manifest_writer.h boot/tools/key_list_writer.c boot/tools/key_list_writer.h boot/state/boot_manifest.c boot/state/boot_manifest.h boot/state/boot_verify.c boot/state/boot_verify.h boot/state/update_manifest.c boot/state/update_manifest.h boot/state/key_list.c boot/state/key_list.h boot/tools/root_rotation_writer.c boot/tools/root_rotation_writer.h boot/state/root_rotation.c boot/state/root_rotation.h $(MONOCYPHER_SRCS) | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Iboot/state -Iboot/tools -Ithird_party/monocypher \
		boot/tools/boot_manifest_tool.c boot/tools/boot_manifest_writer.c \
		boot/tools/update_manifest_writer.c boot/state/update_manifest.c \
		boot/tools/key_list_writer.c boot/state/key_list.c \
		boot/tools/root_rotation_writer.c boot/state/root_rotation.c \
		boot/state/boot_manifest.c boot/state/boot_verify.c $(MONOCYPHER_SRCS) -o $@

boot-sign-tool: $(BOOT_SIGN_TOOL)

# Builds and checks real update bundles with the signing tool
# Placed after BOOT_SIGN_TOOL is set, so the tool is built first.
# (docs/security/UPDATE_MANIFEST.md#making-a-bundle).
.PHONY: test-update-pack
test: test-update-pack
test-update-pack: $(BOOT_SIGN_TOOL)
	scripts/test-update-pack.sh $(BOOT_SIGN_TOOL) $(BUILD)/update-pack-test

# The loader's trusted public keys. Pass public key files (32 bytes each,
# made with `starstruck-boot-sign keygen`), never secret keys:
#   make uefi-app BOOT_PUBKEYS=/path/release.pub
# BOOT_REQUIRE_SIGNED=1 refuses unverified kernels even with Secure Boot off.
# With no keys, every kernel boots as UNVERIFIED unless Secure Boot is on.
BOOT_PUBKEYS ?=
BOOT_REQUIRE_SIGNED ?= 0
BOOT_MINIMUM_SVN ?= 0
BOOT_KEYS_FLAGS := $(if $(filter 1,$(BOOT_REQUIRE_SIGNED)),--require-signed) --minimum-svn $(BOOT_MINIMUM_SVN)

FORCE:

$(BUILD)/uefi-trusted-keys.c: FORCE $(BOOT_SIGN_TOOL) | $(BUILD)
	$(BOOT_SIGN_TOOL) keys-c $(BOOT_KEYS_FLAGS) $(BOOT_PUBKEYS) > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

$(BUILD)/uefi-trusted-keys.o: $(BUILD)/uefi-trusted-keys.c boot/uefi/trusted_keys.h boot/state/boot_verify.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -Iboot/state -c $< -o $@

# Boots the loader under OVMF with a throwaway key, require-signed and
# minimum SVN 5: a valid manifest boots; a tampered kernel, another key, an
# edited or older manifest, an unlisted kernel and no manifest are refused.
SIGNED_BOOT_TEST := $(BUILD)/signed-boot-test

test-uefi-signed-boot: $(BOOT_SIGN_TOOL) $(UEFI_LOADER_OBJS) $(BUILD)/uefi-test-kernel.elf
	rm -rf $(SIGNED_BOOT_TEST)
	mkdir -p $(SIGNED_BOOT_TEST)
	$(BOOT_SIGN_TOOL) keygen $(SIGNED_BOOT_TEST)/test.key $(SIGNED_BOOT_TEST)/test.pub
	$(BOOT_SIGN_TOOL) keygen $(SIGNED_BOOT_TEST)/other.key $(SIGNED_BOOT_TEST)/other.pub
	$(BOOT_SIGN_TOOL) keys-c --require-signed --minimum-svn 5 $(SIGNED_BOOT_TEST)/test.pub \
		> $(SIGNED_BOOT_TEST)/trusted-keys.c
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -Iboot/state -c $(SIGNED_BOOT_TEST)/trusted-keys.c \
		-o $(SIGNED_BOOT_TEST)/trusted-keys.o
	$(LD) -nostdlib -znocombreloc -T $(UEFI_LDS) -shared -Bsymbolic \
		$(UEFI_CRT) $(UEFI_LOADER_OBJS) $(SIGNED_BOOT_TEST)/trusted-keys.o \
		-L/usr/lib -lefi -lgnuefi -o $(SIGNED_BOOT_TEST)/starstruck-uefi.so
	$(OBJCOPY) -j .text -j .sdata -j .data -j .dynamic -j .dynsym \
		-j .rel -j .rela -j .reloc --target=efi-app-x86_64 \
		$(SIGNED_BOOT_TEST)/starstruck-uefi.so $(SIGNED_BOOT_TEST)/BOOTX64.EFI
	scripts/test-uefi-signed-boot.sh $(BOOT_SIGN_TOOL) $(SIGNED_BOOT_TEST) $(BUILD)/uefi-test-kernel.elf

test-boot-signature: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-sanitize-recover=all -Iboot/state -Iboot/uefi -Iboot/tools \
		-Ithird_party/monocypher boot/tests/boot_signature_test.c \
		boot/uefi/boot_signature.c boot/tools/boot_manifest_writer.c \
		boot/state/boot_manifest.c boot/state/boot_verify.c $(MONOCYPHER_SRCS) \
		-o $(BUILD)/boot_signature_test
	$(BUILD)/boot_signature_test

$(BUILD)/uefi-config.o: boot/uefi/config.c boot/uefi/config.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-elf64.o: boot/uefi/elf64.c boot/uefi/elf64.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-memory-map.o: boot/uefi/memory_map.c boot/uefi/memory_map.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-boot-info.o: boot/uefi/boot_info_builder.c boot/uefi/boot_info_builder.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-frame-metadata.o: boot/uefi/frame_metadata.c boot/uefi/frame_metadata.h boot/uefi/memory_map.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-x64-stack.o: boot/uefi/x64_stack.c boot/uefi/x64_stack.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-pe-sections.o: boot/uefi/pe_sections.c boot/uefi/pe_sections.h boot/uefi/x64_paging.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-x64-paging.o: boot/uefi/x64_paging.c boot/uefi/x64_paging.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-framebuffer.o: boot/uefi/framebuffer.c boot/uefi/framebuffer.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/uefi-gop.o: boot/uefi/gop.c boot/uefi/gop.h boot/uefi/framebuffer.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

# Boot menu items and drawing (desktop heading font); host-tested below.
$(BUILD)/uefi-boot-menu.o: boot/uefi/boot_menu.c boot/uefi/boot_menu.h boot/uefi/config.h kernel/x86_64/font.h kernel/x86_64/font_atlas.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

.PHONY: test-uefi-boot-menu
test: test-uefi-boot-menu
test-uefi-boot-menu: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iboot/uefi boot/uefi/config.c boot/uefi/boot_menu.c boot/uefi/boot_menu_test.c \
		-o $(BUILD)/uefi_boot_menu_test
	$(BUILD)/uefi_boot_menu_test

$(BUILD)/uefi-transition.o: boot/uefi/x64_transition.S | $(BUILD)
	as --64 $< -o $@

$(BUILD)/uefi-x64-handoff-map.o: boot/uefi/x64_handoff_map.c boot/uefi/x64_handoff_map.h boot/uefi/x64_paging.h boot/uefi/x64_stack.h boot/uefi/pe_sections.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -c $< -o $@

# Every loader object except the generated trusted-key table, so test builds
# can link the same loader with a throwaway key.
UEFI_LOADER_OBJS := $(BUILD)/uefi-main.o $(BUILD)/uefi-config.o $(BUILD)/uefi-elf64.o $(BUILD)/uefi-memory-map.o $(BUILD)/uefi-boot-info.o $(BUILD)/uefi-frame-metadata.o $(BUILD)/uefi-x64-stack.o $(BUILD)/uefi-pe-sections.o $(BUILD)/uefi-x64-paging.o $(BUILD)/uefi-x64-handoff-map.o $(BUILD)/uefi-framebuffer.o $(BUILD)/uefi-gop.o $(BUILD)/uefi-boot-menu.o $(BUILD)/uefi-transition.o \
                    $(BUILD)/uefi-boot-signature.o $(BUILD)/uefi-boot-verify.o $(BUILD)/uefi-boot-manifest.o $(BUILD)/uefi-monocypher.o $(BUILD)/uefi-monocypher-ed25519.o

# Live disc Secure Boot (docs/security/LIVE_DISC_SIGNING.md). Builds a
# loader that trusts a throwaway manifest key but does NOT require signed
# kernels by itself, signs it for Secure Boot with the OVMF test
# ("snakeoil") key, and boots the live disc's boot files from a read-only
# USB stick with Secure Boot on. Needs sbsign (sbsigntool).
.PHONY: test-live-secure-boot
LIVE_SB_TEST := $(BUILD)/live-secure-boot-test
test-live-secure-boot: $(BOOT_SIGN_TOOL) $(UEFI_LOADER_OBJS) $(BUILD)/uefi-test-kernel.elf
	rm -rf $(LIVE_SB_TEST)
	mkdir -p $(LIVE_SB_TEST)
	$(BOOT_SIGN_TOOL) keygen $(LIVE_SB_TEST)/release.key $(LIVE_SB_TEST)/release.pub
	$(BOOT_SIGN_TOOL) keys-c --minimum-svn 1 $(LIVE_SB_TEST)/release.pub \
		> $(LIVE_SB_TEST)/trusted-keys.c
	$(CC) $(UEFI_CFLAGS) -Iboot/uefi -Iboot/state -c $(LIVE_SB_TEST)/trusted-keys.c \
		-o $(LIVE_SB_TEST)/trusted-keys.o
	$(LD) -nostdlib -znocombreloc -T $(UEFI_LDS) -shared -Bsymbolic \
		$(UEFI_CRT) $(UEFI_LOADER_OBJS) $(LIVE_SB_TEST)/trusted-keys.o \
		-L/usr/lib -lefi -lgnuefi -o $(LIVE_SB_TEST)/starstruck-uefi.so
	$(OBJCOPY) -j .text -j .sdata -j .data -j .dynamic -j .dynsym \
		-j .rel -j .rela -j .reloc --target=efi-app-x86_64 \
		$(LIVE_SB_TEST)/starstruck-uefi.so $(LIVE_SB_TEST)/BOOTX64.EFI
	scripts/test-live-secure-boot.sh $(BOOT_SIGN_TOOL) $(LIVE_SB_TEST) $(BUILD)/uefi-test-kernel.elf

$(BUILD)/starstruck-uefi.so: $(UEFI_LOADER_OBJS) $(BUILD)/uefi-trusted-keys.o
	$(LD) -nostdlib -znocombreloc -T $(UEFI_LDS) -shared -Bsymbolic \
		$(UEFI_CRT) $(UEFI_LOADER_OBJS) $(BUILD)/uefi-trusted-keys.o \
		-L/usr/lib -lefi -lgnuefi -o $@

# First-boot setup defaults: every setting that can send data off the
# machine or let Fyxa act must default to off (docs/security/FIRST_BOOT_SETUP.md).
# Added to `test` with its own rule line so the shared target lists stay untouched.
.PHONY: test-setup-defaults
test: test-setup-defaults
test-setup-defaults:
	python3 scripts/check-setup-defaults.py --self-test
	python3 scripts/check-setup-defaults.py etc/starstruckos/setup-defaults.conf

test-uefi-config: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/config.c boot/uefi/config_test.c -o $(BUILD)/uefi_config_test
	$(BUILD)/uefi_config_test

test-uefi-elf64: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/elf64.c boot/uefi/elf64_test.c -o $(BUILD)/uefi_elf64_test
	$(BUILD)/uefi_elf64_test

test-uefi-memory-map: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/uefi \
		boot/uefi/memory_map.c boot/uefi/memory_map_test.c -o $(BUILD)/uefi_memory_map_test
	$(BUILD)/uefi_memory_map_test

test-uefi-frame-metadata: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/uefi \
		boot/uefi/frame_metadata.c boot/uefi/frame_metadata_test.c -o $(BUILD)/uefi_frame_metadata_test
	$(BUILD)/uefi_frame_metadata_test

test-uefi-boot-info: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/uefi \
		boot/uefi/boot_info_builder.c boot/uefi/boot_info_builder_test.c -o $(BUILD)/uefi_boot_info_test
	$(BUILD)/uefi_boot_info_test

test-uefi-framebuffer: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Iboot/uefi \
		boot/uefi/framebuffer.c boot/uefi/framebuffer_test.c -o $(BUILD)/uefi_framebuffer_test
	$(BUILD)/uefi_framebuffer_test

test-uefi-stack: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/x64_stack.c boot/uefi/x64_stack_test.c -o $(BUILD)/uefi_stack_test
	$(BUILD)/uefi_stack_test

test-uefi-paging: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/x64_paging.c boot/uefi/x64_paging_test.c -o $(BUILD)/uefi_paging_test
	$(BUILD)/uefi_paging_test

test-uefi-handoff-map: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/x64_handoff_map.c boot/uefi/x64_paging.c boot/uefi/x64_handoff_map_test.c \
		-o $(BUILD)/uefi_handoff_map_test
	$(BUILD)/uefi_handoff_map_test

test-uefi-transition: $(BUILD)/uefi-transition.o
	objdump -d $(BUILD)/uefi-transition.o > $(BUILD)/uefi-transition.dis
	grep -q "cli" $(BUILD)/uefi-transition.dis
	grep -q "rdmsr" $(BUILD)/uefi-transition.dis
	grep -q "wrmsr" $(BUILD)/uefi-transition.dis
	grep -q "lgdt" $(BUILD)/uefi-transition.dis
	grep -q "cr3" $(BUILD)/uefi-transition.dis
	grep -q "lretq" $(BUILD)/uefi-transition.dis
	grep -q "jmp.*%r11" $(BUILD)/uefi-transition.dis

test-x64-syscall-gate: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/syscall_gate.c kernel/tests/syscall_gate_test.c \
		-o $(BUILD)/x64_syscall_gate_test
	$(BUILD)/x64_syscall_gate_test

test-x64-syscall-entry: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/syscall_entry.c kernel/tests/syscall_entry_test.c \
		-o $(BUILD)/x64_syscall_entry_test
	$(BUILD)/x64_syscall_entry_test
	as --64 kernel/x86_64/syscall_entry.S -o $(BUILD)/x64_syscall_entry.o
	objdump -dr $(BUILD)/x64_syscall_entry.o > $(BUILD)/x64_syscall_entry.dis
	grep -q "starstruck_x64_syscall_entry" $(BUILD)/x64_syscall_entry.dis
	grep -q "iretq" $(BUILD)/x64_syscall_entry.dis
	grep -q "starstruck_x64_syscall_entry_dispatch" $(BUILD)/x64_syscall_entry.dis
 
test-x64-syscall-dispatch: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/syscall.c kernel/tests/syscall_dispatch_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_syscall_dispatch_test
	$(BUILD)/x64_syscall_dispatch_test

test-x64-syscall-args: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/tests/syscall_args_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_syscall_args_test
	$(BUILD)/x64_syscall_args_test

test-x64-channel: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/tests/channel_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_channel_test
	$(BUILD)/x64_channel_test

test-x64-program-spawn: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/program_spawn.c kernel/tests/program_spawn_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_program_spawn_test
	$(BUILD)/x64_program_spawn_test

test-x64-spawn-real-memory: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/pmm.c kernel/x86_64/vmm.c kernel/x86_64/boot_page_tables.c \
		kernel/x86_64/address_space.c kernel/x86_64/user_elf.c \
		kernel/x86_64/user_process.c kernel/x86_64/user_process_launch.c \
		kernel/x86_64/user_stack.c kernel/x86_64/user_iret_frame.c \
		kernel/x86_64/user_process_elf_launch.c kernel/x86_64/program_spawn.c \
		kernel/x86_64/spawn_smoke_image.S kernel/tests/spawn_real_memory_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_spawn_real_memory_test
	$(BUILD)/x64_spawn_real_memory_test

test-x64-handle-table: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/tests/handle_table_test.c \
		$(BUILD)/rust-kernel-host.a -Wl,--gc-sections -o $(BUILD)/x64_handle_table_test
	$(BUILD)/x64_handle_table_test


test-x64-interrupts: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/interrupts_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_interrupts_test
	$(BUILD)/x64_interrupts_test

test-x64-interrupt-frame: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/interrupt_frame_test.c -o $(BUILD)/x64_interrupt_frame_test
	$(BUILD)/x64_interrupt_frame_test

test-x64-exception-policy: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/exception_policy_test.c -o $(BUILD)/x64_exception_policy_test
	$(BUILD)/x64_exception_policy_test

test-x64-user-fault: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/user_fault_test.c -o $(BUILD)/x64_user_fault_test
	$(BUILD)/x64_user_fault_test

test-x64-user-iret-frame: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/user_iret_frame.c kernel/tests/user_iret_frame_test.c -o $(BUILD)/x64_user_iret_frame_test
	$(BUILD)/x64_user_iret_frame_test

test-x64-user-range: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/user_range.c kernel/tests/user_range_test.c -o $(BUILD)/x64_user_range_test
	$(BUILD)/x64_user_range_test

test-x64-user-process: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Ikernel/x86_64 \
		kernel/x86_64/user_process.c kernel/x86_64/user_iret_frame.c \
		kernel/tests/user_process_test.c $(BUILD)/rust-kernel-host.a \
		-Wl,--gc-sections -o $(BUILD)/x64_user_process_test
	$(BUILD)/x64_user_process_test

# The process descriptor's layout is private: only the lifecycle code
# (user_process.c, user_entry.c) and host tests may include the header that
# describes it. Everything else must use the functions in user_process.h.
test-x64-user-process-private:
	@bad=$$(grep -rl --include='*.c' --include='*.h' '"user_process_state.h"' kernel \
		| grep -v -e '^kernel/x86_64/user_process\.c$$' -e '^kernel/x86_64/user_entry\.c$$' \
		-e '^kernel/x86_64/user_process_state\.h$$' -e '^kernel/tests/' || true); \
	if [ -n "$$bad" ]; then \
		echo "user_process_state.h is private; included by:"; echo "$$bad"; exit 1; \
	fi; \
	echo "user process layout stays private."

test-x64-user-process-launch: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/include -Ikernel/x86_64 \
		kernel/x86_64/user_process.c kernel/x86_64/user_process_launch.c \
		kernel/x86_64/user_stack.c kernel/x86_64/user_iret_frame.c \
		kernel/tests/user_process_launch_test.c $(BUILD)/rust-kernel-host.a \
		-Wl,--gc-sections -o $(BUILD)/x64_user_process_launch_test
	$(BUILD)/x64_user_process_launch_test

test-x64-user-stack:  | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/user_stack.c kernel/tests/user_stack_test.c \
		-o $(BUILD)/x64_user_stack_test
	$(BUILD)/x64_user_stack_test

test-x64-user-elf: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/user_elf.c kernel/tests/user_elf_test.c \
		-o $(BUILD)/x64_user_elf_test
	$(BUILD)/x64_user_elf_test

test-x64-user-process-elf-launch: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/user_process_elf_launch.c \
		kernel/tests/user_process_elf_launch_test.c \
		-o $(BUILD)/x64_user_process_elf_launch_test
	$(BUILD)/x64_user_process_elf_launch_test

test-x64-keyboard: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/keyboard_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_keyboard_test
	$(BUILD)/x64_keyboard_test

test-x64-display: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c boot/uefi/framebuffer.c kernel/tests/display_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_display_test
	$(BUILD)/x64_display_test

test-x64-mouse: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/mouse_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_mouse_test
	$(BUILD)/x64_mouse_test

test-x64-ps2-mouse: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/ps2_mouse_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_ps2_mouse_test
	$(BUILD)/x64_ps2_mouse_test

test-x64-pointer: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/pointer_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_pointer_test
	$(BUILD)/x64_pointer_test

test-x64-task-manager: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/task_manager.c kernel/tests/task_manager_test.c \
		$(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_task_manager_test
	$(BUILD)/x64_task_manager_test

test-x64-xstate: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/xstate.c kernel/tests/xstate_test.c \
		-o $(BUILD)/x64_xstate_test
	$(BUILD)/x64_xstate_test

$(BUILD)/rust-kernel-host.a: rust/Cargo.toml rust/Cargo.lock rust/kernel/Cargo.toml rust/kernel/src/lib.rs rust/kernel/src/ffi.rs rust/kernel/src/xstate.rs rust/kernel/src/task_context.rs rust/kernel/src/task_manager.rs rust/kernel/src/task_runtime.rs rust/kernel/src/kernel_stack_backing.rs rust/kernel/src/kernel_stack.rs rust/kernel/src/virtual_range.rs rust/kernel/src/syscall_args.rs rust/kernel/src/handle_table.rs rust/kernel/src/channel.rs $(wildcard rust/kernel/src/storage/*.rs rust/kernel/src/virtio/*.rs rust/kernel/src/drivers/*.rs rust/kernel/src/audio/*.rs) rust-toolchain.toml .cargo/config.toml | $(BUILD)
	cargo +1.100.1 build --manifest-path rust/Cargo.toml --locked -p starstruck-kernel --lib --target x86_64-unknown-linux-gnu --release
	cp rust/target/x86_64-unknown-linux-gnu/release/libstarstruck_kernel.a $@

test-x64-task-context: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -m64 -mno-red-zone -Ikernel/x86_64 \
		kernel/x86_64/xstate.c kernel/x86_64/task_context.c kernel/x86_64/task_context_switch.S \
		kernel/tests/task_context_test.c $(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_task_context_test
	$(BUILD)/x64_task_context_test

test-x64-task-runtime: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -m64 -mno-red-zone -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/task_manager.c kernel/x86_64/xstate.c kernel/x86_64/task_context.c \
		kernel/x86_64/task_context_switch.S kernel/x86_64/task_runtime.c \
		kernel/x86_64/kernel_stack_backing.c kernel/x86_64/kernel_stack.c \
		kernel/x86_64/virtual_range.c kernel/x86_64/pmm.c kernel/x86_64/vmm.c \
		kernel/tests/task_runtime_test.c $(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_task_runtime_test
	$(BUILD)/x64_task_runtime_test



test-x64-scheduler: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -m64 -mno-red-zone -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/scheduler.c kernel/x86_64/task_runtime.c \
		kernel/x86_64/tss.c kernel/x86_64/task_manager.c kernel/x86_64/xstate.c kernel/x86_64/task_context.c \
		kernel/x86_64/address_space.c kernel/x86_64/user_process.c kernel/x86_64/user_process_reap.c kernel/x86_64/user_entry.c kernel/x86_64/syscall.c \
		kernel/x86_64/program_spawn.c kernel/x86_64/user_process_elf_launch.c kernel/x86_64/user_elf.c \
		kernel/x86_64/user_process_launch.c kernel/x86_64/user_stack.c \
		kernel/x86_64/user_iret_frame.c kernel/x86_64/user_iret_enter.S kernel/x86_64/boot_page_tables.c \
		kernel/x86_64/task_context_switch.S kernel/x86_64/kernel_stack_backing.c \
		kernel/x86_64/kernel_stack.c kernel/x86_64/virtual_range.c \
		kernel/x86_64/pmm.c kernel/x86_64/vmm.c \
		kernel/tests/scheduler_test.c kernel/tests/scheduler_test_stack.S \
		$(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_scheduler_test
	$(BUILD)/x64_scheduler_test

test-x64-kernel-stack: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/kernel_stack.c kernel/x86_64/virtual_range.c \
		kernel/tests/kernel_stack_test.c $(BUILD)/rust-kernel-host.a \
		-o $(BUILD)/x64_kernel_stack_test
	$(BUILD)/x64_kernel_stack_test

test-x64-kernel-stack-backing: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -g -fsanitize=address -fno-omit-frame-pointer -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/kernel_stack_backing.c kernel/x86_64/kernel_stack.c \
		kernel/x86_64/virtual_range.c kernel/x86_64/pmm.c kernel/x86_64/vmm.c \
		kernel/tests/kernel_stack_backing_test.c $(BUILD)/rust-kernel-host.a \
		-o $(BUILD)/x64_kernel_stack_backing_test
	$(BUILD)/x64_kernel_stack_backing_test

test-x64-desktop-layout: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/desktop_layout.c kernel/tests/desktop_layout_test.c -o $(BUILD)/x64_desktop_layout_test
	$(BUILD)/x64_desktop_layout_test

test-x64-desktop-manager: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/desktop_layout.c kernel/x86_64/desktop_manager.c kernel/tests/desktop_manager_test.c -o $(BUILD)/x64_desktop_manager_test
	$(BUILD)/x64_desktop_manager_test

test-x64-explorer-paging: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/explorer_paging.c kernel/tests/explorer_paging_test.c -o $(BUILD)/x64_explorer_paging_test
	$(BUILD)/x64_explorer_paging_test

test-x64-rtc: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/rtc.c kernel/tests/rtc_test.c -o $(BUILD)/x64_rtc_test
	$(BUILD)/x64_rtc_test

test-x64-vfs: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/vfs.c kernel/tests/vfs_test.c -o $(BUILD)/x64_vfs_test
	$(BUILD)/x64_vfs_test

.PHONY: test-x64-wraith-store
test: test-x64-wraith-store
test-x64-wraith-store: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/wraith_store.c kernel/x86_64/user_data.c kernel/x86_64/vfs.c kernel/tests/wraith_store_test.c -o $(BUILD)/x64_wraith_store_test
	$(BUILD)/x64_wraith_store_test

.PHONY: test-x64-user-data
test: test-x64-user-data
test-x64-user-data: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/vfs.c kernel/x86_64/user_data.c kernel/tests/user_data_test.c -o $(BUILD)/x64_user_data_test
	$(BUILD)/x64_user_data_test

test-x64-ps2: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/tests/ps2_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_ps2_test
	$(BUILD)/x64_ps2_test

test-x64-terminal: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/terminal.c kernel/tests/terminal_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_terminal_test
	$(BUILD)/x64_terminal_test

test-x64-terminal-output: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/terminal_output.c kernel/tests/terminal_output_test.c -o $(BUILD)/x64_terminal_output_test
	$(BUILD)/x64_terminal_output_test

test-x64-event-loop: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/terminal.c kernel/x86_64/event_loop.c kernel/tests/event_loop_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_event_loop_test
	$(BUILD)/x64_event_loop_test

test-x64-shell: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 kernel/x86_64/shell.c kernel/tests/shell_test.c -o $(BUILD)/x64_shell_test
	$(BUILD)/x64_shell_test

test-x64-tss: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/tss.c kernel/tests/tss_test.c -o $(BUILD)/x64_tss_test
	$(BUILD)/x64_tss_test

test-x64-vmm: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
	kernel/x86_64/pmm.c kernel/x86_64/vmm.c kernel/tests/vmm_test.c \
	-o $(BUILD)/x64_vmm_test
	$(BUILD)/x64_vmm_test

test-x64-address-space: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/pmm.c kernel/x86_64/vmm.c kernel/x86_64/boot_page_tables.c \
		kernel/x86_64/address_space.c kernel/tests/address_space_test.c \
		-o $(BUILD)/x64_address_space_test
	$(BUILD)/x64_address_space_test

test-x64-vrange: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/virtual_range.c kernel/tests/virtual_range_test.c \
		$(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_virtual_range_test
	$(BUILD)/x64_virtual_range_test

test-x64-heap: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/heap.c kernel/tests/heap_test.c -o $(BUILD)/x64_heap_test
	$(BUILD)/x64_heap_test

test-x64-heap-memory: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/heap.c kernel/x86_64/heap_memory.c kernel/x86_64/virtual_range.c \
		kernel/x86_64/pmm.c kernel/x86_64/vmm.c kernel/tests/heap_memory_test.c \
		$(BUILD)/rust-kernel-host.a -o $(BUILD)/x64_heap_memory_test
	$(BUILD)/x64_heap_memory_test

test-x64-boot-metadata: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/boot_metadata.c kernel/x86_64/boot_page_tables.c \
		kernel/tests/boot_metadata_test.c -o $(BUILD)/x64_boot_metadata_test
	$(BUILD)/x64_boot_metadata_test

test-x64-pmm: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/pmm.c kernel/tests/pmm_test.c -o $(BUILD)/x64_pmm_test
	$(BUILD)/x64_pmm_test
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include \
		kernel/x86_64/pmm.c kernel/x86_64/pmm_boot.c kernel/tests/pmm_boot_test.c \
		-o $(BUILD)/x64_pmm_boot_test
	$(BUILD)/x64_pmm_boot_test

test-uefi-pe-sections: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Iboot/uefi \
		boot/uefi/pe_sections.c boot/uefi/pe_sections_test.c -o $(BUILD)/uefi_pe_sections_test
	$(BUILD)/uefi_pe_sections_test

$(BUILD)/kernel64-entry.o: kernel/x86_64/entry.S | $(BUILD)
	as --64 $< -o $@

$(BUILD)/kernel64-isr.o: kernel/x86_64/isr.S | $(BUILD)
	as --64 $< -o $@

# Program spawner header (docs/architecture/program-spawn.md), listed apart to keep merges simple.
$(BUILD)/kernel64.o: kernel/x86_64/program_spawn.h
# USB driver header (docs/architecture/usb.md), listed apart to keep merges simple.
$(BUILD)/kernel64.o: kernel/x86_64/usb.h
# WRAITH protected store header, listed apart to keep merges simple.
$(BUILD)/kernel64.o: kernel/x86_64/wraith_store.h
# Live mode for storage (docs/architecture/live-image.md, L3).
$(BUILD)/kernel64.o: kernel/x86_64/storage_live.h
$(BUILD)/kernel64.o: kernel/x86_64/wraith_service.h
$(BUILD)/kernel64.o: kernel/x86_64/boot_medium.h
# Live disc DVD drive (docs/architecture/live-image.md, L4).
$(BUILD)/kernel64.o: kernel/x86_64/dvd.h
$(BUILD)/kernel64.o: kernel/x86_64/kernel.c kernel/x86_64/live_welcome.h kernel/x86_64/rtc.h kernel/x86_64/keyboard.h kernel/x86_64/ps2.h kernel/x86_64/ps2_mouse.h kernel/x86_64/mouse.h kernel/x86_64/pointer.h kernel/x86_64/terminal.h kernel/x86_64/terminal_output.h kernel/x86_64/event_loop.h kernel/x86_64/desktop_layout.h kernel/x86_64/desktop_manager.h kernel/x86_64/settings_app.h kernel/x86_64/task_manager_app.h kernel/x86_64/calculator_app.h kernel/x86_64/notepad_app.h kernel/x86_64/terminal_app.h kernel/x86_64/explorer_app.h kernel/x86_64/audio_engine.h kernel/x86_64/audio_menu.h kernel/x86_64/audio_source.h kernel/x86_64/sound_page.h kernel/x86_64/update_source.h kernel/x86_64/updates_page.h kernel/x86_64/security_source.h kernel/x86_64/security_page.h kernel/x86_64/explorer_paging.h kernel/x86_64/shell.h kernel/x86_64/vfs.h kernel/x86_64/user_data.h kernel/x86_64/user_data_disk.h kernel/x86_64/user_data_store.h kernel/x86_64/interrupts.h kernel/x86_64/tss.h kernel/x86_64/pmm.h kernel/x86_64/pmm_boot.h kernel/x86_64/boot_metadata.h kernel/x86_64/task_context.h kernel/x86_64/boot_page_tables.h kernel/x86_64/vmm.h boot/include/boot_info.h boot/uefi/memory_map.h boot/uefi/framebuffer.h kernel/x86_64/renderer2d.h kernel/x86_64/scheduler.h kernel/x86_64/user_process.h kernel/x86_64/user_process_reap.h kernel/x86_64/handle_table.h kernel/x86_64/channel.h kernel/x86_64/syscall.h kernel/x86_64/task_runtime.h kernel/x86_64/address_space.h kernel/x86_64/xstate.h kernel/x86_64/pci.h kernel/x86_64/pci_native.h kernel/x86_64/virtio_probe.h kernel/x86_64/hda_probe.h kernel/x86_64/device_list.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

test-x64-compositor: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		kernel/x86_64/compositor.c boot/uefi/framebuffer.c \
		kernel/tests/compositor_test.c \
		-o $(BUILD)/x64_compositor_test
	$(BUILD)/x64_compositor_test

$(BUILD)/kernel64-renderer2d.o: kernel/x86_64/renderer2d.c kernel/x86_64/renderer2d.h kernel/x86_64/live_welcome.h kernel/x86_64/desktop_apps.h kernel/x86_64/font.h kernel/x86_64/font_atlas.h kernel/x86_64/mascot.h kernel/x86_64/desktop_layout.h kernel/x86_64/terminal_output.h kernel/x86_64/vfs.h kernel/x86_64/explorer_paging.h boot/uefi/framebuffer.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

test-x64-renderer2d: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c boot/uefi/framebuffer.c kernel/tests/renderer2d_test.c \
		-o $(BUILD)/x64_renderer2d_test
	$(BUILD)/x64_renderer2d_test

$(BUILD)/kernel64-framebuffer.o: boot/uefi/framebuffer.c boot/uefi/framebuffer.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/kernel64-tss.o: kernel/x86_64/tss.c kernel/x86_64/tss.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-pmm.o: kernel/x86_64/pmm.c kernel/x86_64/pmm.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-pmm-boot.o: kernel/x86_64/pmm_boot.c kernel/x86_64/pmm_boot.h kernel/x86_64/pmm.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-boot-metadata.o: kernel/x86_64/boot_metadata.c kernel/x86_64/boot_metadata.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-boot-page-tables.o: kernel/x86_64/boot_page_tables.c kernel/x86_64/boot_page_tables.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-vrange.o: kernel/x86_64/virtual_range.c kernel/x86_64/virtual_range.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-vmm.o: kernel/x86_64/vmm.c kernel/x86_64/vmm.h kernel/x86_64/pmm.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -DSTARSTRUCK_VMM_FREESTANDING -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-address-space.o: kernel/x86_64/address_space.c kernel/x86_64/address_space.h kernel/x86_64/vmm.h kernel/x86_64/pmm.h kernel/x86_64/boot_page_tables.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -DSTARSTRUCK_ADDRESS_SPACE_FREESTANDING -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-heap.o: kernel/x86_64/heap.c kernel/x86_64/heap.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-pci.o: kernel/x86_64/pci.c kernel/x86_64/pci.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-pci-native.o: kernel/x86_64/pci_native.c kernel/x86_64/pci_native.h kernel/x86_64/pci.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-terminal.o: kernel/x86_64/terminal.c kernel/x86_64/terminal.h kernel/x86_64/terminal_output.h kernel/x86_64/keyboard.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-terminal-output.o: kernel/x86_64/terminal_output.c kernel/x86_64/terminal_output.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-event-loop.o: kernel/x86_64/event_loop.c kernel/x86_64/event_loop.h kernel/x86_64/terminal.h kernel/x86_64/pointer.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-desktop-layout.o: kernel/x86_64/desktop_layout.c kernel/x86_64/desktop_layout.h kernel/x86_64/desktop_apps.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-explorer-paging.o: kernel/x86_64/explorer_paging.c kernel/x86_64/explorer_paging.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-rtc.o: kernel/x86_64/rtc.c kernel/x86_64/rtc.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-desktop-manager.o: kernel/x86_64/desktop_manager.c kernel/x86_64/desktop_apps.h kernel/x86_64/desktop_manager.h kernel/x86_64/desktop_layout.h kernel/x86_64/pointer.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-settings-app.o: kernel/x86_64/settings_app.c kernel/x86_64/settings_app.h kernel/x86_64/mascot.h kernel/x86_64/renderer2d.h kernel/x86_64/desktop_layout.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $(BUILD)/kernel64-settings-app-only.o
	$(LD) -r $(BUILD)/kernel64-settings-app-only.o $(BUILD)/kernel64-setup-screen.o $(BUILD)/kernel64-protection-page.o -o $@

# Settings app (docs/architecture/builtin-apps.md): host tests. Added to
# `test` with its own rule line so the shared target lists stay untouched.
.PHONY: test-x64-settings-app
test: test-x64-settings-app
test-x64-settings-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/settings_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c kernel/x86_64/desktop_layout.c \
		kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c boot/uefi/framebuffer.c \
		kernel/tests/settings_app_test.c -o $(BUILD)/x64_settings_app_test
	$(BUILD)/x64_settings_app_test

# First-boot setup screens (security area). Linked into the Settings app's
# object with `ld -r`, and its extra prerequisites listed on their own rule
# lines, so the long shared kernel link and dependency lines stay untouched.
$(BUILD)/kernel64-setup-screen.o: kernel/x86_64/setup_screen.c kernel/x86_64/setup_screen.h kernel/x86_64/settings_app.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@
$(BUILD)/kernel64.o: kernel/x86_64/setup_screen.h
$(BUILD)/kernel64-settings-app.o: $(BUILD)/kernel64-setup-screen.o
$(BUILD)/rust-kernel-host.a $(BUILD)/rust-xstate.a: rust/kernel/src/setup_ffi.rs rust/kernel/src/setup_flow.rs rust/kernel/src/account_names.rs

# First-boot setup screens (docs/security/FIRST_BOOT_SETUP.md): host tests,
# with the Rust flow and name rules linked in. Own rule line, as above.
.PHONY: test-x64-setup-screen
test: test-x64-setup-screen
test-x64-setup-screen: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/setup_screen.c kernel/x86_64/settings_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c kernel/x86_64/desktop_layout.c boot/uefi/framebuffer.c \
		kernel/tests/setup_screen_test.c $(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) \
		-o $(BUILD)/x64_setup_screen_test
	$(BUILD)/x64_setup_screen_test

# Settings > Protection, the Fyxa WRAITH protection settings
# (docs/security/WRAITH_PROTECTIONS.md section 6). Linked into the Settings
# app's object like the setup screens; its rules and texts come from
# rust/wraith/src/settings.rs through rust/kernel/src/wraith_ffi.rs.
$(BUILD)/kernel64-protection-page.o: kernel/x86_64/protection_page.c kernel/x86_64/protection_page.h kernel/x86_64/keyboard.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@
$(BUILD)/kernel64.o: kernel/x86_64/protection_page.h
$(BUILD)/kernel64-settings-app.o: $(BUILD)/kernel64-protection-page.o
$(BUILD)/rust-kernel-host.a $(BUILD)/rust-xstate.a: rust/kernel/src/wraith_ffi.rs $(wildcard rust/wraith/src/*.rs) rust/wraith/Cargo.toml

.PHONY: test-x64-protection-page
test: test-x64-protection-page
test-x64-protection-page: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/protection_page.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c kernel/x86_64/desktop_layout.c boot/uefi/framebuffer.c \
		kernel/tests/protection_page_test.c $(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) \
		-o $(BUILD)/x64_protection_page_test
	$(BUILD)/x64_protection_page_test

$(BUILD)/kernel64-task-manager-app.o: kernel/x86_64/task_manager_app.c kernel/x86_64/task_manager_app.h kernel/x86_64/settings_app.h kernel/x86_64/desktop_manager.h kernel/x86_64/renderer2d.h kernel/x86_64/desktop_layout.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

# Task Manager app (docs/architecture/builtin-apps.md): host tests, added the
# same way as the Settings tests above.
.PHONY: test-x64-task-manager-app
test: test-x64-task-manager-app
test-x64-task-manager-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/task_manager_app.c kernel/x86_64/settings_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/task_manager_app_test.c -o $(BUILD)/x64_task_manager_app_test
	$(BUILD)/x64_task_manager_app_test

$(BUILD)/kernel64-audio-source.o: kernel/x86_64/audio_source.c kernel/x86_64/audio_source.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-audio-menu.o: kernel/x86_64/audio_menu.c kernel/x86_64/audio_menu.h kernel/x86_64/audio_source.h kernel/x86_64/renderer2d.h kernel/x86_64/desktop_layout.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

# Audio menu and its sound interface (docs/architecture/builtin-apps.md 2.6):
# host tests, added the same way as the Settings tests above.
.PHONY: test-x64-audio-menu
test: test-x64-audio-menu
test-x64-audio-menu: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/audio_menu.c kernel/x86_64/audio_source.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/audio_menu_test.c -o $(BUILD)/x64_audio_menu_test
	$(BUILD)/x64_audio_menu_test

# The Rust audio engine behind the audio menu's interface
# (docs/architecture/audio.md): host test through the menu's own calls.
.PHONY: test-x64-audio-engine
test: test-x64-audio-engine
test-x64-audio-engine: $(BUILD)/rust-kernel-host.a | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/audio_source.c kernel/tests/audio_engine_test.c \
		$(BUILD)/rust-kernel-host.a $(RUST_HOST_GC_LDFLAGS) -o $(BUILD)/x64_audio_engine_test
	$(BUILD)/x64_audio_engine_test

$(BUILD)/kernel64-sound-page.o: kernel/x86_64/sound_page.c kernel/x86_64/sound_page.h kernel/x86_64/audio_source.h kernel/x86_64/renderer2d.h kernel/x86_64/desktop_layout.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-sound-page
test: test-x64-sound-page
test-x64-sound-page: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/sound_page.c kernel/x86_64/audio_source.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/sound_page_test.c -o $(BUILD)/x64_sound_page_test
	$(BUILD)/x64_sound_page_test

$(BUILD)/kernel64-update-source.o: kernel/x86_64/update_source.c kernel/x86_64/update_source.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-updates-page.o: kernel/x86_64/updates_page.c kernel/x86_64/updates_page.h kernel/x86_64/mascot.h kernel/x86_64/update_source.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-updates-page
test: test-x64-updates-page
test-x64-updates-page: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/updates_page.c kernel/x86_64/update_source.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/updates_page_test.c -o $(BUILD)/x64_updates_page_test
	$(BUILD)/x64_updates_page_test

$(BUILD)/kernel64-security-source.o: kernel/x86_64/security_source.c kernel/x86_64/security_source.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/kernel64-security-page.o: kernel/x86_64/security_page.c kernel/x86_64/security_page.h kernel/x86_64/security_source.h kernel/x86_64/updates_page.h kernel/x86_64/update_source.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-security-page
test: test-x64-security-page
test-x64-security-page: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/security_page.c kernel/x86_64/security_source.c \
		kernel/x86_64/updates_page.c kernel/x86_64/update_source.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/security_page_test.c -o $(BUILD)/x64_security_page_test
	$(BUILD)/x64_security_page_test

$(BUILD)/kernel64-calculator-app.o: kernel/x86_64/calculator_app.c kernel/x86_64/calculator_app.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-calculator-app
test: test-x64-calculator-app
test-x64-calculator-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/calculator_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/calculator_app_test.c -o $(BUILD)/x64_calculator_app_test
	$(BUILD)/x64_calculator_app_test

$(BUILD)/kernel64-explorer-app.o: kernel/x86_64/explorer_app.c kernel/x86_64/explorer_app.h kernel/x86_64/explorer_paging.h kernel/x86_64/vfs.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-explorer-app
test: test-x64-explorer-app
test-x64-explorer-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/explorer_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/explorer_app_test.c -o $(BUILD)/x64_explorer_app_test
	$(BUILD)/x64_explorer_app_test

$(BUILD)/kernel64-terminal-app.o: kernel/x86_64/terminal_app.c kernel/x86_64/terminal_app.h kernel/x86_64/terminal_output.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-terminal-app
test: test-x64-terminal-app
test-x64-terminal-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/terminal_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/terminal_app_test.c -o $(BUILD)/x64_terminal_app_test
	$(BUILD)/x64_terminal_app_test

$(BUILD)/kernel64-notepad-app.o: kernel/x86_64/notepad_app.c kernel/x86_64/notepad_app.h kernel/x86_64/vfs.h kernel/x86_64/renderer2d.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-notepad-app
test: test-x64-notepad-app
test-x64-notepad-app: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/notepad_app.c kernel/x86_64/renderer2d.c kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/notepad_app_test.c -o $(BUILD)/x64_notepad_app_test
	$(BUILD)/x64_notepad_app_test

$(BUILD)/kernel64-shell.o: kernel/x86_64/shell.c kernel/x86_64/shell.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-vfs.o: kernel/x86_64/vfs.c kernel/x86_64/vfs.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-live-wipe.o: kernel/x86_64/live_wipe.c kernel/x86_64/live_wipe.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

# Live mode RAM wipe planner (docs/architecture/live-image.md, stage L4).
.PHONY: test-x64-live-wipe
test: test-x64-live-wipe
test-x64-live-wipe: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Ikernel/x86_64 -Iboot/include kernel/x86_64/live_wipe.c kernel/tests/x64_live_wipe_test.c \
		-o $(BUILD)/x64_live_wipe_test
	$(BUILD)/x64_live_wipe_test

$(BUILD)/kernel64-user-data.o: kernel/x86_64/user_data.c kernel/x86_64/user_data.h kernel/x86_64/vfs.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-wraith-store.o: kernel/x86_64/wraith_store.c kernel/x86_64/wraith_store.h kernel/x86_64/user_data.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-heap-memory.o: kernel/x86_64/heap_memory.c kernel/x86_64/heap_memory.h kernel/x86_64/heap.h kernel/x86_64/pmm.h kernel/x86_64/vmm.h kernel/x86_64/virtual_range.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-kernel-stack.o: kernel/x86_64/kernel_stack.c kernel/x86_64/kernel_stack.h kernel/x86_64/virtual_range.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-kernel-stack-backing.o: kernel/x86_64/kernel_stack_backing.c kernel/x86_64/kernel_stack_backing.h kernel/x86_64/kernel_stack.h kernel/x86_64/pmm.h kernel/x86_64/vmm.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -DSTARSTRUCK_VMM_FREESTANDING -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-task-manager.o: kernel/x86_64/task_manager.c kernel/x86_64/task_manager.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-xstate.o: kernel/x86_64/xstate.c kernel/x86_64/xstate.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -DSTARSTRUCK_XSTATE_FREESTANDING -Ikernel/x86_64 -c $< -o $@

$(BUILD)/rust-xstate.a: rust/Cargo.toml rust/Cargo.lock rust/kernel/Cargo.toml rust/kernel/src/lib.rs rust/kernel/src/ffi.rs rust/kernel/src/xstate.rs rust/kernel/src/task_context.rs rust/kernel/src/task_manager.rs rust/kernel/src/task_runtime.rs rust/kernel/src/kernel_stack_backing.rs rust/kernel/src/kernel_stack.rs rust/kernel/src/virtual_range.rs rust/kernel/src/syscall_args.rs rust/kernel/src/handle_table.rs rust/kernel/src/channel.rs $(wildcard rust/kernel/src/storage/*.rs rust/kernel/src/virtio/*.rs rust/kernel/src/drivers/*.rs rust/kernel/src/audio/*.rs) rust-toolchain.toml .cargo/config.toml | $(BUILD)
	cargo +1.100.1 build --manifest-path rust/Cargo.toml --locked -p starstruck-kernel --lib --target x86_64-unknown-none --release
	cp rust/target/x86_64-unknown-none/release/libstarstruck_kernel.a $@

$(BUILD)/kernel64-user-iret-frame.o: kernel/x86_64/user_iret_frame.c kernel/x86_64/user_iret_frame.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-iret-enter.o: kernel/x86_64/user_iret_enter.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-smoke.o: kernel/x86_64/user_smoke.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-fault-smoke.o: kernel/x86_64/user_fault_smoke.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-irq-smoke.o: kernel/x86_64/user_irq_smoke.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-xstate-smoke.o: kernel/x86_64/user_xstate_smoke.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-channel-smoke.o: kernel/x86_64/user_channel_smoke.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-spawn-smoke-image.o: kernel/x86_64/spawn_smoke_image.S | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-program-spawn.o: kernel/x86_64/program_spawn.c kernel/x86_64/program_spawn.h kernel/x86_64/user_process_elf_launch.h kernel/x86_64/user_process_reap.h kernel/x86_64/handle_table.h kernel/x86_64/address_space.h kernel/x86_64/user_process.h kernel/x86_64/scheduler.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-syscall-gate.o: kernel/x86_64/syscall_gate.c kernel/x86_64/syscall_gate.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-user-process.o: kernel/x86_64/user_process.c kernel/x86_64/user_process.h kernel/x86_64/user_process_state.h kernel/x86_64/handle_table.h kernel/x86_64/address_space.h kernel/x86_64/user_iret_frame.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-process-launch.o: kernel/x86_64/user_process_launch.c kernel/x86_64/user_process.h kernel/x86_64/user_stack.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-process-elf-launch.o: kernel/x86_64/user_process_elf_launch.c kernel/x86_64/user_process_elf_launch.h kernel/x86_64/handle_table.h kernel/x86_64/user_process.h kernel/x86_64/user_elf.h kernel/x86_64/scheduler.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-process-reap.o: kernel/x86_64/user_process_reap.c kernel/x86_64/user_process_reap.h kernel/x86_64/user_process.h kernel/x86_64/handle_table.h kernel/x86_64/scheduler.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-stack.o: kernel/x86_64/user_stack.c kernel/x86_64/user_stack.h kernel/x86_64/address_space.h boot/include/boot_info.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-elf.o: kernel/x86_64/user_elf.c kernel/x86_64/user_elf.h kernel/x86_64/address_space.h kernel/x86_64/user_process.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-user-entry.o: kernel/x86_64/user_entry.c kernel/x86_64/user_process.h kernel/x86_64/user_process_state.h kernel/x86_64/scheduler.h kernel/x86_64/address_space.h kernel/x86_64/task_context.h kernel/x86_64/tss.h kernel/x86_64/user_iret_frame.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@


$(BUILD)/kernel64-syscall-entry.o: kernel/x86_64/syscall_entry.c kernel/x86_64/syscall_entry.h kernel/x86_64/syscall.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-syscall-entry-asm.o: kernel/x86_64/syscall_entry.S | $(BUILD)
	as --64 $< -o $@

$(BUILD)/kernel64-syscall.o: kernel/x86_64/program_spawn.h
$(BUILD)/kernel64-syscall.o: kernel/x86_64/syscall.c kernel/x86_64/syscall.h kernel/x86_64/syscall_args.h kernel/x86_64/channel.h kernel/x86_64/handle_table.h kernel/x86_64/scheduler.h kernel/x86_64/user_process.h kernel/x86_64/user_fault.h kernel/x86_64/address_space.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@


$(BUILD)/kernel64-task-context.o: kernel/x86_64/task_context.c kernel/x86_64/task_context.h kernel/x86_64/xstate.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -c $< -o $@

$(BUILD)/kernel64-task-context-switch.o: kernel/x86_64/task_context_switch.S | $(BUILD)
	as --64 $< -o $@

$(BUILD)/kernel64-task-runtime.o: kernel/x86_64/task_runtime.c kernel/x86_64/task_runtime.h kernel/x86_64/task_manager.h kernel/x86_64/task_context.h kernel/x86_64/kernel_stack_backing.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/kernel64-scheduler.o: kernel/x86_64/scheduler.c kernel/x86_64/scheduler.h kernel/x86_64/user_process.h kernel/x86_64/task_runtime.h kernel/x86_64/tss.h kernel/x86_64/address_space.h kernel/x86_64/vmm.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -DSTARSTRUCK_SCHEDULER_FREESTANDING -Ikernel/x86_64 -Iboot/include -c $< -o $@

$(BUILD)/uefi-test-kernel.elf: $(BUILD)/kernel64-entry.o $(BUILD)/kernel64-isr.o $(BUILD)/kernel64.o $(BUILD)/kernel64-framebuffer.o $(BUILD)/kernel64-renderer2d.o $(BUILD)/kernel64-mascot.o $(BUILD)/kernel64-mascot-art.o $(BUILD)/kernel64-tss.o $(BUILD)/kernel64-pmm.o $(BUILD)/kernel64-pmm-boot.o $(BUILD)/kernel64-boot-metadata.o $(BUILD)/kernel64-boot-page-tables.o $(BUILD)/kernel64-vrange.o $(BUILD)/kernel64-vmm.o $(BUILD)/kernel64-address-space.o $(BUILD)/kernel64-user-iret-frame.o $(BUILD)/kernel64-user-iret-enter.o $(BUILD)/kernel64-user-smoke.o $(BUILD)/kernel64-user-fault-smoke.o $(BUILD)/kernel64-user-irq-smoke.o $(BUILD)/kernel64-user-xstate-smoke.o $(BUILD)/kernel64-user-channel-smoke.o $(BUILD)/kernel64-spawn-smoke-image.o $(BUILD)/kernel64-program-spawn.o $(BUILD)/kernel64-syscall-gate.o $(BUILD)/kernel64-user-process.o $(BUILD)/kernel64-user-process-launch.o $(BUILD)/kernel64-user-process-elf-launch.o $(BUILD)/kernel64-user-process-reap.o $(BUILD)/kernel64-user-stack.o $(BUILD)/kernel64-user-elf.o $(BUILD)/kernel64-user-entry.o $(BUILD)/kernel64-syscall.o $(BUILD)/kernel64-syscall-entry.o $(BUILD)/kernel64-syscall-entry-asm.o $(BUILD)/kernel64-heap.o $(BUILD)/kernel64-heap-memory.o $(BUILD)/kernel64-kernel-stack.o $(BUILD)/kernel64-kernel-stack-backing.o $(BUILD)/kernel64-task-manager.o $(BUILD)/kernel64-xstate.o $(BUILD)/kernel64-task-context.o $(BUILD)/kernel64-task-context-switch.o $(BUILD)/kernel64-task-runtime.o $(BUILD)/kernel64-scheduler.o $(BUILD)/kernel64-pci.o $(BUILD)/kernel64-pci-native.o $(BUILD)/kernel64-terminal.o $(BUILD)/kernel64-terminal-output.o $(BUILD)/kernel64-event-loop.o $(BUILD)/kernel64-desktop-layout.o $(BUILD)/kernel64-desktop-manager.o $(BUILD)/kernel64-settings-app.o $(BUILD)/kernel64-task-manager-app.o $(BUILD)/kernel64-calculator-app.o $(BUILD)/kernel64-notepad-app.o $(BUILD)/kernel64-terminal-app.o $(BUILD)/kernel64-explorer-app.o $(BUILD)/kernel64-audio-source.o $(BUILD)/kernel64-audio-menu.o $(BUILD)/kernel64-sound-page.o $(BUILD)/kernel64-update-source.o $(BUILD)/kernel64-updates-page.o $(BUILD)/kernel64-security-source.o $(BUILD)/kernel64-security-page.o $(BUILD)/kernel64-explorer-paging.o $(BUILD)/kernel64-rtc.o $(BUILD)/kernel64-shell.o $(BUILD)/kernel64-vfs.o $(BUILD)/kernel64-user-data.o $(BUILD)/kernel64-wraith-store.o $(BUILD)/kernel64-live-wipe.o $(BUILD)/rust-xstate.a kernel/x86_64/linker.ld
	$(LD) -nostdlib --build-id=none -static --gc-sections -T kernel/x86_64/linker.ld -o $@ $(BUILD)/kernel64-entry.o $(BUILD)/kernel64-isr.o $(BUILD)/kernel64.o $(BUILD)/kernel64-framebuffer.o $(BUILD)/kernel64-renderer2d.o $(BUILD)/kernel64-mascot.o $(BUILD)/kernel64-mascot-art.o $(BUILD)/kernel64-tss.o $(BUILD)/kernel64-pmm.o $(BUILD)/kernel64-pmm-boot.o $(BUILD)/kernel64-boot-metadata.o $(BUILD)/kernel64-boot-page-tables.o $(BUILD)/kernel64-vrange.o $(BUILD)/kernel64-vmm.o $(BUILD)/kernel64-address-space.o $(BUILD)/kernel64-user-iret-frame.o $(BUILD)/kernel64-user-iret-enter.o $(BUILD)/kernel64-user-smoke.o $(BUILD)/kernel64-user-fault-smoke.o $(BUILD)/kernel64-user-irq-smoke.o $(BUILD)/kernel64-user-xstate-smoke.o $(BUILD)/kernel64-user-channel-smoke.o $(BUILD)/kernel64-spawn-smoke-image.o $(BUILD)/kernel64-program-spawn.o $(BUILD)/kernel64-syscall-gate.o $(BUILD)/kernel64-user-process.o $(BUILD)/kernel64-user-process-launch.o $(BUILD)/kernel64-user-process-elf-launch.o $(BUILD)/kernel64-user-process-reap.o $(BUILD)/kernel64-user-stack.o $(BUILD)/kernel64-user-elf.o $(BUILD)/kernel64-user-entry.o $(BUILD)/kernel64-syscall.o $(BUILD)/kernel64-syscall-entry.o $(BUILD)/kernel64-syscall-entry-asm.o $(BUILD)/kernel64-heap.o $(BUILD)/kernel64-heap-memory.o $(BUILD)/kernel64-kernel-stack.o $(BUILD)/kernel64-kernel-stack-backing.o $(BUILD)/kernel64-task-manager.o $(BUILD)/kernel64-xstate.o $(BUILD)/kernel64-task-context.o $(BUILD)/kernel64-task-context-switch.o $(BUILD)/kernel64-task-runtime.o $(BUILD)/kernel64-scheduler.o $(BUILD)/kernel64-pci.o $(BUILD)/kernel64-pci-native.o $(BUILD)/kernel64-terminal.o $(BUILD)/kernel64-terminal-output.o $(BUILD)/kernel64-event-loop.o $(BUILD)/kernel64-desktop-layout.o $(BUILD)/kernel64-desktop-manager.o $(BUILD)/kernel64-settings-app.o $(BUILD)/kernel64-task-manager-app.o $(BUILD)/kernel64-calculator-app.o $(BUILD)/kernel64-notepad-app.o $(BUILD)/kernel64-terminal-app.o $(BUILD)/kernel64-explorer-app.o $(BUILD)/kernel64-audio-source.o $(BUILD)/kernel64-audio-menu.o $(BUILD)/kernel64-sound-page.o $(BUILD)/kernel64-update-source.o $(BUILD)/kernel64-updates-page.o $(BUILD)/kernel64-security-source.o $(BUILD)/kernel64-security-page.o $(BUILD)/kernel64-explorer-paging.o $(BUILD)/kernel64-rtc.o $(BUILD)/kernel64-shell.o $(BUILD)/kernel64-vfs.o $(BUILD)/kernel64-user-data.o $(BUILD)/kernel64-wraith-store.o $(BUILD)/kernel64-live-wipe.o $(BUILD)/rust-xstate.a

$(BUILD)/BOOTX64.EFI: $(BUILD)/starstruck-uefi.so
	$(OBJCOPY) -j .text -j .sdata -j .data -j .dynamic -j .dynsym \
		-j .rel -j .rela -j .reloc --target=efi-app-x86_64 $< $@

uefi-app: $(BUILD)/BOOTX64.EFI

test-uefi: uefi-app $(BUILD)/uefi-test-kernel.elf
	@readelf -l $(BUILD)/uefi-test-kernel.elf
	@command -v mkfs.vfat >/dev/null
	@command -v mcopy >/dev/null
	@command -v mkfs.ext2 >/dev/null
	@command -v fsck.fat >/dev/null
	@command -v mtype >/dev/null
	@command -v mkfs.exfat >/dev/null
	@command -v fsck.exfat >/dev/null
	@command -v mkntfs >/dev/null
	@command -v ntfscp >/dev/null
	@command -v mkfs.ext4 >/dev/null
	@command -v e2fsck >/dev/null
	@command -v python3 >/dev/null
	@OVMF_CODE="$$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_CODE_4M.fd' -o -name 'OVMF_CODE.fd' \) | sort | head -n 1)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	OVMF_VARS=""; \
	case "$$OVMF_CODE" in *4M*) OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS_4M*.fd' | sort | head -n 1)" ;; esac; \
	if [ -z "$$OVMF_VARS" ]; then OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_VARS.fd' -o -name 'OVMF_VARS*.fd' \) | sort | head -n 1)"; fi; \
	if [ -z "$$OVMF_VARS" ]; then echo "OVMF variables image not found"; exit 1; fi; \
	printf '%s\n' "$$OVMF_CODE" > $(BUILD)/OVMF_CODE_PATH; \
		cp "$$OVMF_VARS" $(BUILD)/OVMF_VARS.fd; \
	truncate -s 64M $(BUILD)/uefi-esp.img; \
	mkfs.vfat $(BUILD)/uefi-esp.img >/dev/null; \
	mmd -i $(BUILD)/uefi-esp.img ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK; \
	mcopy -i $(BUILD)/uefi-esp.img $(BUILD)/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI; \
	mcopy -i $(BUILD)/uefi-esp.img boot/uefi/starstruck.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	mcopy -i $(BUILD)/uefi-esp.img $(BUILD)/uefi-test-kernel.elf ::/EFI/STARSTRUCK/kernel.elf; \
	rm -f $(BUILD)/virtio-blk-scratch.img; \
	truncate -s 6M $(BUILD)/virtio-blk-scratch.img; \
	printf 'label: gpt\nfirst-lba: 34\nstart=34, size=1000, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="starstruck-scratch"\nstart=1100, size=400, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-fat"\nstart=1600, size=414, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="starstruck-ext2"\nstart=2048, size=4000, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-exfat"\nstart=6144, size=3000, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-ntfs"\nstart=9216, size=3000, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="starstruck-ext4"\n' | sfdisk -q $(BUILD)/virtio-blk-scratch.img; \
	printf 'STARSTRUCK VIRTIO-BLK SCRATCH DISK' | dd of=$(BUILD)/virtio-blk-scratch.img conv=notrunc status=none; \
	printf 'STARSTRUCK SCRATCH PARTITION ONE' | dd of=$(BUILD)/virtio-blk-scratch.img bs=512 seek=34 conv=notrunc status=none; \
	mkfs.vfat -F 12 -i 53545231 -n STARSTRUCK --offset 1100 $(BUILD)/virtio-blk-scratch.img 200 >/dev/null; \
	printf 'STARSTRUCK FAT FILE MARKER\nRead by the Rust FAT reader at boot.\n' > $(BUILD)/virtio-blk-fat-hello.txt; \
	mmd -i $(BUILD)/virtio-blk-scratch.img@@$$((1100 * 512)) ::/STARSTRUCK; \
	mcopy -i $(BUILD)/virtio-blk-scratch.img@@$$((1100 * 512)) $(BUILD)/virtio-blk-fat-hello.txt ::/STARSTRUCK/HELLO.TXT; \
	rm -rf $(BUILD)/virtio-blk-ext2-root; \
	mkdir -p $(BUILD)/virtio-blk-ext2-root/starstruck; \
	printf 'STARSTRUCK EXT2 FILE MARKER\nRead by the Rust ext2 reader at boot.\n' > $(BUILD)/virtio-blk-ext2-root/starstruck/hello.txt; \
	rm -f $(BUILD)/virtio-blk-ext2.img; \
	mkfs.ext2 -q -b 1024 -N 16 -m 0 -E root_owner=0:0 -d $(BUILD)/virtio-blk-ext2-root $(BUILD)/virtio-blk-ext2.img 200; \
	dd if=$(BUILD)/virtio-blk-ext2.img of=$(BUILD)/virtio-blk-scratch.img bs=512 seek=1600 conv=notrunc status=none; \
	printf 'STARSTRUCK EXFAT FILE MARKER\nRead by the Rust exFAT reader at boot.\n' > $(BUILD)/virtio-blk-exfat-hello.txt; \
	rm -f $(BUILD)/virtio-blk-exfat.img; \
	truncate -s $$((4000 * 512)) $(BUILD)/virtio-blk-exfat.img; \
	mkfs.exfat -q -b 4K -c 4K -L STARSTRUCK $(BUILD)/virtio-blk-exfat.img; \
	python3 -I scripts/exfat-add-file.py $(BUILD)/virtio-blk-exfat.img 0 Starstruck Hello.txt $(BUILD)/virtio-blk-exfat-hello.txt; \
	fsck.exfat -n $(BUILD)/virtio-blk-exfat.img >$(BUILD)/virtio-blk-exfat-fsck.log 2>&1 || { cat $(BUILD)/virtio-blk-exfat-fsck.log; echo "fsck.exfat found problems on the exFAT test volume"; exit 1; }; \
	dd if=$(BUILD)/virtio-blk-exfat.img of=$(BUILD)/virtio-blk-scratch.img bs=512 seek=2048 conv=notrunc status=none; \
	printf 'STARSTRUCK NTFS FILE MARKER\nRead by the Rust NTFS reader at boot.\n' > $(BUILD)/virtio-blk-ntfs-hello.txt; \
	rm -f $(BUILD)/virtio-blk-ntfs.img; \
	truncate -s $$((3000 * 512)) $(BUILD)/virtio-blk-ntfs.img; \
	mkntfs -q -F -Q -c 4096 -s 512 -p 6144 -H 255 -S 63 -L STARSTRUCK $(BUILD)/virtio-blk-ntfs.img >$(BUILD)/virtio-blk-ntfs-mkntfs.log 2>&1 || { cat $(BUILD)/virtio-blk-ntfs-mkntfs.log; echo "mkntfs could not make the NTFS test volume"; exit 1; }; \
	LC_ALL=C.UTF-8 ntfscp $(BUILD)/virtio-blk-ntfs.img $(BUILD)/virtio-blk-ntfs-hello.txt Starstruck.txt >$(BUILD)/virtio-blk-ntfs-ntfscp.log 2>&1 || { cat $(BUILD)/virtio-blk-ntfs-ntfscp.log; echo "ntfscp could not copy the marker file"; exit 1; }; \
	dd if=$(BUILD)/virtio-blk-ntfs.img of=$(BUILD)/virtio-blk-scratch.img bs=512 seek=6144 conv=notrunc status=none; \
	rm -rf $(BUILD)/virtio-blk-ext4-root; \
	mkdir -p $(BUILD)/virtio-blk-ext4-root/starstruck; \
	printf 'STARSTRUCK EXT4 FILE MARKER\nRead by the Rust ext4 reader at boot.\n' > $(BUILD)/virtio-blk-ext4-root/starstruck/hello.txt; \
	rm -f $(BUILD)/virtio-blk-ext4.img; \
	truncate -s $$((3000 * 512)) $(BUILD)/virtio-blk-ext4.img; \
	mkfs.ext4 -q -F -b 4096 -N 32 -m 0 -O ^has_journal -E root_owner=0:0 -d $(BUILD)/virtio-blk-ext4-root $(BUILD)/virtio-blk-ext4.img; \
	e2fsck -fn $(BUILD)/virtio-blk-ext4.img >$(BUILD)/virtio-blk-ext4-fsck.log 2>&1 || { cat $(BUILD)/virtio-blk-ext4-fsck.log; echo "e2fsck found problems on the ext4 test volume"; exit 1; }; \
	dd if=$(BUILD)/virtio-blk-ext4.img of=$(BUILD)/virtio-blk-scratch.img bs=512 seek=9216 conv=notrunc status=none; \
	sha256sum $(BUILD)/virtio-blk-scratch.img > $(BUILD)/virtio-blk-scratch.img.sha256; \
	rm -f $(BUILD)/virtio-blk-writable.img; \
	truncate -s 4M $(BUILD)/virtio-blk-writable.img; \
	printf 'label: gpt\nfirst-lba: 34\nstart=2048, size=6000, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-fat16"\n' | sfdisk -q $(BUILD)/virtio-blk-writable.img; \
	printf 'STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK' | dd of=$(BUILD)/virtio-blk-writable.img conv=notrunc status=none; \
	mkfs.vfat -F 16 -s 1 -i 53545232 -n STARWRITE --offset 2048 $(BUILD)/virtio-blk-writable.img 3000 >/dev/null; \
	mmd -i $(BUILD)/virtio-blk-writable.img@@$$((2048 * 512)) ::/STARSTRUCK; \
	printf 'STARSTRUCK BOOT WRITE MARKER\nboot count: 1\n' > $(BUILD)/virtio-blk-boot-expected.txt; \
	printf 'STARSTRUCK BOOT WRITE MARKER\nboot count: 2\n' > $(BUILD)/virtio-blk-reboot-expected.txt; \
	set +e; timeout 25s qemu-system-x86_64 -cpu max -machine q35 -m 256 \
		-drive if=pflash,format=raw,readonly=on,file="$$OVMF_CODE" \
		-drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS.fd \
		-drive format=raw,file=$(BUILD)/uefi-esp.img \
		-drive if=none,id=vblk0,format=raw,readonly=on,file=$(BUILD)/virtio-blk-scratch.img \
		-device virtio-blk-pci,drive=vblk0,disable-legacy=on \
		-drive if=none,id=vblk1,format=raw,file=$(BUILD)/virtio-blk-writable.img \
		-device virtio-blk-pci,drive=vblk1,disable-legacy=on \
		-device ich9-intel-hda -device hda-duplex,audiodev=snd0,cad=0 -audiodev wav,id=snd0,path=$(BUILD)/hda-tone.wav \
		-device hda-micro,audiodev=snd1,cad=1 -audiodev none,id=snd1 \
		-fw_cfg name=opt/starstruck/selftest,string=1 \
		-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 \
		-display none -serial none -monitor none -debugcon file:$(BUILD)/uefi-debug.log \
		-global isa-debugcon.iobase=0xe9 -no-reboot -no-shutdown; result=$$?; set -e; \
	if [ "$$result" -ne 124 ]; then cat $(BUILD)/uefi-debug.log; echo "QEMU UEFI run exited unexpectedly: $$result"; exit 1; fi
	@grep -q "STARSTRUCK UEFI: application entered" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: application entered"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: loaded PE image sections parsed" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: loaded PE image sections parsed"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: bounded configuration read successfully" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: bounded configuration read successfully"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: configuration parsed successfully" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: configuration parsed successfully"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: kernel image segments staged successfully" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: kernel image segments staged successfully"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: persistent boot information constructed" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: persistent boot information constructed"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: handoff mappings validated" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: handoff mappings validated"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: page tables constructed and validated" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: page tables constructed and validated"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: kernel stack reserved with guard page" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: kernel stack reserved with guard page"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: boot menu displayed" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: boot menu displayed"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: boot menu lists 2 start entries" $(BUILD)/uefi-debug.log || { echo "Boot menu did not list both starstruck.conf entries (StarstruckOS and Recovery)"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: boot menu drawn with graphics; text zoom [1-3]" $(BUILD)/uefi-debug.log || { echo "Boot menu was not drawn with large graphics text"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: ExitBootServices succeeded" $(BUILD)/uefi-debug.log || { echo "ExitBootServices did not succeed"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: boot signature UNVERIFIED: no boot manifest found; starting anyway because enforcement is off" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: unverified boot warning"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCK UEFI: boot menu timeout; default entry selected" $(BUILD)/uefi-debug.log || { echo "Missing UEFI marker: STARSTRUCK UEFI: boot menu timeout; default entry selected"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: x86_64 entry reached" $(BUILD)/uefi-debug.log || { echo "Kernel entry marker missing"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: live mode off" $(BUILD)/uefi-debug.log || { echo "A normal disk boot must report live mode off"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@if grep -q "live mode on\|live mode requested" $(BUILD)/uefi-debug.log; then echo "A normal disk boot must not start in live mode"; exit 1; fi
	@if grep -q "live mode: memory wipe" $(BUILD)/uefi-debug.log; then echo "A normal disk boot must not reserve the live memory wipe"; exit 1; fi
	@grep -q "STARSTRUCKOS: virtio-blk modern device discovered at" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk modern device discovered"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: read-only PCI scan complete; functions: [0-9]*; virtio: 2; virtio-blk: 2; rejected: 0" $(BUILD)/uefi-debug.log || { echo "Unexpected read-only PCI scan summary"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio controller discovered at [0-9A-F:.]*: INTEL ICH9 HD AUDIO; registers at 0x[0-9A-F]*" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio controller discovered"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio controllers: 1" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio controller count"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio codec 0: vendor 0x1AF4" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio codec read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio output: LINE OUT (codec 0, pin [0-9]*)" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio line out"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio input: LINE IN (codec 0, pin [0-9]*)" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio line in"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio codec 1: vendor 0x1AF4" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: second HD Audio codec read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio output: SPEAKERS (codec 1, pin [0-9]*)" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio speakers"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio input: MICROPHONE (codec 1, pin [0-9]*)" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio microphone"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio started; codecs: 2; outputs: 2; inputs: 2; kept on for volume control" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio start-up"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: QEMU test run: HD Audio boot self-checks on (test tone, microphone check)" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: the test run's self-check switch"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio test tone played: 750 Hz, [0-9]* bytes from converter [0-9]* to pin [0-9]* in [0-9]* ms" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio test tone"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: HD Audio microphone check: recorded [0-9]* bytes from codec 1 pin 5 in [0-9]* ms; recording wiped, microphone off" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: HD Audio microphone check"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: sound menu lists HD Audio jacks: 4" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: sound menu lists the HD Audio jacks"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: sound card volume follows the menu: full 74, half 56, muted 128" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: sound card volume follows the menu"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: sound driver restart works: full 74, half 56, muted 128" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: sound driver restart works"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: sound | INTEL ICH9 HD AUDIO | PCI [0-9A-F:.]* | driver HD AUDIO | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the sound card"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: USB xHCI controller discovered at [0-9A-F:.]*: QEMU XHCI USB CONTROLLER; registers at 0x[0-9A-F]*" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: USB xHCI controller discovered"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: USB xHCI controllers: 1" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: USB xHCI controller count"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: USB controller started: xHCI 1.0; ports 8; devices found 2; keyboards and mice 2; failed 0; RAM 16 KiB" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: USB controller started"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: USB port [0-9]*: keyboard | QEMU USB KEYBOARD | 0627:0001 | [a-z]* speed | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: USB keyboard found"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: USB port [0-9]*: mouse | QEMU USB MOUSE | 0627:0001 | [a-z]* speed | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: USB mouse found"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: usb | QEMU XHCI USB CONTROLLER | PCI [0-9A-F:.]* | driver XHCI | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the USB controller"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: input | QEMU USB KEYBOARD | USB port [0-9]* | driver USB HID | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the USB keyboard"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: input | QEMU USB MOUSE | USB port [0-9]* | driver USB HID | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the USB mouse"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: storage | VIRTIO BLOCK DEVICE | PCI [0-9A-F:.]* | driver VIRTIO-BLK | ready" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the virtio disks"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: bridge | Q35 HOST BRIDGE | PCI 00:00.00 | driver none | no driver" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the host bridge"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: system | PROGRAMMABLE INTERVAL TIMER | built in | driver PIT | running" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the timer"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device: display | BOOT DISPLAY (UEFI GOP) | built in | driver GOP FRAMEBUFFER | " $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list shows the boot display"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: device list: [0-9]* devices; dropped 0" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: device list summary"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: startup sound playing: 240000 frames at 48000 Hz on codec 0 converter [0-9]* from a 64 KiB ring" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: startup sound playing"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: startup sound finished: 240000 frames in [0-9]* ms; underruns: [0-9]*; stream stopped, 68 KiB freed, microphone untouched" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: startup sound finished"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep "STARSTRUCKOS: startup sound finished" $(BUILD)/uefi-debug.log
	@test -s $(BUILD)/hda-tone.wav || { echo "QEMU recorded no sound file"; exit 1; }
	@test "$$(tail -c +45 $(BUILD)/hda-tone.wav | tr -d '\000' | wc -c)" -gt 10000 || { echo "the test tone recording is silent"; exit 1; }
	@od -An -v -t d2 -j 44 -N 32000 $(BUILD)/hda-tone.wav | awk '{ for (i = 1; i <= NF; i++) { v = $$i < 0 ? -$$i : $$i; if (n++ % 2 == 0) l += v; else r += v } } END { print "test tone levels through virtual surround: left " l ", right " r; exit !(r > 0 && l * 10 > r * 13) }' || { echo "the test tone did not come through virtual surround (left should be louder than right)"; exit 1; }
	@test "$$(stat -c %s $(BUILD)/hda-tone.wav)" -gt 900000 || { echo "the startup sound was not recorded: QEMU's sound file holds less than 4.5 seconds after the test tone"; exit 1; }
	@od -An -v -t d2 -j 200000 $(BUILD)/hda-tone.wav | awk '{ for (i = 1; i <= NF; i++) { v = $$i < 0 ? -$$i : $$i; if (v > peak) peak = v } } END { print "startup sound peak level: " peak; exit !(peak > 1000) }' || { echo "the startup sound is silent in QEMU's sound file"; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk sector 0 read; capacity sectors: 12288; scratch signature verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk scratch sector read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk partition table: GPT; partitions: 6; first: LBA 34, sectors 1000; partition marker verified; backup GPT verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk partition scan"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk FAT12 volume on partition 2; read /STARSTRUCK/HELLO.TXT: 64 bytes; file marker verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk FAT read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk ext2 volume on partition 3; read /starstruck/hello.txt: 66 bytes; file marker verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk ext2 read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk exFAT volume on partition 4; read /starstruck/hello.txt: 68 bytes; file marker verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk exFAT read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk NTFS volume on partition 5; read /starstruck.txt: 66 bytes; file marker verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk NTFS read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk ext4 volume on partition 6; read /starstruck/hello.txt: 66 bytes; file marker verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk ext4 read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk sector 0 read; capacity sectors: 8192; writable scratch signature verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk writable scratch sector read"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk scratch sector 40 written, flushed, read back and verified; block layer sectors 41-42 written, flushed and verified; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk scratch write"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@for sector in 40 41 42; do test "$$(dd if=$(BUILD)/virtio-blk-writable.img bs=512 skip=$$sector count=1 status=none | head -c 32)" = "STARSTRUCK VIRTIO-BLK WRITE TEST" || { echo "virtio-blk write did not reach sector $$sector"; exit 1; }; done
	@test "$$(dd if=$(BUILD)/virtio-blk-writable.img bs=512 skip=43 count=1 status=none | tr -d '\000' | wc -c)" -eq 0 || { echo "write spilled past sector 42"; exit 1; }
	@sfdisk -q -V $(BUILD)/virtio-blk-writable.img >/dev/null || { echo "writable scratch partition table damaged"; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk no boot file from an earlier boot" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: no boot file on the fresh writable disk"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk FAT16 volume on partition 1; created /STARSTRUCK/BOOT.TXT with boot count 1: 43 bytes written, flushed and read back; device reset" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: virtio-blk FAT write"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@dd if=$(BUILD)/virtio-blk-writable.img of=$(BUILD)/virtio-blk-writable-fat16.img bs=512 skip=2048 count=6000 status=none
	@fsck.fat -n $(BUILD)/virtio-blk-writable-fat16.img >$(BUILD)/virtio-blk-fsck.log 2>&1 || { echo "fsck.fat found problems on the volume the kernel wrote"; cat $(BUILD)/virtio-blk-fsck.log; exit 1; }
	@LC_ALL=C.UTF-8 mtype -i $(BUILD)/virtio-blk-writable-fat16.img ::/STARSTRUCK/BOOT.TXT > $(BUILD)/virtio-blk-boot-actual.txt || { echo "mtools could not read the file the kernel wrote"; exit 1; }
	@cmp -s $(BUILD)/virtio-blk-boot-expected.txt $(BUILD)/virtio-blk-boot-actual.txt || { echo "file written at boot has the wrong contents"; cat $(BUILD)/virtio-blk-boot-actual.txt; exit 1; }
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_REBOOT.fd; \
	set +e; timeout 15s qemu-system-x86_64 -cpu max -machine q35 -m 256 \
		-drive if=pflash,format=raw,readonly=on,file="$$OVMF_CODE" \
		-drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS_REBOOT.fd \
		-drive format=raw,file=$(BUILD)/uefi-esp.img \
		-drive if=none,id=vblk0,format=raw,readonly=on,file=$(BUILD)/virtio-blk-scratch.img \
		-device virtio-blk-pci,drive=vblk0,disable-legacy=on \
		-drive if=none,id=vblk1,format=raw,file=$(BUILD)/virtio-blk-writable.img \
		-device virtio-blk-pci,drive=vblk1,disable-legacy=on \
		-display none -serial none -monitor none -debugcon file:$(BUILD)/uefi-reboot-debug.log \
		-global isa-debugcon.iobase=0xe9 -no-reboot -no-shutdown; result=$$?; set -e; \
	if [ "$$result" -ne 124 ]; then cat $(BUILD)/uefi-reboot-debug.log; echo "QEMU reboot run exited unexpectedly: $$result"; exit 1; fi
	@grep -q "STARSTRUCKOS: virtio-blk read /STARSTRUCK/BOOT.TXT from an earlier boot; boot count 1; device reset" $(BUILD)/uefi-reboot-debug.log || { echo "Second boot did not read the file the first boot wrote"; cat $(BUILD)/uefi-reboot-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk FAT16 volume on partition 1; replaced /STARSTRUCK/BOOT.TXT with boot count 2: 43 bytes written, flushed and read back; device reset" $(BUILD)/uefi-reboot-debug.log || { echo "Second boot did not replace the boot file"; cat $(BUILD)/uefi-reboot-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: no HD Audio controller found; sound stays off" $(BUILD)/uefi-reboot-debug.log || { echo "Second boot (no sound card) did not report missing audio"; cat $(BUILD)/uefi-reboot-debug.log; exit 1; }
	@dd if=$(BUILD)/virtio-blk-writable.img of=$(BUILD)/virtio-blk-writable-fat16.img bs=512 skip=2048 count=6000 status=none
	@fsck.fat -n $(BUILD)/virtio-blk-writable-fat16.img >$(BUILD)/virtio-blk-fsck.log 2>&1 || { echo "fsck.fat found problems after the second boot"; cat $(BUILD)/virtio-blk-fsck.log; exit 1; }
	@LC_ALL=C.UTF-8 mtype -i $(BUILD)/virtio-blk-writable-fat16.img ::/STARSTRUCK/BOOT.TXT > $(BUILD)/virtio-blk-boot-actual.txt || { echo "mtools could not read the file after the second boot"; exit 1; }
	@cmp -s $(BUILD)/virtio-blk-reboot-expected.txt $(BUILD)/virtio-blk-boot-actual.txt || { echo "file after the second boot has the wrong contents"; cat $(BUILD)/virtio-blk-boot-actual.txt; exit 1; }
	@sha256sum --quiet -c $(BUILD)/virtio-blk-scratch.img.sha256 || { echo "read-only scratch image changed during the second boot"; exit 1; }
	@echo "QEMU reboot persistence test passed."
	@test "$$(head -c 34 $(BUILD)/virtio-blk-scratch.img)" = "STARSTRUCK VIRTIO-BLK SCRATCH DISK" || { echo "read-only scratch image changed"; exit 1; }
	@sha256sum --quiet -c $(BUILD)/virtio-blk-scratch.img.sha256 || { echo "read-only scratch image changed"; exit 1; }
	@grep -q "STARSTRUCKOS: extended processor state initialized" $(BUILD)/uefi-debug.log || { echo "Missing extended processor state initialization marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: bootstrap stack validated; context prepared" $(BUILD)/uefi-debug.log || { echo "Missing bootstrap stack context marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: boot-info v4, frame metadata, and bootstrap stack validated" $(BUILD)/uefi-debug.log || { echo "Missing kernel boot-info v4 and bootstrap stack validation marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: physical allocator invariants and allocate/free test passed" $(BUILD)/uefi-debug.log || { echo "Missing PMM runtime test marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: non-identity virtual page mapped, zeroed, unmapped and freed" $(BUILD)/uefi-debug.log || { echo "Missing non-identity runtime page mapping marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: GOP framebuffer handoff validated" $(BUILD)/uefi-debug.log || { echo "Missing GOP framebuffer handoff marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: first Aero-style framebuffer screen rendered" $(BUILD)/uefi-debug.log || { echo "Missing framebuffer renderer marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: PMM/VMM-backed kernel heap allocate, zero, free and release passed" $(BUILD)/uefi-debug.log || { echo "Missing PMM/VMM-backed heap runtime marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: legacy PIC remapped; IRQ0 timer delivered and acknowledged" $(BUILD)/uefi-debug.log || { echo "Missing PIC/PIT runtime marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: PS/2 keyboard and mouse probes completed" $(BUILD)/uefi-debug.log || { echo "Missing PS/2 controller probe marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: physical allocator initialized; managed pages:" $(BUILD)/uefi-debug.log || { echo "Missing PMM initialization marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: kernel online" $(BUILD)/uefi-debug.log || { echo "Missing kernel-online marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: EXCEPTION vector=3 error=0 rip=0x" $(BUILD)/uefi-debug.log || { echo "Missing vector-3 exception diagnostic"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: TSS loaded; double-fault IST1 stack active" $(BUILD)/uefi-debug.log || { echo "Missing TSS/IST1 activation marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: IST1 synthetic probe passed" $(BUILD)/uefi-debug.log || { echo "Missing IST1 stack-switch test marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: persistent foreground input session started" $(BUILD)/uefi-debug.log || { echo "Missing persistent input-session marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: no user data disk; files and settings last until restart" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: no user data disk"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: no place to save setup; it will show again after a restart" $(BUILD)/uefi-debug.log || { echo "Missing kernel marker: setup with nowhere to save"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: scheduler CR3 and TSS smoke test passed" $(BUILD)/uefi-debug.log || { echo "Missing private address-space CR3/TSS smoke marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: ring3 syscall smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing user-mode syscall write output"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: ring-3 IRETQ and syscall smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing ring-3 entry, yield, exit, or cleanup marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: self-test text cleared from the Terminal" $(BUILD)/uefi-debug.log || { echo "Self-test text was not cleared from the user's Terminal"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: two-program channel smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing two-program channel marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: spawn with handles smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing spawn with handles marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: spawn system call smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing spawn system call marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: timer preemption smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing timer preemption marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: WRAITH launch check smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing WRAITH launch check marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: first program after startup ended with status 90" $(BUILD)/uefi-debug.log || { echo "The first program after startup did not run to its end beside the desktop"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: ring-3 user page-fault containment smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing user page-fault containment marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: ring-3 hardware IRQ0 return and cleanup smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing ring-3 hardware IRQ return marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: user-mode AVX task-state isolation smoke passed" $(BUILD)/uefi-debug.log || { echo "Missing user-mode AVX state isolation marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: desktop event task created with guarded stack" $(BUILD)/uefi-debug.log || { echo "Missing cooperative desktop task marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: cooperative desktop scheduler active" $(BUILD)/uefi-debug.log || { echo "Missing cooperative scheduler activation marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: desktop back buffer ready" $(BUILD)/uefi-debug.log || { echo "Missing desktop back buffer marker"; cat $(BUILD)/uefi-debug.log; exit 1; }
	@echo "QEMU/OVMF UEFI application smoke test passed."
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_REFUSAL.fd; \
	truncate -s 0 $(BUILD)/virtio-blk-refusal-signed.img $(BUILD)/virtio-blk-refusal-plain.img; \
	truncate -s 1M $(BUILD)/virtio-blk-refusal-signed.img $(BUILD)/virtio-blk-refusal-plain.img; \
	printf 'STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK' | dd of=$(BUILD)/virtio-blk-refusal-signed.img conv=notrunc status=none; \
	printf 'NOT A STARSTRUCK SCRATCH DISK' | dd of=$(BUILD)/virtio-blk-refusal-plain.img conv=notrunc status=none; \
	set +e; timeout 15s qemu-system-x86_64 -cpu max -machine q35 -m 256 \
		-drive if=pflash,format=raw,readonly=on,file="$$OVMF_CODE" \
		-drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS_REFUSAL.fd \
		-drive format=raw,file=$(BUILD)/uefi-esp.img \
		-drive if=none,id=vblk0,format=raw,readonly=on,file=$(BUILD)/virtio-blk-refusal-signed.img \
		-device virtio-blk-pci,drive=vblk0,disable-legacy=on \
		-drive if=none,id=vblk1,format=raw,file=$(BUILD)/virtio-blk-refusal-plain.img \
		-device virtio-blk-pci,drive=vblk1,disable-legacy=on \
		-device virtio-gpu-pci \
		-display none -serial none -monitor none -debugcon file:$(BUILD)/uefi-refusal-debug.log \
		-global isa-debugcon.iobase=0xe9 -no-reboot -no-shutdown; result=$$?; set -e; \
	if [ "$$result" -ne 124 ]; then cat $(BUILD)/uefi-refusal-debug.log; echo "QEMU virtio-blk refusal run exited unexpectedly: $$result"; exit 1; fi
	@grep -q "STARSTRUCKOS: read-only PCI scan complete; functions: [0-9]*; virtio: 3; virtio-blk: 2; rejected: 0" $(BUILD)/uefi-refusal-debug.log || { echo "Unexpected PCI scan summary in refusal run"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-gpu modern device discovered at" $(BUILD)/uefi-refusal-debug.log || { echo "Missing kernel marker: virtio-gpu discovered"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-gpu devices: 1" $(BUILD)/uefi-refusal-debug.log || { echo "Missing kernel marker: virtio-gpu count"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -Eq "STARSTRUCKOS: display moved to virtio-gpu at [0-9]+x[0-9]+; GOP framebuffer kept as fallback" $(BUILD)/uefi-refusal-debug.log || { echo "Missing kernel marker: desktop on virtio-gpu"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: GOP framebuffer handoff validated" $(BUILD)/uefi-refusal-debug.log || { echo "GOP framebuffer handoff failed with a virtio-gpu device attached"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@! grep -q "virtio-gpu screen failed" $(BUILD)/uefi-refusal-debug.log || { echo "virtio-gpu screen failed and fell back to GOP"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk scratch write failed; status 3; detail 14" $(BUILD)/uefi-refusal-debug.log || { echo "Signed read-only disk was not refused as read-only"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk FAT write failed; status 3; detail 14" $(BUILD)/uefi-refusal-debug.log || { echo "File write on the signed read-only disk was not refused as read-only"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@grep -q "STARSTRUCKOS: virtio-blk sector 0 read; capacity sectors: 2048; not a scratch disk; left untouched; device reset" $(BUILD)/uefi-refusal-debug.log || { echo "Unsigned disk was not left untouched"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@! grep -Eq "scratch sector [0-9]+ written|bytes written, flushed" $(BUILD)/uefi-refusal-debug.log || { echo "A write succeeded in the refusal run"; cat $(BUILD)/uefi-refusal-debug.log; exit 1; }
	@test "$$(head -c 43 $(BUILD)/virtio-blk-refusal-signed.img)" = "STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK" || { echo "signed read-only image changed"; exit 1; }
	@test "$$(head -c 29 $(BUILD)/virtio-blk-refusal-plain.img)" = "NOT A STARSTRUCK SCRATCH DISK" || { echo "unsigned image changed"; exit 1; }
	@test "$$(tail -c +513 $(BUILD)/virtio-blk-refusal-signed.img | tr -d '\000' | wc -c)" -eq 0 || { echo "signed read-only image changed after sector 0"; exit 1; }
	@test "$$(tail -c +513 $(BUILD)/virtio-blk-refusal-plain.img | tr -d '\000' | wc -c)" -eq 0 || { echo "unsigned image changed after sector 0"; exit 1; }
	@echo "QEMU virtio-blk write refusal test passed."
	@# Saved work survives a restart: boot 1 makes a folder, a file, a note and
	@# a settings change (the disk's sector 0 says TEST SAVE) and saves them to
	@# the user data disk; the host checks the volume and the saved file; boot 2
	@# (TEST REPORT) must load and list them and write nothing. Then the host
	@# makes the disk look like a later save was cut off (dirty volume, a
	@# leaked cluster, a lagging FAT mirror); boot 3 must repair it, load the
	@# same save, keep saving on, and leave a volume fsck.fat finds clean.
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	rm -f $(BUILD)/user-data-test.img; \
	truncate -s 8M $(BUILD)/user-data-test.img; \
	printf 'label: gpt\nfirst-lba: 34\nstart=2048, size=12000, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-user-data"\n' | sfdisk -q $(BUILD)/user-data-test.img; \
	mkfs.vfat -F 16 -s 1 -i 53545233 -n USERDATA --offset 2048 $(BUILD)/user-data-test.img 6000 >/dev/null; \
	printf 'STARSTRUCK USER DATA DISK\nTEST SAVE' | dd of=$(BUILD)/user-data-test.img conv=notrunc status=none; \
	for boot in save report repair; do \
		cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_USER_DATA.fd; \
		set +e; timeout 20s qemu-system-x86_64 -cpu max -machine q35 -m 256 \
			-drive if=pflash,format=raw,readonly=on,file="$$OVMF_CODE" \
			-drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS_USER_DATA.fd \
			-drive format=raw,file=$(BUILD)/uefi-esp.img \
			-drive if=none,id=vblk0,format=raw,file=$(BUILD)/user-data-test.img \
			-device virtio-blk-pci,drive=vblk0,disable-legacy=on \
			-display none -serial none -monitor none -debugcon file:$(BUILD)/uefi-user-data-$$boot.log \
			-global isa-debugcon.iobase=0xe9 -no-reboot -no-shutdown; result=$$?; set -e; \
		if [ "$$result" -ne 124 ]; then cat $(BUILD)/uefi-user-data-$$boot.log; echo "QEMU user data $$boot run exited unexpectedly: $$result"; exit 1; fi; \
		if [ "$$boot" = save ]; then \
			for marker in \
				"STARSTRUCKOS: virtio-blk sector 0 read; capacity sectors: 16384; user data disk signature verified; device reset" \
				"STARSTRUCKOS: user data disk partition 1 (FAT16): nothing saved yet" \
				"STARSTRUCKOS: user data test made a folder, a file, a note and a settings change" \
				"STARSTRUCKOS: user data test saved a setup record and an account name" \
				"STARSTRUCKOS: user data test kept a WRAITH list; other callers refused" \
				"STARSTRUCKOS: user data test read a Downloads notice" \
				"STARSTRUCKOS: user data test quarantined two files and restored one" \
				"STARSTRUCKOS: WRAITH service started; every protection on" \
				"STARSTRUCKOS: WRAITH quarantined /home/Downloads/eicar.com: Test.EICAR" \
				"STARSTRUCKOS: WRAITH store saved: " \
				"STARSTRUCKOS: user data saved to partition 1 (FAT16): first save; " \
				"STARSTRUCKOS: first-boot setup shown; no saved setup record or account yet" \
				"STARSTRUCKOS: setup test finished setup with a test account" \
				"STARSTRUCKOS: first-boot setup saved; it shows only on the first start"; do \
				grep -qF "$$marker" $(BUILD)/uefi-user-data-save.log || { cat $(BUILD)/uefi-user-data-save.log; echo "Missing kernel marker: $$marker"; exit 1; }; \
			done; \
			! grep -q "saving is off" $(BUILD)/uefi-user-data-save.log || { cat $(BUILD)/uefi-user-data-save.log; echo "Saving stopped in the user data save run"; exit 1; }; \
			! grep -q "user data item:\|user data account:\|user data setup record:" $(BUILD)/uefi-user-data-save.log || { echo "File contents or names were logged outside the report run"; exit 1; }; \
			sfdisk -q -V $(BUILD)/user-data-test.img >/dev/null || { echo "user data disk partition table damaged"; exit 1; }; \
			dd if=$(BUILD)/user-data-test.img of=$(BUILD)/user-data-test-fat16.img bs=512 skip=2048 count=12000 status=none; \
			fsck.fat -n $(BUILD)/user-data-test-fat16.img >$(BUILD)/user-data-fsck.log 2>&1 || { cat $(BUILD)/user-data-fsck.log; echo "fsck.fat found problems on the user data volume"; exit 1; }; \
			rm -f $(BUILD)/user-data-saved.bin; LC_ALL=C.UTF-8 mcopy -n -i $(BUILD)/user-data-test-fat16.img ::/STARSTRUCK/USERDATA.BIN $(BUILD)/user-data-saved.bin || { echo "mtools could not read the saved user data"; exit 1; }; \
			python3 -I scripts/check-user-data.py $(BUILD)/user-data-saved.bin > $(BUILD)/user-data-saved.txt || exit 1; \
			for line in "/home/Projects folder" "/home/Projects/plan.txt file: Plan: keep my work" \
				"/note1.txt file: Hello from before the restart" "settings: privacy 0 1 " \
				"setup: slot B sequence 1 state 3 schema 1" "setup: slot A sequence 2 state 3 schema 1" \
				"account: user tester; display Test User" \
				"/home/Projects/fetched.txt file: From the web!" "changes 2 from outside" \
				"/home/Downloads/tool.exe file: MZ test"; do \
				grep -qF "$$line" $(BUILD)/user-data-saved.txt || { cat $(BUILD)/user-data-saved.txt; echo "Saved user data is missing: $$line"; exit 1; }; \
			done; \
			rm -f $(BUILD)/wraith-store-saved.bin; LC_ALL=C.UTF-8 mcopy -n -i $(BUILD)/user-data-test-fat16.img ::/STARSTRUCK/WRAITH.BIN $(BUILD)/wraith-store-saved.bin || { echo "mtools could not read the WRAITH store"; exit 1; }; \
			python3 -I scripts/check-wraith-store.py $(BUILD)/wraith-store-saved.bin > $(BUILD)/wraith-store-saved.txt || exit 1; \
			grep -qxF "list 1: 2a00000000000001" $(BUILD)/wraith-store-saved.txt || { cat $(BUILD)/wraith-store-saved.txt; echo "WRAITH store is missing its list"; exit 1; }; \
			grep -qxF "item 1: /home/Downloads/bad.exe; 4 bytes; from outside; record 4 bytes; contents EVIL" $(BUILD)/wraith-store-saved.txt || { cat $(BUILD)/wraith-store-saved.txt; echo "WRAITH store is missing its quarantined file"; exit 1; }; \
			! grep -q "worse.exe" $(BUILD)/wraith-store-saved.txt || { cat $(BUILD)/wraith-store-saved.txt; echo "A restored file is still in quarantine"; exit 1; }; \
			! grep -q "bad.exe" $(BUILD)/user-data-saved.txt || { cat $(BUILD)/user-data-saved.txt; echo "A quarantined file is still in Files"; exit 1; }; \
			grep -qF "/home/Downloads/eicar.com; 68 bytes; from outside; record 512 bytes" $(BUILD)/wraith-store-saved.txt || { cat $(BUILD)/wraith-store-saved.txt; echo "WRAITH did not quarantine the test download"; exit 1; }; \
			! grep -q "eicar.com" $(BUILD)/user-data-saved.txt || { cat $(BUILD)/user-data-saved.txt; echo "The test download WRAITH caught is still in Files"; exit 1; }; \
			printf 'STARSTRUCK USER DATA DISK\nTEST REPORT' | dd of=$(BUILD)/user-data-test.img conv=notrunc status=none; \
			sha256sum $(BUILD)/user-data-test.img > $(BUILD)/user-data-test.img.sha256; \
		elif [ "$$boot" = report ]; then \
			for marker in \
				"STARSTRUCKOS: user data loaded from partition 1 (FAT16): " \
				"STARSTRUCKOS: user data item: /home/Projects folder" \
				"STARSTRUCKOS: user data item: /home/Projects/plan.txt file: Plan: keep my work" \
				"STARSTRUCKOS: user data item: /home/Projects/fetched.txt file: From the web! (changes 2, from outside)" \
				"STARSTRUCKOS: user data item: /home/Downloads/tool.exe file: MZ test (changes 1, from outside)" \
				"STARSTRUCKOS: user data item: /home/Downloads/worse.exe file: WORSE (changes 1, from outside)" \
				"STARSTRUCKOS: WRAITH quarantine item 1: /home/Downloads/bad.exe; 4 bytes; from outside" \
				"STARSTRUCKOS: user data item: /note1.txt file: Hello from before the restart" \
				"STARSTRUCKOS: user data settings: privacy 0 1 " \
				"STARSTRUCKOS: user data setup record: slot B 53535355010020000100000000000000030000000100000000000000d062f74d" \
				"STARSTRUCKOS: user data account: user tester; display Test User" \
				"STARSTRUCKOS: WRAITH store list 1: 2a00000000000001"; do \
				grep -qF "$$marker" $(BUILD)/uefi-user-data-report.log || { cat $(BUILD)/uefi-user-data-report.log; echo "Missing kernel marker after restart: $$marker"; exit 1; }; \
			done; \
			grep -qF "STARSTRUCKOS: first-boot setup already finished; saved account name loaded" $(BUILD)/uefi-user-data-report.log || { cat $(BUILD)/uefi-user-data-report.log; echo "Setup was not skipped after a restart"; exit 1; }; \
			! grep -q "first-boot setup shown" $(BUILD)/uefi-user-data-report.log || { cat $(BUILD)/uefi-user-data-report.log; echo "First-boot setup showed again after it was finished and saved"; exit 1; }; \
			! grep -q "user data saved\|saving is off" $(BUILD)/uefi-user-data-report.log || { cat $(BUILD)/uefi-user-data-report.log; echo "The restart with no changes saved or stopped saving"; exit 1; }; \
			sha256sum --quiet -c $(BUILD)/user-data-test.img.sha256 || { echo "user data disk changed during a restart with no changes"; exit 1; }; \
			python3 -I scripts/damage-user-data.py $(BUILD)/user-data-test.img 2048 >/dev/null || exit 1; \
		else \
			for marker in \
				"STARSTRUCKOS: user data disk recovered after a cut-off save: freed 1 clusters; fixed 1 FAT sectors; last full save kept" \
				"STARSTRUCKOS: user data loaded from partition 1 (FAT16): " \
				"STARSTRUCKOS: user data item: /home/Projects/plan.txt file: Plan: keep my work" \
				"STARSTRUCKOS: user data item: /home/Projects/fetched.txt file: From the web! (changes 2, from outside)" \
				"STARSTRUCKOS: user data item: /home/Downloads/tool.exe file: MZ test (changes 1, from outside)" \
				"STARSTRUCKOS: user data item: /home/Downloads/worse.exe file: WORSE (changes 1, from outside)" \
				"STARSTRUCKOS: WRAITH quarantine item 1: /home/Downloads/bad.exe; 4 bytes; from outside" \
				"STARSTRUCKOS: user data item: /note1.txt file: Hello from before the restart" \
				"STARSTRUCKOS: user data settings: privacy 0 1 " \
				"STARSTRUCKOS: user data setup record: slot B 53535355010020000100000000000000030000000100000000000000d062f74d" \
				"STARSTRUCKOS: user data account: user tester; display Test User" \
				"STARSTRUCKOS: WRAITH store list 1: 2a00000000000001"; do \
				grep -qF "$$marker" $(BUILD)/uefi-user-data-repair.log || { cat $(BUILD)/uefi-user-data-repair.log; echo "Missing kernel marker after a cut-off save: $$marker"; exit 1; }; \
			done; \
			grep -qF "STARSTRUCKOS: first-boot setup already finished; saved account name loaded" $(BUILD)/uefi-user-data-repair.log || { cat $(BUILD)/uefi-user-data-repair.log; echo "Setup was not skipped after a repaired save"; exit 1; }; \
			! grep -q "saving is off\|user data check failed" $(BUILD)/uefi-user-data-repair.log || { cat $(BUILD)/uefi-user-data-repair.log; echo "Saving stayed off after the repair"; exit 1; }; \
			dd if=$(BUILD)/user-data-test.img of=$(BUILD)/user-data-test-fat16.img bs=512 skip=2048 count=12000 status=none; \
			fsck.fat -n $(BUILD)/user-data-test-fat16.img >$(BUILD)/user-data-fsck.log 2>&1 || { cat $(BUILD)/user-data-fsck.log; echo "fsck.fat found problems after the repair"; exit 1; }; \
			rm -f $(BUILD)/user-data-repaired.bin; LC_ALL=C.UTF-8 mcopy -n -i $(BUILD)/user-data-test-fat16.img ::/STARSTRUCK/USERDATA.BIN $(BUILD)/user-data-repaired.bin || { echo "mtools could not read the user data after the repair"; exit 1; }; \
			cmp -s $(BUILD)/user-data-saved.bin $(BUILD)/user-data-repaired.bin || { echo "The repair changed the saved user data"; exit 1; }; \
			rm -f $(BUILD)/wraith-store-repaired.bin; LC_ALL=C.UTF-8 mcopy -n -i $(BUILD)/user-data-test-fat16.img ::/STARSTRUCK/WRAITH.BIN $(BUILD)/wraith-store-repaired.bin || { echo "mtools could not read the WRAITH store after the repair"; exit 1; }; \
			cmp -s $(BUILD)/wraith-store-saved.bin $(BUILD)/wraith-store-repaired.bin || { echo "The repair changed the WRAITH store"; exit 1; }; \
		fi; \
	done
	@echo "QEMU user data restart test passed."
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	printf 'version=1\ndefault=normal\ntimeout=0\n' > $(BUILD)/keyboard-test.conf; \
	mcopy -o -i $(BUILD)/uefi-esp.img $(BUILD)/keyboard-test.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_KEYBOARD.fd; \
	python3 scripts/test-uefi-keyboard.py --ovmf-code "$$OVMF_CODE" \
		--ovmf-vars $(BUILD)/OVMF_VARS_KEYBOARD.fd --esp $(BUILD)/uefi-esp.img \
		--debug-log $(BUILD)/uefi-keyboard-debug.log
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	mcopy -o -i $(BUILD)/uefi-esp.img boot/uefi/starstruck.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_KEYBOARD.fd; \
	python3 scripts/test-uefi-keyboard.py --scenario recovery --ovmf-code "$$OVMF_CODE" \
		--ovmf-vars $(BUILD)/OVMF_VARS_KEYBOARD.fd --esp $(BUILD)/uefi-esp.img \
		--debug-log $(BUILD)/uefi-keyboard-recovery-debug.log
	@OVMF_CODE="$$(cat $(BUILD)/OVMF_CODE_PATH)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	mcopy -o -i $(BUILD)/uefi-esp.img boot/uefi/starstruck.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	cp $(BUILD)/OVMF_VARS.fd $(BUILD)/OVMF_VARS_USB.fd; \
	python3 -I scripts/test-uefi-usb-input.py --ovmf-code "$$OVMF_CODE" \
		--ovmf-vars $(BUILD)/OVMF_VARS_USB.fd --esp $(BUILD)/uefi-esp.img \
		--debug-log $(BUILD)/uefi-usb-debug.log

# Run the desktop in QEMU with a disk for saved work. The disk image
# ($(USER_DATA_IMG), outside build/ so `make clean` keeps it) is made the first
# time and reused after that, so files, notes and settings made in one run are
# there in the next. Delete it to start fresh. QEMU only.
USER_DATA_IMG ?= starstruck-user-data.img
.PHONY: run-uefi
run-uefi: uefi-app $(BUILD)/uefi-test-kernel.elf
	@command -v mkfs.vfat >/dev/null
	@command -v mcopy >/dev/null
	@command -v sfdisk >/dev/null
	@OVMF_CODE="$$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_CODE_4M.fd' -o -name 'OVMF_CODE.fd' \) | sort | head -n 1)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	OVMF_VARS=""; \
	case "$$OVMF_CODE" in *4M*) OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS_4M.fd' | sort | head -n 1)" ;; esac; \
	if [ -z "$$OVMF_VARS" ]; then OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS.fd' | sort | head -n 1)"; fi; \
	if [ -z "$$OVMF_VARS" ]; then echo "OVMF variables image not found"; exit 1; fi; \
	cp "$$OVMF_VARS" $(BUILD)/OVMF_VARS_RUN.fd; \
	rm -f $(BUILD)/uefi-run-esp.img; \
	truncate -s 64M $(BUILD)/uefi-run-esp.img; \
	mkfs.vfat $(BUILD)/uefi-run-esp.img >/dev/null; \
	mmd -i $(BUILD)/uefi-run-esp.img ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK; \
	mcopy -i $(BUILD)/uefi-run-esp.img $(BUILD)/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI; \
	mcopy -i $(BUILD)/uefi-run-esp.img boot/uefi/starstruck.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	mcopy -i $(BUILD)/uefi-run-esp.img $(BUILD)/uefi-test-kernel.elf ::/EFI/STARSTRUCK/kernel.elf; \
	if [ ! -e "$(USER_DATA_IMG)" ]; then \
		truncate -s 16M "$(USER_DATA_IMG)"; \
		printf 'label: gpt\nfirst-lba: 34\nstart=2048, size=30000, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="starstruck-user-data"\n' | sfdisk -q "$(USER_DATA_IMG)"; \
		mkfs.vfat -F 16 -s 1 -n USERDATA --offset 2048 "$(USER_DATA_IMG)" 15000 >/dev/null; \
		printf 'STARSTRUCK USER DATA DISK' | dd of="$(USER_DATA_IMG)" conv=notrunc status=none; \
		echo "Made $(USER_DATA_IMG) for saved work; it is kept between runs."; \
	fi; \
	qemu-system-x86_64 -cpu max -machine q35 -m 512 \
		-drive if=pflash,format=raw,readonly=on,file="$$OVMF_CODE" \
		-drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS_RUN.fd \
		-drive format=raw,file=$(BUILD)/uefi-run-esp.img \
		-drive if=none,id=userdata,format=raw,file="$(USER_DATA_IMG)" \
		-device virtio-blk-pci,drive=userdata,disable-legacy=on \
		-debugcon file:$(BUILD)/uefi-run-debug.log -global isa-debugcon.iobase=0xe9

# Low-end performance budget: boot on the Celeron-class reference machine
# described in scripts/perf-budget.json (no AVX, 2 cores, 2 GiB) under QEMU
# -icount and fail if idle RAM or boot time goes over budget. Kept separate
# from test-uefi, which needs '-cpu max' for its AVX isolation smoke.
# See docs/architecture/performance-budget.md.
test-perf-budget: uefi-app $(BUILD)/uefi-test-kernel.elf
	@command -v mkfs.vfat >/dev/null
	@command -v mcopy >/dev/null
	@OVMF_CODE="$$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_CODE_4M.fd' -o -name 'OVMF_CODE.fd' \) | sort | head -n 1)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	OVMF_VARS=""; \
	case "$$OVMF_CODE" in *4M*) OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS_4M.fd' | sort | head -n 1)" ;; esac; \
	if [ -z "$$OVMF_VARS" ]; then OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS.fd' | sort | head -n 1)"; fi; \
	if [ -z "$$OVMF_VARS" ]; then echo "OVMF variables image not found"; exit 1; fi; \
	MENU_TIMEOUT="$$(python3 -c 'import json; print(int(json.load(open("scripts/perf-budget.json"))["machine"]["boot_menu_timeout_seconds"]))')"; \
	sed "s/^timeout=.*/timeout=$$MENU_TIMEOUT/" boot/uefi/starstruck.conf > $(BUILD)/perf-budget.conf; \
	truncate -s 0 $(BUILD)/perf-budget-esp.img; \
	truncate -s 64M $(BUILD)/perf-budget-esp.img; \
	mkfs.vfat $(BUILD)/perf-budget-esp.img >/dev/null; \
	mmd -i $(BUILD)/perf-budget-esp.img ::/EFI ::/EFI/BOOT ::/EFI/STARSTRUCK; \
	mcopy -i $(BUILD)/perf-budget-esp.img $(BUILD)/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI; \
	mcopy -i $(BUILD)/perf-budget-esp.img $(BUILD)/perf-budget.conf ::/EFI/STARSTRUCK/starstruck.conf; \
	mcopy -i $(BUILD)/perf-budget-esp.img $(BUILD)/uefi-test-kernel.elf ::/EFI/STARSTRUCK/kernel.elf; \
	python3 scripts/perf-budget.py --ovmf-code "$$OVMF_CODE" --ovmf-vars "$$OVMF_VARS" \
		--esp $(BUILD)/perf-budget-esp.img --budget scripts/perf-budget.json \
		--log-dir $(BUILD)/perf-budget

audio-assets:
	./scripts/build-audio.sh

test-audio: audio-assets
	./scripts/test-audio.sh

install-audio: audio-assets
	./scripts/install-audio.sh

clean:
	rm -rf $(BUILD)

test-pci: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/pci.c kernel/tests/pci_test.c -o $(BUILD)/pci_test
	$(BUILD)/pci_test
	$(CC) -std=c11 -Wall -Wextra -Werror -Ikernel/x86_64 \
		kernel/x86_64/pci.c kernel/x86_64/pci_native.c \
		kernel/tests/pci_native_test.c -o $(BUILD)/pci_native_test
	$(BUILD)/pci_native_test

# Fyxa, the mascot (docs/brand/FYXA.md): sprite drawing and its art tables,
# plus host tests, added to `test` with their own rule line.
$(BUILD)/kernel64-mascot.o: kernel/x86_64/mascot.c kernel/x86_64/mascot.h kernel/x86_64/renderer2d.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

$(BUILD)/kernel64-mascot-art.o: kernel/x86_64/mascot_art.c kernel/x86_64/mascot.h | $(BUILD)
	$(CC) $(KERNEL64_CFLAGS) -Ikernel/x86_64 -Iboot/include -Iboot/uefi -c $< -o $@

.PHONY: test-x64-mascot
test: test-x64-mascot
test-x64-mascot: | $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Ikernel/x86_64 -Iboot/include -Iboot/uefi \
		kernel/x86_64/mascot.c kernel/x86_64/mascot_art.c kernel/x86_64/renderer2d.c \
		kernel/x86_64/desktop_layout.c kernel/x86_64/explorer_paging.c kernel/x86_64/terminal_output.c \
		boot/uefi/framebuffer.c kernel/tests/mascot_test.c -o $(BUILD)/x64_mascot_test
	$(BUILD)/x64_mascot_test

# Live disc image: one hybrid .iso that starts in UEFI mode from a DVD-R or
# from a USB stick written with dd. Live mode only for now; the installer
# entry in its boot menu is a placeholder. See docs/architecture/live-image.md.
#
# A signed release (docs/security/LIVE_DISC_SIGNING.md) first runs
# scripts/sign-live-boot.sh on build/uefi-test-kernel.elf and the loader,
# then: make iso LIVE_SIGNED_DIR=<its --out folder>
#                LIVE_SECURE_BOOT_CERT=<the PUBLIC Secure Boot certificate>
# which builds build/starstruckos-live-signed.iso with the signed loader,
# EFI/STARSTRUCK/boot.manifest and EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer.
# Without them, make iso builds the unsigned disc as before.
LIVE_SIGNED_DIR ?=
LIVE_SECURE_BOOT_CERT ?=
ISO := $(if $(LIVE_SIGNED_DIR),$(BUILD)/starstruckos-live-signed.iso,$(BUILD)/starstruckos-live.iso)
ISO_LOADER := $(if $(LIVE_SIGNED_DIR),$(LIVE_SIGNED_DIR)/BOOTX64.EFI,$(BUILD)/BOOTX64.EFI)
ISO_SIGN_ARGS := $(if $(LIVE_SIGNED_DIR),--manifest $(LIVE_SIGNED_DIR)/boot.manifest) \
                 $(if $(LIVE_SECURE_BOOT_CERT),--secure-boot-cert $(LIVE_SECURE_BOOT_CERT))

.PHONY: iso test-iso test-iso-secure-boot
iso: $(ISO)

$(ISO): $(ISO_LOADER) $(BUILD)/uefi-test-kernel.elf boot/live/starstruck-live.conf boot/live/README.TXT scripts/build-iso.sh
	sh scripts/build-iso.sh $(ISO_SIGN_ARGS) $(ISO_LOADER) boot/live/starstruck-live.conf \
		$(BUILD)/uefi-test-kernel.elf boot/live/README.TXT $@ $(BUILD)/iso-work

# The live disc built signed, started with Secure Boot on as a DVD and as a
# USB stick. Uses the loader and manifest that test-live-secure-boot signed
# with throwaway keys and the OVMF test ("snakeoil") certificate, and checks
# that the manifest and certificate are on the image and the signing keys
# are not. This image is for the test only and is never published.
LIVE_SB_CERT := /usr/share/ovmf/PkKek-1-snakeoil.pem
LIVE_SB_ISO := $(BUILD)/starstruckos-live-sb-test.iso
test-iso-secure-boot: test-live-secure-boot boot/live/starstruck-live.conf boot/live/README.TXT scripts/build-iso.sh
	sh scripts/build-iso.sh --manifest $(LIVE_SB_TEST)/signed/boot.manifest \
		--secure-boot-cert $(LIVE_SB_CERT) $(LIVE_SB_TEST)/signed/BOOTX64.EFI \
		boot/live/starstruck-live.conf $(BUILD)/uefi-test-kernel.elf boot/live/README.TXT \
		$(LIVE_SB_ISO) $(BUILD)/iso-sb-work
	openssl x509 -in $(LIVE_SB_CERT) -outform DER -out $(LIVE_SB_TEST)/certificate.der
	python3 -I scripts/test-iso-boot.py --secure-boot --iso $(LIVE_SB_ISO) \
		--ovmf-code /usr/share/OVMF/OVMF_CODE_4M.secboot.fd \
		--ovmf-vars /usr/share/OVMF/OVMF_VARS_4M.snakeoil.fd \
		--log-dir $(BUILD)/live-iso-secure-boot \
		--expect-file $(LIVE_SB_TEST)/signed/boot.manifest \
		--expect-file $(LIVE_SB_TEST)/signed/BOOTX64.EFI \
		--expect-file $(LIVE_SB_TEST)/certificate.der \
		--forbid-file $(LIVE_SB_TEST)/release.key \
		--forbid-file $(LIVE_SB_TEST)/secure-boot-test.key

# Boots the ISO under OVMF as a DVD drive and as a USB stick, with no other
# disks, and checks it reaches the idle desktop without changing the image.
test-iso: $(ISO)
	@OVMF_CODE="$$(find /usr/share/OVMF -maxdepth 1 -type f \( -name 'OVMF_CODE_4M.fd' -o -name 'OVMF_CODE.fd' \) | sort | head -n 1)"; \
	if [ -z "$$OVMF_CODE" ]; then echo "OVMF code image not found"; exit 1; fi; \
	OVMF_VARS=""; \
	case "$$OVMF_CODE" in *4M*) OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS_4M.fd' | sort | head -n 1)" ;; esac; \
	if [ -z "$$OVMF_VARS" ]; then OVMF_VARS="$$(find /usr/share/OVMF -maxdepth 1 -type f -name 'OVMF_VARS.fd' | sort | head -n 1)"; fi; \
	if [ -z "$$OVMF_VARS" ]; then echo "OVMF variables image not found"; exit 1; fi; \
	python3 -I scripts/test-iso-boot.py --iso $(ISO) --ovmf-code "$$OVMF_CODE" \
		--ovmf-vars "$$OVMF_VARS" --log-dir $(BUILD)/live-iso
