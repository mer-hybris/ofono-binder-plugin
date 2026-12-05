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

#ifndef BINDER_DISPLAY_PRIVATE_H
#define BINDER_DISPLAY_PRIVATE_H

#include "binder_display.h"

/*
 * The source of the display state. valid is FALSE while it has none; the
 * callback may already be called from binder_display_backend_new().
 */

typedef struct binder_display_backend BinderDisplayBackend;

typedef
void
(*BinderDisplayBackendFunc)(
    gboolean valid,
    gboolean on,
    void* user_data);

BinderDisplayBackend*
binder_display_backend_new(
    BinderDisplayBackendFunc callback,
    void* user_data)
    BINDER_INTERNAL;

void
binder_display_backend_free(
    BinderDisplayBackend* backend)
    BINDER_INTERNAL;

#endif /* BINDER_DISPLAY_PRIVATE_H */

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
