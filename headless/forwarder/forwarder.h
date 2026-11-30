/* ProsperoEden - what a home screen shortcut's app (tile.c) and its launch payload (launch.c)
 * share.
 *
 * Adapted from PS5 RetroArch's Game Forwarder (forwarder/forwarder.h).
 * Copyright (C) 2026 Mihawk
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A shortcut is a title of its own, /data/homebrew/<its id>, made by the Library
 * (headless/home_shortcuts.cpp). Its app tells the payload which shortcut it is by writing its
 * title id over FORWARDER_SLOT_MARKER in the payload's bytes before it sends them; the payload
 * then reads that shortcut's forward.txt. No file is written for the hand-over, so two
 * shortcuts cannot race.
 *
 * ProsperoEden stamps its own title id (FORWARDER_TARGET) into the slot to send the payload as
 * a cleaner instead: it waits for ProsperoEden to close, then finishes the removals that had to
 * wait for it (remove.pending in a shortcut's folder).
 */
#ifndef PROSPEROEDEN_FORWARDER_H
#define PROSPEROEDEN_FORWARDER_H

#include <stddef.h>

/* The payload's slot holds this until a shortcut (or ProsperoEden) writes a title id over it. */
#define FORWARDER_SLOT_MARKER "PROSPEROEDEN-SHORTCUT-SLOT"
#define FORWARDER_SLOT_SIZE 32
/* A title id and its NUL: four capitals and five digits (PPSA99800). */
#define FORWARDER_ID_SIZE 10
/* The arguments a shortcut's forward.txt may hold, one a line, and the longest line. */
#define FORWARDER_MAX_ARGUMENTS 8
#define FORWARDER_MAX_ARGUMENT 1024
/* The title ids kept for shortcuts (headless/home_shortcuts.h). */
#define FORWARDER_FIRST_NUMBER 99800
#define FORWARDER_LAST_NUMBER 99899

static inline int forwarder_valid_id(const char *id, size_t length)
{
    if (!id || length != 9)
        return 0;
    for (size_t i = 0; i < 9; i++)
        if (i < 4 ? !(id[i] >= 'A' && id[i] <= 'Z') : !(id[i] >= '0' && id[i] <= '9'))
            return 0;
    return 1;
}

#endif
