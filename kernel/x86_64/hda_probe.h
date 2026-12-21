#ifndef STARSTRUCK_X64_HDA_PROBE_H
#define STARSTRUCK_X64_HDA_PROBE_H

#include <stdint.h>

/*
 * Intel HD Audio, implemented in Rust (docs/architecture/audio.md).
 *
 * Step 2, discovery (rust/kernel/src/drivers/hda.rs): read-only, configuration
 * space is only read.
 *
 * Step 3, start-up (rust/kernel/src/drivers/hda_controller.rs and
 * hda_codec.rs): the controller leaves reset, every codec is asked what jacks
 * it has (only "get" commands, so nothing changes and nothing plays), and the
 * controller goes back into reset.
 */

#define STARSTRUCK_HDA_PROBE_NOT_HDA 0U
#define STARSTRUCK_HDA_PROBE_OK 1U
#define STARSTRUCK_HDA_PROBE_UNUSABLE 2U
#define STARSTRUCK_HDA_PROBE_BAD_ARGUMENT 3U

#define STARSTRUCK_HDA_ERROR_NONE 0U
#define STARSTRUCK_HDA_ERROR_CONFIG_READ 1U
#define STARSTRUCK_HDA_ERROR_BAR_UNASSIGNED 2U
#define STARSTRUCK_HDA_ERROR_BAR_NOT_MEMORY 3U
#define STARSTRUCK_HDA_ERROR_BAR_MISALIGNED 4U

#define STARSTRUCK_HDA_NAME_MAX 32U

struct starstruck_hda_probe_result {
    /* Physical address of the 16 KiB register window; 0 when unusable. */
    uint64_t register_base;
    uint32_t bar_is_64bit;
    uint32_t error;
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_HDA_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_hda_probe_result) == 48, "HD Audio probe ABI");

typedef int (*starstruck_hda_config_read)(void *context, uint8_t offset, uint32_t *value);

/* Writes `output` only when the function is an HD Audio controller. */
uint32_t starstruck_rust_hda_pci_probe(
    uint8_t class_code,
    uint8_t subclass,
    uint16_t vendor_id,
    uint16_t device_id,
    starstruck_hda_config_read read,
    void *context,
    struct starstruck_hda_probe_result *output);

/* Start-up status (struct starstruck_hda_report.status). */
#define STARSTRUCK_HDA_START_OK 0U
#define STARSTRUCK_HDA_START_BAD_ARGUMENT 1U
#define STARSTRUCK_HDA_START_RESET_STUCK 2U
#define STARSTRUCK_HDA_START_RINGS_UNSUPPORTED 3U
#define STARSTRUCK_HDA_START_RINGS_STUCK 4U
/* The command rings or the stream did not stop: both pages must stay out of use. */
#define STARSTRUCK_HDA_START_STOP_FAILED 5U

/* struct starstruck_hda_mmio.options: play the test tone (QEMU's virtual codec only). */
#define STARSTRUCK_HDA_OPTION_TEST_TONE 1U
/*
 * ... and leave the first output of QEMU's virtual codec on, muted, with the
 * controller out of reset, so the volume slider can set it. A real sound
 * card still goes back into reset.
 */
#define STARSTRUCK_HDA_OPTION_KEEP_ON 2U
/*
 * ... and record a tenth of a second from the first microphone (or other
 * input) of QEMU's virtual codec, then wipe the sample page and switch the
 * input off again. A real sound card's microphone stays off.
 */
#define STARSTRUCK_HDA_OPTION_MIC_CHECK 4U

/*
 * 1 only when the automated QEMU test run asked for the boot self-checks
 * (QEMU's -fw_cfg name=opt/starstruck/selftest,string=1). Then, and only
 * then, boot plays the test tone and runs the microphone check. A normal
 * boot never opens the microphone. Always 0 on real hardware
 * (rust/kernel/src/drivers/qemu_fw_cfg.rs).
 */
int starstruck_rust_qemu_self_test_requested(void);

/* Whether an output was kept on (struct starstruck_hda_report.live.status). */
#define STARSTRUCK_HDA_LIVE_NOT_ASKED 0U
#define STARSTRUCK_HDA_LIVE_ON 1U
#define STARSTRUCK_HDA_LIVE_SKIPPED_REAL_HARDWARE 2U
#define STARSTRUCK_HDA_LIVE_NO_OUTPUT 3U
#define STARSTRUCK_HDA_LIVE_NO_AMP 4U
#define STARSTRUCK_HDA_LIVE_CODEC_FAILED 5U

