// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial API wire envelope (BUG-157)
 *
 * See usb_api_envelope.h. Pure cJSON; no ESP-IDF, no allocation beyond what
 * cJSON does.
 */

#include "usb_api_envelope.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------------- *
 * Parsing
 * --------------------------------------------------------------------- */

const char *usb_api_envelope_reason(usb_env_result_t result)
{
    switch (result) {
    case USB_ENV_OK:         return NULL;
    case USB_ENV_NOT_JSON:   return "Invalid envelope: not JSON";
    case USB_ENV_NOT_OBJECT: return "Invalid envelope: not an object";
    case USB_ENV_BAD_METHOD: return "Invalid envelope: missing or invalid 'method'";
    case USB_ENV_BAD_PATH:   return "Invalid envelope: missing or invalid 'path'";
    case USB_ENV_SUBSCRIBE:  return NULL;
    default:                 return "Invalid envelope";
    }
}

usb_env_result_t usb_api_envelope_parse(const char *line, usb_api_request_t *out)
{
    if (out == NULL) {
        return USB_ENV_NOT_JSON;
    }
    *out = (usb_api_request_t){ 0 };

    if (line == NULL) {
        return USB_ENV_NOT_JSON;
    }

    cJSON *root = cJSON_Parse(line);
    if (root == NULL) {
        return USB_ENV_NOT_JSON;
    }
    out->root = root;

    if (!cJSON_IsObject(root)) {
        /* An array or scalar has no id to echo — the reply carries null. */
        return USB_ENV_NOT_OBJECT;
    }

    /* Pick up the id before validating anything else, so even a rejected
     * request correlates on the host. Only the two documented types are
     * echoed; anything else replies with null rather than mirroring a shape
     * the contract does not promise. */
    cJSON *id = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsNumber(id) || cJSON_IsString(id)) {
        out->id = id;
    }

    /* BUG-318: an event subscription is an envelope request with no route. */
    cJSON *subscribe = cJSON_GetObjectItem(root, "subscribe");
    if (subscribe != NULL) {
        out->subscribe = subscribe;
        return USB_ENV_SUBSCRIBE;
    }

    cJSON *method = cJSON_GetObjectItem(root, "method");
    if (!cJSON_IsString(method) ||
        !api_method_parse(method->valuestring, &out->method)) {
        return USB_ENV_BAD_METHOD;
    }

    cJSON *path = cJSON_GetObjectItem(root, "path");
    if (!cJSON_IsString(path) || path->valuestring[0] != '/') {
        return USB_ENV_BAD_PATH;
    }
    out->path = path->valuestring;

    /* Any JSON type, or absent. Route handlers see exactly what an HTTP
     * handler would have seen for the same bytes. */
    out->body = cJSON_GetObjectItem(root, "body");
    if (cJSON_IsNull(out->body)) {
        out->body = NULL;
    }

    return USB_ENV_OK;
}

/* --------------------------------------------------------------------- *
 * Serialising
 * --------------------------------------------------------------------- */

/** Frame scaffolding shared by the response and error forms. */
static cJSON *frame_open(const cJSON *id, int status)
{
    cJSON *frame = cJSON_CreateObject();
    if (frame == NULL) {
        return NULL;
    }

    cJSON *echo = (id != NULL) ? cJSON_Duplicate(id, true) : cJSON_CreateNull();
    if (echo == NULL) {
        cJSON_Delete(frame);
        return NULL;
    }
    cJSON_AddItemToObject(frame, "id", echo);
    cJSON_AddNumberToObject(frame, "status", status);
    return frame;
}

/** Print a frame and append the terminating newline. Frees the frame. */
static char *frame_finish(cJSON *frame)
{
    if (frame == NULL) {
        return NULL;
    }
    char *json = cJSON_PrintUnformatted(frame);
    cJSON_Delete(frame);
    if (json == NULL) {
        return NULL;
    }

    size_t len = strlen(json);
    char *line = realloc(json, len + 2);
    if (line == NULL) {
        free(json);
        return NULL;
    }
    line[len]     = '\n';
    line[len + 1] = '\0';
    return line;
}

char *usb_api_envelope_response(const cJSON *id, int status, cJSON *body)
{
    cJSON *frame = frame_open(id, status);
    if (frame == NULL) {
        cJSON_Delete(body);
        return NULL;
    }
    if (body != NULL) {
        cJSON_AddItemToObject(frame, "body", body);
    }
    return frame_finish(frame);
}

char *usb_api_envelope_error(const cJSON *id, int status, const char *message)
{
    cJSON *frame = frame_open(id, status);
    if (frame == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(frame, "error",
                            (message != NULL) ? message : "Error");
    return frame_finish(frame);
}

char *usb_api_envelope_text_prefix(const cJSON *id, int status)
{
    /* Built by hand rather than with cJSON: the body is a string this
     * function deliberately does not have, so there is nothing to hand
     * cJSON_Print. */
    char *echo = NULL;
    if (id != NULL) {
        echo = cJSON_PrintUnformatted((cJSON *)id);
        if (echo == NULL) {
            return NULL;
        }
    }

    const char *id_str = (echo != NULL) ? echo : "null";
    size_t size = strlen(id_str) + 48;
    char *prefix = malloc(size);
    if (prefix != NULL) {
        snprintf(prefix, size, "{\"id\":%s,\"status\":%d,\"body\":\"",
                 id_str, status);
    }
    free(echo);
    return prefix;
}

void usb_api_json_escape(const char *src, size_t len,
                         api_text_write_fn write, void *ctx)
{
    if (src == NULL || write == NULL) {
        return;
    }

    /* Emit the longest runs that need no escaping in one call, so a log line
     * costs a handful of writes rather than one per byte. */
    char scratch[8];
    size_t plain = 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        const char *esc = NULL;
        int esc_len = 0;

        switch (c) {
        case '"':  esc = "\\\""; esc_len = 2; break;
        case '\\': esc = "\\\\"; esc_len = 2; break;
        case '\n': esc = "\\n";  esc_len = 2; break;
        case '\r': esc = "\\r";  esc_len = 2; break;
        case '\t': esc = "\\t";  esc_len = 2; break;
        case '\b': esc = "\\b";  esc_len = 2; break;
        case '\f': esc = "\\f";  esc_len = 2; break;
        default:
            if (c < 0x20) {
                esc_len = snprintf(scratch, sizeof(scratch), "\\u%04x", c);
                esc = scratch;
            }
            break;
        }

        if (esc == NULL) {
            plain++;
            continue;
        }

        if (plain > 0) {
            write(ctx, src + i - plain, plain);
            plain = 0;
        }
        write(ctx, esc, (size_t)esc_len);
    }

    if (plain > 0) {
        write(ctx, src + len - plain, plain);
    }
}
