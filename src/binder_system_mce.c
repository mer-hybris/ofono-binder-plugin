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

#include <mce_battery.h>
#include <mce_charger.h>
#include <mce_display.h>
#include <mce_log.h>

#include <gutil_log.h>

#include <ofono/log.h>

enum binder_system_mce_battery_event {
    MCE_BATTERY_EVENT_VALID,
    MCE_BATTERY_EVENT_STATUS,
    MCE_BATTERY_EVENT_COUNT
};

enum binder_system_mce_charger_event {
    MCE_CHARGER_EVENT_VALID,
    MCE_CHARGER_EVENT_STATE,
    MCE_CHARGER_EVENT_COUNT
};

enum binder_system_mce_display_event {
    MCE_DISPLAY_EVENT_VALID,
    MCE_DISPLAY_EVENT_STATE,
    MCE_DISPLAY_EVENT_COUNT
};

typedef BinderSystemClass BinderSystemMceClass;

typedef struct binder_system_mce {
    BinderSystem system;
    MceBattery* battery;
    MceCharger* charger;
    MceDisplay* display;
    gulong battery_event_id[MCE_BATTERY_EVENT_COUNT];
    gulong charger_event_id[MCE_CHARGER_EVENT_COUNT];
    gulong display_event_id[MCE_DISPLAY_EVENT_COUNT];
} BinderSystemMce;

#define PARENT_TYPE BINDER_SYSTEM_TYPE
#define PARENT_CLASS binder_system_mce_parent_class
#define THIS_TYPE binder_system_mce_get_type()
#define THIS(obj) G_TYPE_CHECK_INSTANCE_CAST(obj, THIS_TYPE, BinderSystemMce)

G_DEFINE_TYPE(BinderSystemMce, binder_system_mce, PARENT_TYPE)

GType
binder_system_impl_get_type()
{
    return THIS_TYPE;
}

static
void
binder_system_mce_log_notify(
    struct ofono_debug_desc* desc)
{
    mce_log.level = (desc->flags & OFONO_DEBUG_FLAG_PRINT) ?
        GLOG_LEVEL_VERBOSE : GLOG_LEVEL_INHERIT;
}

static
gboolean
binder_system_mce_update_battery_state(
    BinderSystemMce* self)
{
    BINDER_BATTERY_STATE state = BINDER_BATTERY_STATE_UNKNOWN;

    if (self->battery->valid) {
        switch (self->battery->status) {
        case MCE_BATTERY_UNKNOWN:
            break;
        case MCE_BATTERY_EMPTY:
            state = BINDER_BATTERY_STATE_EMPTY;
            break;
        case MCE_BATTERY_LOW:
            state = BINDER_BATTERY_STATE_LOW;
            break;
        case MCE_BATTERY_OK:
        case MCE_BATTERY_FULL:
            state = BINDER_BATTERY_STATE_OK;
            break;
        }
    }

    if (self->system.battery_state != state) {
        self->system.battery_state = state;
        return TRUE;
    }

    return FALSE;
}

static
gboolean
binder_system_mce_update_charger_state(
    BinderSystemMce* self)
{
    BINDER_CHARGER_STATE state = BINDER_CHARGER_STATE_UNKNOWN;

    if (self->charger->valid) {
        switch (self->charger->state) {
        case MCE_CHARGER_UNKNOWN:
            break;
        case MCE_CHARGER_ON:
            state = BINDER_CHARGER_STATE_ON;
            break;
        case MCE_CHARGER_OFF:
            state = BINDER_CHARGER_STATE_OFF;
            break;
        }
    }

    if (self->system.charger_state != state) {
        self->system.charger_state = state;
        return TRUE;
    }

    return FALSE;
}