/* What happened to the test tone (struct starstruck_hda_report.tone_status). */
#define STARSTRUCK_HDA_TONE_NOT_ASKED 0U
#define STARSTRUCK_HDA_TONE_PLAYED 1U
/* No virtual codec: real sound cards stay silent at start-up. */
#define STARSTRUCK_HDA_TONE_SKIPPED_REAL_HARDWARE 2U
#define STARSTRUCK_HDA_TONE_NO_OUTPUT 3U
#define STARSTRUCK_HDA_TONE_NO_STREAM 4U
#define STARSTRUCK_HDA_TONE_CODEC_FAILED 5U
#define STARSTRUCK_HDA_TONE_STREAM_STUCK 6U
#define STARSTRUCK_HDA_TONE_TOO_SLOW 7U
#define STARSTRUCK_HDA_TONE_NO_SAMPLE_PAGE 8U
#define STARSTRUCK_HDA_TONE_NO_CLOCK 9U
#define STARSTRUCK_HDA_TONE_HZ 750U

/* What the microphone check did (struct starstruck_hda_report.mic.status). */
#define STARSTRUCK_HDA_MIC_NOT_ASKED 0U
#define STARSTRUCK_HDA_MIC_RECORDED 1U
#define STARSTRUCK_HDA_MIC_SKIPPED_REAL_HARDWARE 2U
#define STARSTRUCK_HDA_MIC_NO_INPUT 3U
#define STARSTRUCK_HDA_MIC_NO_STREAM 4U
#define STARSTRUCK_HDA_MIC_CODEC_FAILED 5U
#define STARSTRUCK_HDA_MIC_STREAM_STUCK 6U
#define STARSTRUCK_HDA_MIC_TOO_SLOW 7U
#define STARSTRUCK_HDA_MIC_NO_SAMPLE_PAGE 8U
#define STARSTRUCK_HDA_MIC_NO_CLOCK 9U

/* Jack direction, as the audio engine counts them. */
#define STARSTRUCK_HDA_OUTPUT 0U
#define STARSTRUCK_HDA_INPUT 1U

#define STARSTRUCK_HDA_MAX_ENDPOINTS 8U
#define STARSTRUCK_HDA_ENDPOINT_NAME_MAX 16U

struct starstruck_hda_endpoint {
    uint8_t codec;
    uint8_t node;
    uint8_t direction;
    /* One of the audio menu's STARSTRUCK_AUDIO_KIND_* values. */
    uint8_t kind;
    uint8_t channels;
    uint8_t reserved[3];
    uint32_t config_default;
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_HDA_ENDPOINT_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_hda_endpoint) == 28, "HD Audio endpoint ABI");

/* The amp the volume slider moves. */
struct starstruck_hda_volume_amp {
    uint8_t codec;
    uint8_t node;
    /* The step that means 0 dB, and the highest step. */
    uint8_t zero_db_step;
    uint8_t steps;
    /* One step, in quarter decibels. */
    uint8_t step_quarter_db;
    uint8_t can_mute;
};

_Static_assert(sizeof(struct starstruck_hda_volume_amp) == 6, "HD Audio volume amp ABI");

struct starstruck_hda_live_output {
    /* One of the STARSTRUCK_HDA_LIVE_* values. */
    uint32_t status;
    uint8_t pin;
    uint8_t converter;
    uint8_t reserved[2];
    struct starstruck_hda_volume_amp amp;
    uint8_t amp_reserved[2];
};

_Static_assert(sizeof(struct starstruck_hda_live_output) == 16, "HD Audio live output ABI");

/* The microphone check (STARSTRUCK_HDA_OPTION_MIC_CHECK). */
struct starstruck_hda_mic_check {
    /* One of the STARSTRUCK_HDA_MIC_* values. */
    uint32_t status;
    /* Bytes the stream brought in, and how long it took. */
    uint32_t bytes;
    uint32_t ms;
    /* The jack and the converter it went through. */
    uint8_t codec;
    uint8_t pin;
    uint8_t converter;
    /* 1 when the sample page was wiped afterwards. */
    uint8_t wiped;
};

