// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Core dump routes (BUG-26, REQ §13.2)
 *
 * A panic writes an ELF core dump to the `coredump` data partition
 * (CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH in sdkconfig.defaults). These two
 * routes make it reachable without a cable:
 *
 *   GET    /api/coredump   the stored image, as a file download (404: none)
 *   DELETE /api/coredump   erase it ({"ok": true}, even when nothing was there)
 *
 * Both are HTTP-only (API_RT_HTTP_ONLY): the USB transport frames every
 * response as one JSON line, and a binary image has no place in it.
 *
 * ── What is served ───────────────────────────────────────────────────────
 * The partition holds espcoredump's flash layout, not a bare ELF:
 *
 *   [core_dump_header_t 24 B][ELF image][zero pad to 32 B][CRC32 4 B]
 *
 * where the header's first word is the total length — the number
 * esp_core_dump_image_get() reports. The route serves the ELF image: it
 * skips the header and stops before the checksum (the pad, at most 31 zero
 * bytes, may trail the ELF; every ELF reader ignores bytes past the last
 * segment). The checksum is not lost — esp_core_dump_image_check() verifies
 * it on the device before a single byte is sent, and a failed check is a
 * 404, so a downloaded image is a validated one. The result decodes with
 *
 *   esp-coredump info_corefile --core coredump-XXXX.elf --core-format elf \
 *       firmware.elf
 *
 * against the firmware.elf of the build that crashed.
 *
 * ── The present/absent answer is cached ─────────────────────────────────
 * esp_core_dump_image_check() reads the whole image from flash and CRCs it.
 * That is cheap once, and wrong to repeat on every /api/info poll, so
 * api_coredump_boot_check() decides at boot and DELETE clears the cache.
 * Nothing else can change the answer: an image appears only through a panic,
 * and a panic reboots into the next boot check.
 */

#include "api_handlers.h"
#include "event_log.h"

#include "esp_core_dump.h"
#include "esp_partition.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "coredump";

/* espcoredump keeps core_dump_header_t and its checksum length in a private
 * include directory, so the two numbers are stated here and guarded: the
 * header is six uint32_t fields (data_len, version, tasks_num, tcb_sz,
 * mem_segs_num, chip_rev — esp_core_dump_types.h), and CRC32 is four bytes.
 * The GET route additionally proves the header size by reading the ELF
 * magic at that offset before it streams anything. */
#define COREDUMP_FLASH_HEADER_LEN 24u
#if CONFIG_ESP_COREDUMP_CHECKSUM_CRC32
#define COREDUMP_CHECKSUM_LEN 4u
#else
#error "api_coredump.c assumes CONFIG_ESP_COREDUMP_CHECKSUM_CRC32 (sdkconfig.defaults)"
#endif

/* -1 = not yet probed, 0 = absent, 1 = present. */
static int    s_present = -1;
static size_t s_total   = 0;   /* image_get()'s size: header + ELF + pad + checksum */

/** Run the integrity check and cache the answer. */
static bool probe(void)
{
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_check() == ESP_OK &&
        esp_core_dump_image_get(&addr, &size) == ESP_OK &&
        size > COREDUMP_FLASH_HEADER_LEN + COREDUMP_CHECKSUM_LEN) {
        s_total   = size;
        s_present = 1;
    } else {
        s_total   = 0;
        s_present = 0;
    }
    return s_present == 1;
}

bool api_coredump_present(void)
{
    if (s_present < 0) {
        probe();
    }
    return s_present == 1;
}

void api_coredump_boot_check(void)
{
    if (probe()) {
        /* The bytes the download will carry, not the raw partition total —
         * the number a support engineer compares against the file size. */
        event_log_write("boot", "Core dump stored (%u bytes)",
                        (unsigned)(s_total - COREDUMP_FLASH_HEADER_LEN
                                   - COREDUMP_CHECKSUM_LEN));
    }
}

/* --------------------------------------------------------------------- *
 * GET /api/coredump
 * --------------------------------------------------------------------- */

static const esp_partition_t *coredump_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
}

/** Stream the ELF image out of the partition, 512 bytes at a time. */
static void coredump_stream(api_text_write_fn write, void *ctx)
{
    const esp_partition_t *part = coredump_partition();
    if (part == NULL || s_present != 1) {
        return;
    }

    size_t off = COREDUMP_FLASH_HEADER_LEN;
    size_t end = s_total - COREDUMP_CHECKSUM_LEN;
    uint8_t buf[512];
    while (off < end) {
        size_t n = end - off;
        if (n > sizeof(buf)) {
            n = sizeof(buf);
        }
        if (esp_partition_read(part, off, buf, n) != ESP_OK) {
            ESP_LOGE(TAG, "Core dump read failed at offset %u", (unsigned)off);
            return; /* The transport ends the chunked body; the client sees a short file. */
        }
        write(ctx, (const char *)buf, n);
        off += n;
    }
}

int api_core_get_coredump(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    if (!api_coredump_present()) {
        out->err = "no core dump stored";
        return 404;
    }

    /* Prove the layout assumption on the image itself before serving it. */
    const esp_partition_t *part = coredump_partition();
    uint8_t magic[4] = { 0 };
    if (part == NULL ||
        esp_partition_read(part, COREDUMP_FLASH_HEADER_LEN, magic, sizeof(magic)) != ESP_OK ||
        memcmp(magic, "\x7f" "ELF", 4) != 0) {
        ESP_LOGE(TAG, "Core dump image does not carry an ELF header at offset %u",
                 (unsigned)COREDUMP_FLASH_HEADER_LEN);
        out->err = "core dump layout not recognized";
        return 500;
    }

    /* coredump-<mac suffix>.elf — the same four hex digits as the hostname,
     * so a support inbox with several lamps' dumps stays sortable. The buffer
     * is static because out->blob_name is borrowed; every call writes the
     * same bytes into it, so a concurrent GET cannot corrupt the name. */
    static char name[32];
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(name, sizeof(name), "coredump-%02x%02x.elf", mac[4], mac[5]);

    out->blob_stream = coredump_stream;
    out->blob_name   = name;
    return 200;
}

/* --------------------------------------------------------------------- *
 * DELETE /api/coredump
 * --------------------------------------------------------------------- */

int api_core_delete_coredump(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    /* Erases the whole partition; ESP_OK whether or not it held an image,
     * and ESP_ERR_NOT_FOUND only if the partition itself is missing. Either
     * way the answer to "is there a dump" is now no. */
    esp_err_t err = esp_core_dump_image_erase();
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGE(TAG, "Core dump erase failed (0x%x)", (unsigned)err);
        out->err = "core dump erase failed";
        return 500;
    }
    s_present = 0;
    s_total   = 0;

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        out->err = "Out of memory";
        return 500;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    out->json = root;
    return 200;
}
