/*
 *  oFono - Open Source Telephony - binder based adaptation
 *
 *  Copyright (C) 2026 Jolla Mobile Ltd
 *  Copyright (C) 2021-2022 Jolla Ltd.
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

GType
binder_system_impl_get_type(void)
{
    /* Use the base type for testing */
    return BINDER_SYSTEM_TYPE;
}

static
void
test_inc_cb(
    BinderSystem* system,
    void* user_data)
{
    (*((int*)user_data))++;
}

/*==========================================================================*
 * null
 *==========================================================================*/

static
void
test_null()
{
    BinderSystem* system = binder_system_new();

    g_assert(!binder_system_ref(NULL));
    binder_system_unref(NULL);
    g_assert(!binder_system_add_battery_state_handler(NULL, NULL, NULL));
    g_assert(!binder_system_add_battery_state_handler(system, NULL, NULL));
    g_assert(!binder_system_add_charger_state_handler(NULL, NULL, NULL));
    g_assert(!binder_system_add_charger_state_handler(system, NULL, NULL));
    g_assert(!binder_system_add_display_state_handler(NULL, NULL, NULL));
    g_assert(!binder_system_add_display_state_handler(system, NULL, NULL));
    binder_system_remove_handler(NULL, 0);
    binder_system_remove_handler(system, 0);
    binder_system_remove_handlers(NULL, NULL, 0);
    binder_system_remove_handlers(system, NULL, 0);
    binder_system_unref(system);
}

/*==========================================================================*
 * basic
 *==========================================================================*/

static
void
test_basic()
{
    BinderSystem* system = binder_system_new();

    /* The same instance is returned if we call binder_system_new() again */
    g_assert(binder_system_new() == system); /* ref => 2 */
    g_assert(binder_system_ref(system) == system); /* ref => 3 */
    binder_system_unref(system);
    binder_system_unref(system);
    binder_system_unref(system);
}

/*==========================================================================*
 * signals
 *==========================================================================*/

static
void
test_signals()
{
    BinderSystem* system = binder_system_new();
    gulong id[3];
    int i, n;
    static void (*notify[3])(BinderSystem* system) = {
        binder_system_impl_battery_state_changed,
        binder_system_impl_charger_state_changed,
        binder_system_impl_display_state_changed
    };

    id[0] = binder_system_add_battery_state_handler(system, test_inc_cb, &n);
    id[1] = binder_system_add_charger_state_handler(system, test_inc_cb, &n);
    id[2] = binder_system_add_display_state_handler(system, test_inc_cb, &n);

    for (i = 0; i < 3; i++) {
        g_assert_cmpuint(id[i], != ,0);
        n = 0;
        notify[i](system);
        g_assert_cmpint(n, == ,1); /* The handler was called */
        binder_system_remove_handler(system, id[i]);
        notify[i](system);
        g_assert_cmpint(n, == ,1); /* The handler wasn't called */
    }

    binder_system_unref(system);
}

/*==========================================================================*
 * Main
 *==========================================================================*/

#define TEST_PREFIX "/system/"
#define TEST_(t) TEST_PREFIX t

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func(TEST_("null"), test_null);
    g_test_add_func(TEST_("basic"), test_basic);
    g_test_add_func(TEST_("signals"), test_signals);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
