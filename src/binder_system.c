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

#include "binder_system_impl.h"

#include <gutil_misc.h>

G_DEFINE_TYPE(BinderSystem, binder_system, G_TYPE_OBJECT)
#define PARENT_CLASS binder_system_parent_class
#define THIS_TYPE BINDER_SYSTEM_TYPE
#define THIS(obj) G_TYPE_CHECK_INSTANCE_CAST(obj, THIS_TYPE, BinderSystem)

#define SIGNAL_BATTERY_STATE_CHANGED_NAME "binder-system-battery-state-changed"
#define SIGNAL_CHARGER_STATE_CHANGED_NAME "binder-system-charger-state-changed"
#define SIGNAL_DISPLAY_STATE_CHANGED_NAME "binder-system-display-state-changed"

enum binder_system_signal {
    SIGNAL_BATTERY_STATE_CHANGED,
    SIGNAL_CHARGER_STATE_CHANGED,
    SIGNAL_DISPLAY_STATE_CHANGED,
    SIGNAL_COUNT
};

static guint binder_system_signals[SIGNAL_COUNT];

/*==========================================================================*
 * Internal API
 *==========================================================================*/

void
binder_system_impl_battery_state_changed(
   BinderSystem* self)
{
    g_signal_emit(self, binder_system_signals[SIGNAL_BATTERY_STATE_CHANGED], 0);
}

void
binder_system_impl_charger_state_changed(
   BinderSystem* self)
{
    g_signal_emit(self, binder_system_signals[SIGNAL_CHARGER_STATE_CHANGED], 0);
}

void
binder_system_impl_display_state_changed(
   BinderSystem* self)
{
    g_signal_emit(self, binder_system_signals[SIGNAL_DISPLAY_STATE_CHANGED], 0);
}

/*==========================================================================*
 * API
 *==========================================================================*/

BinderSystem*
binder_system_new(
    void)
{
    static GWeakRef shared_ref;
    BinderSystem* self = g_weak_ref_get(&shared_ref);

    if (!self) {
        self = g_object_new(binder_system_impl_get_type(), NULL);
        g_weak_ref_set(&shared_ref, self);
    }
    return self;
}

BinderSystem*
binder_system_ref(
    BinderSystem* self)
{
    if (G_LIKELY(self)) {
        g_object_ref(self);
    }
    return self;
}

void
binder_system_unref(
    BinderSystem* self)
{
    if (G_LIKELY(self)) {
        g_object_unref(self);
    }
}

gulong
binder_system_add_battery_state_handler(
    BinderSystem* self,
    BinderSystemFunc fn,
    void* user_data)
{
    return (G_LIKELY(self) && G_LIKELY(fn)) ? g_signal_connect(self,
        SIGNAL_BATTERY_STATE_CHANGED_NAME, G_CALLBACK(fn), user_data) : 0;
}

gulong
binder_system_add_charger_state_handler(
    BinderSystem* self,
    BinderSystemFunc fn,
    void* user_data)
{
    return (G_LIKELY(self) && G_LIKELY(fn)) ? g_signal_connect(self,
        SIGNAL_CHARGER_STATE_CHANGED_NAME, G_CALLBACK(fn), user_data) : 0;
}

gulong
binder_system_add_display_state_handler(
    BinderSystem* self,
    BinderSystemFunc fn,
    void* user_data)
{
    return (G_LIKELY(self) && G_LIKELY(fn)) ? g_signal_connect(self,
        SIGNAL_DISPLAY_STATE_CHANGED_NAME, G_CALLBACK(fn), user_data) : 0;
}

void
binder_system_remove_handler(
    BinderSystem* self,
    gulong id)
{
    if (G_LIKELY(self) && G_LIKELY(id)) {
        g_signal_handler_disconnect(self, id);
    }
}

void
binder_system_remove_handlers(
    BinderSystem* self,
    gulong* ids,
    int count)
{
    gutil_disconnect_handlers(self, ids, count);
}

/*==========================================================================*
 * Internals
 *==========================================================================*/

static
void
binder_system_init(
    BinderSystem* self)
{
}

static
void
binder_system_class_init(
    BinderSystemClass* klass)
{
    GType type = G_OBJECT_CLASS_TYPE(klass);

    binder_system_signals[SIGNAL_BATTERY_STATE_CHANGED] =
        g_signal_new(SIGNAL_BATTERY_STATE_CHANGED_NAME, type,
            G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
    binder_system_signals[SIGNAL_CHARGER_STATE_CHANGED] =
        g_signal_new(SIGNAL_CHARGER_STATE_CHANGED_NAME, type,
            G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
    binder_system_signals[SIGNAL_DISPLAY_STATE_CHANGED] =
        g_signal_new(SIGNAL_DISPLAY_STATE_CHANGED_NAME, type,
            G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
