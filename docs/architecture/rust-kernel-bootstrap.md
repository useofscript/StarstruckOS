# Rust kernel bootstrap

## Scope

The `rust/kernel` crate is the first freestanding Rust kernel artifact for StarstruckOS. It targets `x86_64-unknown-none`, uses `no_std`, has no third-party dependencies, and builds with the pinned Rust 1.100.1 toolchain.

The artifact is intentionally isolated from the current boot path. Its `_start` symbol and exported `starstruck_rust_kernel_entry` C ABI symbol are build and interface foundations only. The existing bootloader does not load or call this Rust image, and the current C kernel remains the active booted kernel.

## Build

From the repository root:

```sh
rustup toolchain install 1.100.1 --profile minimal --component rustfmt --component clippy --target x86_64-unknown-none
cargo +1.100.1 fmt --manifest-path rust/Cargo.toml --all -- --check
cargo +1.100.1 clippy --manifest-path rust/Cargo.toml --locked --target x86_64-unknown-none --release -- -D warnings
cargo +1.100.1 build --manifest-path rust/Cargo.toml --locked --target x86_64-unknown-none --release
```

The build output is an ELF kernel artifact under `rust/target/x86_64-unknown-none/release/`. It is not yet a bootable replacement for the existing kernel image.

## Constraints

- No standard library, operating-system runtime, allocator, external crate, or host services.
- No heap allocation or global constructors.
- No floating-point or SIMD instructions.
- No red zone; static relocation model.
- Panic aborts into a terminal `cli; hlt` loop.
- Unsafe code is limited to the explicit architecture halt instruction.
- The exported C ABI entry is intentionally inert until the boot handoff contract is designed and validated.

## Next integration requirements

Before this entry can become part of the real boot path:

1. Define and version the Rust/C boot-information ABI.
2. Establish the stack, page tables, GDT, IDT, and CPU feature state required by the entry contract.
3. Add a controlled linker integration without replacing the working C kernel prematurely.
4. Add QEMU/OVMF boot tests that require an explicit Rust-entry success marker.
5. Migrate one leaf subsystem at a time, retaining behavioral parity tests and performance measurements.

Do not jump from the current C bootloader directly to this stub. The entry currently halts by design and does not initialize a usable operating system.
