#ifndef STARSTRUCK_X86_64_STORAGE_LIVE_H
#define STARSTRUCK_X86_64_STORAGE_LIVE_H

/*
 * Live mode for storage (docs/architecture/live-image.md, stage L3).
 * Implemented in rust/kernel/src/storage/live.rs.
 *
 * The kernel calls this once at boot, right after it decides the system
 * was started in live mode (live_mode.h) and before any driver starts.
 * From then on the Rust block layer and the virtio-blk driver refuse every
 * disk write and flush, and each C call that would write returns
 * STARSTRUCK_VIRTIO_BLK_LIVE_MODE before it starts the device. It only
 * turns writes off; nothing turns them back on.
 */
void starstruck_rust_storage_enter_live_mode(void);

/*
 * Any virtio-blk call that would write (scratch write check, file write,
 * user data save or repair): refused because the system runs in live mode.
 * The device was not started, so nothing was written; the detail is 0.
 */
#define STARSTRUCK_VIRTIO_BLK_LIVE_MODE 13U

#endif
