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
};

_Static_assert(sizeof(struct starstruck_hda_report) == 280, "HD Audio report ABI");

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
 * when asked (QEMU only) and puts it back in reset. Memory space and bus
 * mastering must be enabled. Returns the status.
 */
uint32_t starstruck_rust_hda_start_and_list(
    const struct starstruck_hda_mmio *mmio, struct starstruck_hda_report *report);

struct starstruck_audio_engine;

/*
 * Puts the jacks of a successful start-up into the audio engine
 * (audio_engine.h), so the sound menu lists them. vendor_id and device_id
 * are the controller's PCI ids, shown in the menu's driver details. Returns
 * how many jacks were added (the engine keeps 4 per direction); 0 for a
 * failed start-up or a null pointer.
 */
uint32_t starstruck_rust_hda_add_to_engine(
    struct starstruck_audio_engine *engine, const struct starstruck_hda_report *report,
    uint16_t vendor_id, uint16_t device_id);

#endif