static
gboolean
binder_system_mce_update_display_state(
    BinderSystemMce* self)
{
    BINDER_DISPLAY_STATE state = BINDER_DISPLAY_STATE_UNKNOWN;

    if (self->display->valid) {
        switch (self->display->state) {
        case MCE_DISPLAY_STATE_OFF:
            state = BINDER_DISPLAY_STATE_OFF;
            break;
        case MCE_DISPLAY_STATE_DIM:
        case MCE_DISPLAY_STATE_ON:
            state = BINDER_DISPLAY_STATE_ON;
            break;
        }
    }

    if (self->system.display_state != state) {
        self->system.display_state = state;
        return TRUE;
    }

    return FALSE;
}

static
void
binder_system_mce_battery_cb(
    MceBattery* battery,
    void* user_data)
{
    BinderSystemMce* self = THIS(user_data);

    if (binder_system_mce_update_battery_state(self)) {
        binder_system_impl_battery_state_changed(&self->system);
    }
}

static
void
binder_system_mce_charger_cb(
    MceCharger* charger,
    void* user_data)
{
    BinderSystemMce* self = THIS(user_data);

    if (binder_system_mce_update_charger_state(self)) {
        binder_system_impl_charger_state_changed(&self->system);
    }
}

static
void
binder_system_mce_display_cb(
    MceDisplay* display,
    void* user_data)
{
    BinderSystemMce* self = THIS(user_data);

    if (binder_system_mce_update_display_state(self)) {
        binder_system_impl_display_state_changed(&self->system);
    }
}

static
void
binder_system_mce_finalize(
    GObject* object)
{
    BinderSystemMce* self = THIS(object);

    mce_battery_remove_all_handlers(self->battery, self->battery_event_id);
    mce_battery_unref(self->battery);

    mce_charger_remove_all_handlers(self->charger, self->charger_event_id);
    mce_charger_unref(self->charger);

    mce_display_remove_all_handlers(self->display, self->display_event_id);
    mce_display_unref(self->display);

    G_OBJECT_CLASS(PARENT_CLASS)->finalize(object);
}

static
void
binder_system_mce_init(
    BinderSystemMce* self)
{
    self->battery = mce_battery_new();
    self->battery_event_id[MCE_BATTERY_EVENT_VALID] =
        mce_battery_add_valid_changed_handler(self->battery,
            binder_system_mce_battery_cb, self);
    self->battery_event_id[MCE_BATTERY_EVENT_STATUS] =
        mce_battery_add_status_changed_handler(self->battery,
            binder_system_mce_battery_cb, self);

    self->charger = mce_charger_new();
    self->charger_event_id[MCE_CHARGER_EVENT_VALID] =
        mce_charger_add_valid_changed_handler(self->charger,
            binder_system_mce_charger_cb, self);
    self->charger_event_id[MCE_CHARGER_EVENT_STATE] =
        mce_charger_add_state_changed_handler(self->charger,
            binder_system_mce_charger_cb, self);

    self->display = mce_display_new();
    self->display_event_id[MCE_DISPLAY_EVENT_VALID] =
        mce_display_add_valid_changed_handler(self->display,
            binder_system_mce_display_cb, self);
    self->display_event_id[MCE_DISPLAY_EVENT_STATE] =
        mce_display_add_state_changed_handler(self->display,
            binder_system_mce_display_cb, self);

    binder_system_mce_update_battery_state(self);
    binder_system_mce_update_charger_state(self);
    binder_system_mce_update_display_state(self);
}

static
void
binder_system_mce_class_init(
    BinderSystemMceClass* klass)
{
    static struct ofono_debug_desc mce_debug OFONO_DEBUG_ATTR = {
        .name = "mce",
        .flags = OFONO_DEBUG_FLAG_DEFAULT,
        .notify = binder_system_mce_log_notify
    };

    DBG("");

    /*
     * Log categories (accessible via D-Bus) are generated from
     * ofono_debug_desc structures, while libglibutil based log
     * functions receive the log module name. Those should match.
     */
    mce_log.name = mce_debug.name;

    G_OBJECT_CLASS(klass)->finalize = binder_system_mce_finalize;
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
