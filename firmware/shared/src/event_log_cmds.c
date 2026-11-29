// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Serial console command parser (BUG-137)
 *
 * Pure classification of lines received on the serial console by the
 * event-log listener task. Kept free of FreeRTOS/ESP-IDF dependencies so the
 * parsing rules are provable on the host (test_event_log_cmds.c).
 *
 * Recognition and execution are deliberately separate: the parser always
 * recognises TEST:* commands, but the listener in event_log.c only
 * *executes* them when built with CONFIG_SMARTLAMP_TEST_API — a production
 * build stays silent on TEST lines instead of leaking a hint that the
 * command family exists.
 */

#include "event_log.h"

#include <stdlib.h>
#include <string.h>

bool event_log_line_is_json(const char *line)
{
    if (line == NULL) {
        return false;
    }
    /* Only spaces and tabs are skipped: the listener has already split on
     * CR/LF, so anything else leading is content. */
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    return *line == '{';
}

event_log_cmd_t event_log_parse_command(const char *line, float *arg)
{
    if (line == NULL || line[0] == '\0') {
        return EVENT_LOG_CMD_NONE;
    }

    /* Longest-match first: "DUMP_LOG_ALL" must not be classified by the
     * "DUMP_LOG" comparison. strcmp() is exact so order is not strictly
     * load-bearing here, but keeping the more specific token first is the
     * habit that survives someone switching to strncmp(). */
    if (strcmp(line, "DUMP_LOG_ALL") == 0) {
        return EVENT_LOG_CMD_DUMP_LOG_ALL;
    }
    if (strcmp(line, "DUMP_LOG") == 0) {
        return EVENT_LOG_CMD_DUMP_LOG;
    }
    if (strcmp(line, "TEST:GET_THERMAL") == 0) {
        return EVENT_LOG_CMD_TEST_GET_THERMAL;
    }
    if (strcmp(line, "TEST:CLEAR_TEMP") == 0) {
        return EVENT_LOG_CMD_TEST_CLEAR_TEMP;
    }
    if (strcmp(line, "TEST:GET_HEAP") == 0) {
        return EVENT_LOG_CMD_TEST_GET_HEAP;
    }
    if (strcmp(line, "TEST:GET_XFER_CAP") == 0) {
        return EVENT_LOG_CMD_TEST_GET_XFER_CAP;
    }
    if (strcmp(line, "TEST:CRASH") == 0) {
        return EVENT_LOG_CMD_TEST_CRASH;
    }
    if (strncmp(line, "TEST:SET_PWR_ON_RAW ", 20) == 0) {
        const char *num = line + 20;
        char *end = NULL;
        float value = strtof(num, &end);
        /* One byte, 0..255, nothing else. */
        if (end == num || (end != NULL && *end != '\0') ||
            value < 0.0f || value > 255.0f) {
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_SET_PWR_ON_RAW;
    }
    if (strcmp(line, "TEST:FREE_HEAP") == 0) {
        return EVENT_LOG_CMD_TEST_FREE_HEAP;
    }
    if (strncmp(line, "TEST:ALLOC_HEAP ", 16) == 0) {
        const char *num = line + 16;
        char *end = NULL;
        float value = strtof(num, &end);
        /* A positive whole byte count and nothing else — the same refusal
         * contract as the other numeric verbs. */
        if (end == num || (end != NULL && *end != '\0') || value < 1.0f) {
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_ALLOC_HEAP;
    }
    if (strcmp(line, "TEST:CLEAR_ADC") == 0) {
        return EVENT_LOG_CMD_TEST_CLEAR_ADC;
    }
    if (strncmp(line, "TEST:SET_ADC_MV ", 16) == 0) {
        const char *num = line + 16;
        char *end = NULL;
        float value = strtof(num, &end);
        if (end == num || (end != NULL && *end != '\0') || value < 0.0f) {
            /* Not a clean non-negative number — refuse (BUG-123 hook). */
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_SET_ADC_MV;
    }
    if (strncmp(line, "TEST:TRUNCATE_PRESET ", 21) == 0) {
        const char *num = line + 21;
        char *end = NULL;
        float value = strtof(num, &end);
        if (end == num || (end != NULL && *end != '\0') || value < 1.0f) {
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_TRUNCATE_PRESET;
    }
    if (strncmp(line, "TEST:BUTTON ", 12) == 0) {
        const char *num = line + 12;
        char *end = NULL;
        float value = strtof(num, &end);
        /* Same refusal contract as SET_ADC_MV: a non-negative number and
         * nothing else. A half-parsed hold would be a press of surprising
         * length, and 10 s of surprise is a factory reset. */
        if (end == num || (end != NULL && *end != '\0') || value < 0.0f) {
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_BUTTON;
    }
    if (strncmp(line, "TEST:SET_TEMP ", 14) == 0) {
        const char *num = line + 14;
        char *end = NULL;
        float value = strtof(num, &end);
        if (end == num || (end != NULL && *end != '\0')) {
            /* Not a clean number ("TEST:SET_TEMP abc", trailing junk) —
             * refuse rather than inject a half-parsed temperature. */
            return EVENT_LOG_CMD_NONE;
        }
        if (arg != NULL) {
            *arg = value;
        }
        return EVENT_LOG_CMD_TEST_SET_TEMP;
    }

    return EVENT_LOG_CMD_NONE;
}
