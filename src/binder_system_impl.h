/*
 *  oFono - Open Source Telephony - binder based adaptation
 *
 *  Copyright (C) 2026 Jolla Mobile Ltd
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2 as
 *  published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifndef BINDER_SYSTEM_IMPL_H
#define BINDER_SYSTEM_IMPL_H

#include "binder_system.h"

typedef GObjectClass BinderSystemClass;
#define BINDER_SYSTEM_TYPE binder_system_get_type()
GType BINDER_SYSTEM_TYPE BINDER_INTERNAL;

/* Provided by the BinderSystem implementation */
GType
binder_system_impl_get_type(void)
    BINDER_INTERNAL;

/* These are called by the BinderSystem implementation to notify the handlers */
void
binder_system_impl_battery_state_changed(
    BinderSystem* system)
    BINDER_INTERNAL;

void
binder_system_impl_charger_state_changed(
    BinderSystem* system)
    BINDER_INTERNAL;

void
binder_system_impl_display_state_changed(
    BinderSystem* system)
    BINDER_INTERNAL;

#endif /* BINDER_SYSTEM_STATE_IMPL_H */

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
