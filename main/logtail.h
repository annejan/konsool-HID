/*
 * The last lines of the log, kept in memory so the screen can show them, and written to the SD
 * card when there is one.
 *
 * The P4's console goes quiet once USB runs as a host, which is all the time in this app. What
 * the log says while a Bluetooth device connects can only be read from the screen, or from the
 * file afterwards over badgelink.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdint.h>

#define LOGTAIL_LINES  14
#define LOGTAIL_LENGTH 100

typedef struct {
    uint32_t sequence;  ///< Bumped for every line, so a reader can tell when to redraw
    char     lines[LOGTAIL_LINES][LOGTAIL_LENGTH];  ///< Oldest first, empty when there were fewer
} logtail_t;

/// @brief Start keeping the log. The console still gets every line too.
void logtail_start(void);

/// @brief Also write every line to a file, from now on. The file of the run before is kept
/// next to it, with ".old" added to its name. Does nothing when the file cannot be opened.
void logtail_to_file(char const* path);

/// @brief Copy out the last lines
void logtail_get(logtail_t* out);
