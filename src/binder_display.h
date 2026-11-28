/*
 *  oFono - Open Source Telephony - binder based adaptation
 *
 *  Copyright (C) 2026 Herman van Hazendonk <github.com@herrie.org>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2 as
 *  published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 */

#ifndef BINDER_DISPLAY_H
#define BINDER_DISPLAY_H

#include "binder_types.h"

/* Whether the display is on (dimmed is on, and so is unknown) */

typedef enum binder_display_property {
    BINDER_DISPLAY_PROPERTY_ANY,
    BINDER_DISPLAY_PROPERTY_ON,
    BINDER_DISPLAY_PROPERTY_COUNT
} BINDER_DISPLAY_PROPERTY;

struct binder_display {
    gboolean on;
};

typedef
void
(*BinderDisplayPropertyFunc)(
    BinderDisplay* display,
    BINDER_DISPLAY_PROPERTY property,
    void* user_data);

BinderDisplay*
binder_display_new(
    void)
    BINDER_INTERNAL;

BinderDisplay*
binder_display_ref(
    BinderDisplay* display)
    BINDER_INTERNAL;

void
binder_display_unref(
    BinderDisplay* display)
    BINDER_INTERNAL;

gulong
binder_display_add_property_handler(
    BinderDisplay* display,
    BINDER_DISPLAY_PROPERTY property,
    BinderDisplayPropertyFunc callback,
    void* user_data)
    BINDER_INTERNAL;

void
binder_display_remove_handlers(
    BinderDisplay* display,
    gulong* ids,
    int count)
    BINDER_INTERNAL;

#define binder_display_remove_all_handlers(display, ids) \
    binder_display_remove_handlers(display, ids, G_N_ELEMENTS(ids))

#endif /* BINDER_DISPLAY_H */

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
