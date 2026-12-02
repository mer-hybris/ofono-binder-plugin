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

#ifndef BINDER_SYSTEM_H
#define BINDER_SYSTEM_H

#include "binder_types.h"

#include <glib-object.h>

typedef enum binder_battery_state {
    BINDER_BATTERY_STATE_UNKNOWN,
    BINDER_BATTERY_STATE_EMPTY,
    BINDER_BATTERY_STATE_LOW,
    BINDER_BATTERY_STATE_OK
} BINDER_BATTERY_STATE;

typedef enum binder_charger_state {
    BINDER_CHARGER_STATE_UNKNOWN,
    BINDER_CHARGER_STATE_ON,
    BINDER_CHARGER_STATE_OFF
} BINDER_CHARGER_STATE;

typedef enum binder_display_state {
    BINDER_DISPLAY_STATE_UNKNOWN,
    BINDER_DISPLAY_STATE_ON,
    BINDER_DISPLAY_STATE_OFF
} BINDER_DISPLAY_STATE;

typedef struct binder_system {
    GObject object;
    BINDER_BATTERY_STATE battery_state;
    BINDER_CHARGER_STATE charger_state;
    BINDER_DISPLAY_STATE display_state;
} BinderSystem;

typedef
void
(*BinderSystemFunc)(
    BinderSystem* system,
    void* user_data);

BinderSystem*
binder_system_new(
    void)
    BINDER_INTERNAL;

BinderSystem*
binder_system_ref(
    BinderSystem* system)
    BINDER_INTERNAL;

void
binder_system_unref(
    BinderSystem* system)
    BINDER_INTERNAL;

gulong
binder_system_add_battery_state_handler(
    BinderSystem* system,
    BinderSystemFunc callback,
    void* user_data)
    BINDER_INTERNAL;

gulong
binder_system_add_charger_state_handler(
    BinderSystem* system,
    BinderSystemFunc callback,
    void* user_data)
    BINDER_INTERNAL;

gulong
binder_system_add_display_state_handler(
    BinderSystem* system,
    BinderSystemFunc callback,
    void* user_data)
    BINDER_INTERNAL;

void
binder_system_remove_handler(
    BinderSystem* system,
    gulong id)
    BINDER_INTERNAL;

void
binder_system_remove_handlers(
    BinderSystem* system,
    gulong* ids,
    int count)
    BINDER_INTERNAL;

#define binder_system_battery_ok(system) \
    ((system)->battery_state == BINDER_BATTERY_STATE_OK)

#define binder_system_charging(system) \
    ((system)->charger_state == BINDER_CHARGER_STATE_ON)

#define binder_system_display_off(system) \
    ((system)->display_state == BINDER_DISPLAY_STATE_OFF)

#define binder_system_remove_all_handlers(system,ids) \
    binder_system_remove_handlers(system, ids, G_N_ELEMENTS(ids))

#endif /* BINDER_SYSTEM_H */

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