_Static_assert(sizeof(struct starstruck_hda_mic_check) == 16, "HD Audio microphone check ABI");

struct starstruck_hda_report {
    uint32_t status;
    /* Codecs that stopped answering while being read. */
    uint32_t codecs_failed;
    uint8_t version_major;
    uint8_t version_minor;
    /* Bit n: the codec at address n answered after reset. */
    uint16_t codec_mask;
    uint8_t output_streams;
    uint8_t input_streams;
    uint8_t bidirectional_streams;
    uint8_t codecs_read;
    /* Vendor and device id of the first four codecs read. */
    uint32_t codec_vendor[4];
    uint32_t endpoint_count;
    /* Jacks seen after the list was full. */
    uint32_t endpoints_dropped;
    struct starstruck_hda_endpoint endpoints[STARSTRUCK_HDA_MAX_ENDPOINTS];
    /* One of the STARSTRUCK_HDA_TONE_* values. */
    uint32_t tone_status;
    /* Bytes the stream sent, and how long it took. */
    uint32_t tone_bytes;
    uint32_t tone_ms;
    /* The jack and the converter the tone went through. */
    uint8_t tone_pin;
    uint8_t tone_converter;
    uint8_t tone_reserved[2];
    /* The output kept on for the volume slider (STARSTRUCK_HDA_OPTION_KEEP_ON). */
    struct starstruck_hda_live_output live;
    /* The microphone check (STARSTRUCK_HDA_OPTION_MIC_CHECK). */
    struct starstruck_hda_mic_check mic;
};

_Static_assert(sizeof(struct starstruck_hda_report) == 312, "HD Audio report ABI");

struct starstruck_hda_mmio {
    /* Virtual address of the 16 KiB register window, mapped uncached. */
    uint64_t registers;
    /* One zeroed page for the command rings and the stream's BDL. */
    uint64_t dma_virtual;
    uint64_t dma_physical;
    /* One zeroed page for samples; both 0 when none was lent (no test tone). */
    uint64_t sample_virtual;
    uint64_t sample_physical;
    /* STARSTRUCK_HDA_OPTION_* bits. */
    uint32_t options;
    uint32_t reserved;
};

_Static_assert(sizeof(struct starstruck_hda_mmio) == 48, "HD Audio MMIO ABI");

/*
 * Starts the controller, lists its jacks into `report`, plays the test tone
 * when asked (QEMU only) and puts it back in reset, unless an output was
 * kept on (report->live.status == STARSTRUCK_HDA_LIVE_ON): then the
 * register window and memory space must stay on for the volume slider (bus
 * mastering can go off). Memory space and bus mastering must be enabled for
 * the call. Returns the status.
 */
uint32_t starstruck_rust_hda_start_and_list(
    const struct starstruck_hda_mmio *mmio, struct starstruck_hda_report *report);

struct starstruck_audio_engine;

/*
 * Puts the jacks of a successful start-up into the audio engine
 * (audio_engine.h), so the sound menu lists them. vendor_id and device_id
 * are the controller's PCI ids, shown in the menu's driver details.
 * registers is the register window's virtual address when an output was
 * kept on, else 0: then that jack's volume and mute follow the menu, and the
 * window must stay mapped. Returns how many jacks were added (the engine
 * keeps 4 per direction); 0 for a failed start-up or a null pointer.
 */
uint32_t starstruck_rust_hda_add_to_engine(
    struct starstruck_audio_engine *engine, const struct starstruck_hda_report *report,
    uint16_t vendor_id, uint16_t device_id, uint64_t registers);

/* What the volume check found (struct starstruck_hda_volume_check.status). */
#define STARSTRUCK_HDA_CHECK_OK 0U
#define STARSTRUCK_HDA_CHECK_NO_CONTROL 1U
#define STARSTRUCK_HDA_CHECK_NO_ANSWER 2U
#define STARSTRUCK_HDA_CHECK_WRONG 3U

/* The card's amp at full volume, half volume and muted (gain | 0x80 for mute). */
struct starstruck_hda_volume_check {
    uint32_t status;
    uint32_t full;
    uint32_t half;
    uint32_t muted;
};

_Static_assert(sizeof(struct starstruck_hda_volume_check) == 16, "HD Audio volume check ABI");

/*
 * Moves the engine's output volume to 100%, 50% and muted, reads the card's
 * amp back after each, and puts volume and mute back. Returns the status.
 */
