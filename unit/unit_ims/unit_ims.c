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

#define binder_ims_reg_add_property_handler test_add_property_handler
#include "binder_ims.c"

struct ofono_ims {
    BinderImsRegPropertyFunc changed;
    enum ofono_ims_registration_technology technology;
    gboolean registered;
    guint status_count;
    guint technology_count;
};

void
ofono_dbg(
    const struct ofono_debug_desc* desc,
    const char* format,
    ...)
{
}

gulong
binder_ims_reg_add_property_handler(
    BinderImsReg* ims,
    BINDER_IMS_REG_PROPERTY property,
    BinderImsRegPropertyFunc callback,
    void* user_data)
{
    BinderIms* self = user_data;

    g_assert_cmpint(property, == ,BINDER_IMS_REG_PROPERTY_ANY);
    self->handle->changed = callback;
    return 1;
}

void
ofono_ims_register(
    struct ofono_ims* ims)
{
    /* The initial status callback only passes registration and capabilities. */
    ims->registered = TRUE;
}

void
ofono_ims_status_notify(
    struct ofono_ims* ims,
    int registered,
    int caps)
{
    ims->status_count++;
    ims->registered = registered;
}

void
ofono_ims_registration_technology_notify(
    struct ofono_ims* ims,
    enum ofono_ims_registration_technology technology)
{
    ims->technology_count++;
    ims->technology = technology;
}

static
void
test_registered(
    void)
{
    struct ofono_ims ims = { 0 };
    BinderImsReg reg = {
        .registered = TRUE,
        .registration_technology = BINDER_EXT_IMS_REGISTRATION_TECHNOLOGY_IWLAN
    };
    BinderIms self = { .handle = &ims, .ims = &reg, .start_id = 1 };

    binder_ims_start(&self);
    g_assert_cmpuint(ims.status_count, == ,0);
    g_assert_cmpuint(ims.technology_count, == ,1);
    g_assert_cmpint(ims.technology, == ,OFONO_IMS_REGISTRATION_TECHNOLOGY_IWLAN);

    reg.registration_technology = BINDER_EXT_IMS_REGISTRATION_TECHNOLOGY_CELLULAR;
    ims.changed(&reg, BINDER_IMS_REG_PROPERTY_REGISTRATION_TECHNOLOGY, &self);
    g_assert(ims.registered);
    g_assert_cmpuint(ims.status_count, == ,0);
    g_assert_cmpuint(ims.technology_count, == ,2);
    g_assert_cmpint(ims.technology, == ,OFONO_IMS_REGISTRATION_TECHNOLOGY_CELLULAR);

    reg.registered = FALSE;
    ims.changed(&reg, BINDER_IMS_REG_PROPERTY_REGISTERED, &self);
    g_assert(!ims.registered);
    g_assert_cmpuint(ims.status_count, == ,1);
    g_assert_cmpuint(ims.technology_count, == ,2);
    reg.registration_technology = BINDER_EXT_IMS_REGISTRATION_TECHNOLOGY_UNKNOWN;
    ims.changed(&reg, BINDER_IMS_REG_PROPERTY_REGISTRATION_TECHNOLOGY, &self);
    g_assert_cmpuint(ims.status_count, == ,1);
    g_assert_cmpuint(ims.technology_count, == ,3);
    g_assert_cmpint(ims.technology, == ,OFONO_IMS_REGISTRATION_TECHNOLOGY_UNKNOWN);
}

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/ims/registered", test_registered);
    return g_test_run();
}
