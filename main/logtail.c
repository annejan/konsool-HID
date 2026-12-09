/*
 * The last lines of the log, see logtail.h
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include "logtail.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// The ring holds more than the screen shows, so the file writer can fall behind a burst
#define RING_LINES 96

static portMUX_TYPE   lock           = portMUX_INITIALIZER_UNLOCKED;
static char           ring[RING_LINES][LOGTAIL_LENGTH];
static uint32_t       written        = 0;  // Lines written in all; the next goes at written % LINES
static vprintf_like_t console_printf = NULL;

// A line can come in more than one call: the log writes a line's prefix, text and newline with
// separate calls when it is not built to format a whole line at once. Collect until the newline.
static char     partial[LOGTAIL_LENGTH];
static size_t   partial_length = 0;

/// Drop colour codes and anything else that does not print
static size_t clean(char* text, size_t length) {
    size_t out = 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] == '\033') {
            while (i < length && text[i] != 'm') {
                i++;
            }
            continue;
        }
        if ((unsigned char)text[i] >= ' ') {
            text[out++] = text[i];
        }
    }
    text[out] = '\0';
    return out;
}

static int hook(char const* format, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int const result = console_printf != NULL ? console_printf(format, args) : 0;

    char text[LOGTAIL_LENGTH * 2];
    int  length = vsnprintf(text, sizeof(text), format, copy);
    va_end(copy);
    if (length <= 0) {
        return result;
    }
    if ((size_t)length >= sizeof(text)) {
        length = sizeof(text) - 1;
    }
    bool const ends_line = text[length - 1] == '\n';
    length               = (int)clean(text, (size_t)length);

    taskENTER_CRITICAL(&lock);
    size_t room = sizeof(partial) - 1 - partial_length;
    size_t take = (size_t)length < room ? (size_t)length : room;
    memcpy(partial + partial_length, text, take);
    partial_length += take;
    partial[partial_length] = '\0';
    if (ends_line) {
        if (partial_length > 0) {
            strlcpy(ring[written % RING_LINES], partial, LOGTAIL_LENGTH);
            written++;
        }
        partial_length = 0;
    }
    taskEXIT_CRITICAL(&lock);
    return result;
}

void logtail_start(void) {
    if (console_printf == NULL) {
        console_printf = esp_log_set_vprintf(hook);
    }
}

void logtail_get(logtail_t* out) {
    taskENTER_CRITICAL(&lock);
    out->sequence = written;
    uint32_t const count = written < LOGTAIL_LINES ? written : LOGTAIL_LINES;
    for (uint32_t i = 0; i < LOGTAIL_LINES; i++) {
        if (i < count) {
            strlcpy(out->lines[i], ring[(written - count + i) % RING_LINES], LOGTAIL_LENGTH);
        } else {
            out->lines[i][0] = '\0';
        }
    }
    taskEXIT_CRITICAL(&lock);
}

static FILE* file = NULL;

/// Copies new lines from the ring to the file, a few times a second. Writing from the log hook
/// itself would put file system work on every task that logs, with their small stacks.
static void writer_task(void* arg) {
    uint32_t done = 0;
    char     line[LOGTAIL_LENGTH];
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(200));
        while (true) {
            uint32_t lost = 0;
            taskENTER_CRITICAL(&lock);
            bool const more = done != written;
            if (more) {
                if (written - done > RING_LINES) {
                    lost = written - done - RING_LINES;
                    done = written - RING_LINES;
                }
                strlcpy(line, ring[done % RING_LINES], sizeof(line));
                done++;
            }
            taskEXIT_CRITICAL(&lock);
            if (!more) {
                break;
            }
            if (lost > 0) {
                fprintf(file, "(%u lines lost)\n", (unsigned)lost);
            }
            fputs(line, file);
            fputc('\n', file);
        }
        fflush(file);
        fsync(fileno(file));
    }
}

void logtail_to_file(char const* path) {
    if (file != NULL) {
        return;
    }
    char old[128];
    snprintf(old, sizeof(old), "%s.old", path);
    remove(old);
    rename(path, old);
    file = fopen(path, "w");
    if (file == NULL) {
        return;
    }
    xTaskCreate(writer_task, "logtail", 4096, NULL, 2, NULL);
}