uint32_t starstruck_rust_hda_check_volume(
    struct starstruck_audio_engine *engine, struct starstruck_hda_volume_check *out);

/*
 * Restarts the output's driver like the driver page's "Restart driver"
 * button (full controller reset, jack reopened), then runs the volume
 * check again. Returns the status.
 */
uint32_t starstruck_rust_hda_check_restart(
    struct starstruck_audio_engine *engine, struct starstruck_hda_volume_check *out);

/*
 * Step 8, the startup theme (rust/kernel/src/drivers/hda_player.rs): plays
 * the theme built into the kernel (audio/boot/startup.ssbs) on the output
 * kept on, by refilling a ring of 16 pages the controller loops over. Only
 * QEMU's virtual codec keeps an output on, so real sound cards stay silent.
 * Nothing is recorded and no input is touched.
 */
#define STARSTRUCK_HDA_PLAYER_RING_PAGES 16U

/* What the player is doing (struct starstruck_hda_player.status). */
#define STARSTRUCK_HDA_PLAYER_IDLE 0U
#define STARSTRUCK_HDA_PLAYER_PLAYING 1U
#define STARSTRUCK_HDA_PLAYER_FINISHED 2U
#define STARSTRUCK_HDA_PLAYER_FAILED 3U

/* Why it failed (struct starstruck_hda_player.reason). */
#define STARSTRUCK_HDA_PLAYER_REASON_NONE 0U
#define STARSTRUCK_HDA_PLAYER_REASON_BAD_ARGUMENT 1U
#define STARSTRUCK_HDA_PLAYER_REASON_BAD_SOUND 2U
#define STARSTRUCK_HDA_PLAYER_REASON_CODEC_FAILED 3U
#define STARSTRUCK_HDA_PLAYER_REASON_STREAM_STUCK 4U
#define STARSTRUCK_HDA_PLAYER_REASON_STALLED 5U
#define STARSTRUCK_HDA_PLAYER_REASON_TOO_SLOW 6U
/* The stream would not stop: keep the ring and BDL pages out of circulation. */
#define STARSTRUCK_HDA_PLAYER_REASON_STOP_FAILED 7U

struct starstruck_hda_player_config {
    /* Register window, still mapped. */
    uint64_t registers;
    /* One zeroed page for the BDL. */
    uint64_t bdl_virtual;
    uint64_t bdl_physical;
    /* First of 16 consecutive virtual pages, and each page's physical address. */
    uint64_t ring_virtual;
    uint64_t ring_physical[STARSTRUCK_HDA_PLAYER_RING_PAGES];
    /* The output kept on (report.live) and the report's stream counts. */
    uint8_t codec;
    uint8_t converter;
    uint8_t input_streams;
    uint8_t output_streams;
    uint32_t reserved;
};

_Static_assert(sizeof(struct starstruck_hda_player_config) == 168, "HD Audio player config ABI");

#define STARSTRUCK_HDA_PLAYER_STORAGE_WORDS 192U

struct starstruck_hda_player {
    uint32_t status;
    uint32_t reason;
    uint32_t frames_written;
    uint32_t total_frames;
    uint32_t underruns;
    uint32_t ms;
    /* Rust's own state while playing: C leaves it alone. */
    uint64_t storage[STARSTRUCK_HDA_PLAYER_STORAGE_WORDS];
};

_Static_assert(sizeof(struct starstruck_hda_player) == 24U + 8U * STARSTRUCK_HDA_PLAYER_STORAGE_WORDS,
    "HD Audio player ABI");

/*
 * Starts the theme. Bus mastering must be on and the pages mapped. Returns
 * PLAYING, or FAILED with nothing running (unless reason is STOP_FAILED).
 * now_ms is any millisecond clock.
 */
uint32_t starstruck_rust_hda_player_start(struct starstruck_hda_player *player,
    const struct starstruck_hda_player_config *config,
    const struct starstruck_audio_engine *engine, uint64_t now_ms);

/*
 * Refills the ring; call it from the idle loop while it returns PLAYING.
 * Once it returns anything else the stream is stopped (unless reason is
 * STOP_FAILED): turn bus mastering off and free the pages.
 */
uint32_t starstruck_rust_hda_player_pump(struct starstruck_hda_player *player,
    const struct starstruck_audio_engine *engine, uint64_t now_ms);

#endif
