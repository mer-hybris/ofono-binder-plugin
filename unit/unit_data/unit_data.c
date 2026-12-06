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
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

/* How setupDataCall's arguments are written, from recorded writer calls */

#include "binder_data.c"

#include <ofono/watch.h>

#include <gutil_log.h>

GLOG_MODULE_DEFINE("unit_data");

#define TEST_(t) "/data/" t

static struct test_writer_log {
    GString* calls;        /* What was appended, in order */
    GSList* allocs;        /* gbinder_writer_malloc() memory */
    GSList* buffers;       /* Contents of each buffer object, in order */
    GSList* structs;       /* Contents of each appended struct, in order */
    GString* bools;        /* The value of each appended bool, 0 or 1 */
} test;

/*==========================================================================*
 * Recording GBinderWriter
 *==========================================================================*/

static
void
test_call(
    const char* format,
    ...) G_GNUC_PRINTF(1,2);

static
void
test_call(
    const char* format,
    ...)
{
    va_list va;

    if (test.calls->len) {
        g_string_append_c(test.calls, ' ');
    }
    va_start(va, format);
    g_string_append_vprintf(test.calls, format, va);
    va_end(va);
}

void*
gbinder_writer_malloc(
    GBinderWriter* writer,
    gsize size)
{
    void* ptr = g_malloc(size);

    test.allocs = g_slist_prepend(test.allocs, ptr);
    return ptr;
}

void*
gbinder_writer_malloc0(
    GBinderWriter* writer,
    gsize size)
{
    void* ptr = g_malloc0(size);

    test.allocs = g_slist_prepend(test.allocs, ptr);
    return ptr;
}

void
gbinder_writer_append_int32(
    GBinderWriter* writer,
    guint32 value)
{
    test_call("i32");
}

void
gbinder_writer_append_int8(
    GBinderWriter* writer,
    guint8 value)
{
    test_call("i8");
}

void
gbinder_writer_append_bool(
    GBinderWriter* writer,
    gboolean value)
{
    test_call("bool");
    g_string_append_c(test.bools, value ? '1' : '0');
}

void
gbinder_writer_append_string16(
    GBinderWriter* writer,
    const char* utf8)
{
    test_call("s16(%s)", utf8 ? utf8 : "null");
}

void
gbinder_writer_start_parcelable(
    GBinderWriter* writer,
    GBinderWriter* parcelable)
{
    test_call("{");
}

void
gbinder_writer_finish_parcelable(
    GBinderWriter* parcelable)
{
    test_call("}");
}

void
gbinder_writer_append_parcelable(
    GBinderWriter* writer,
    const void* buf,
    gsize len)
{
    test_call(buf ? "parcelable" : "nullp");
}

void
gbinder_writer_append_hidl_string_vec(
    GBinderWriter* writer,
    const char* data[],
    gssize count)
{
    test_call("strvec");
}

void
gbinder_writer_append_struct(
    GBinderWriter* writer,
    const void* ptr,
    const GBinderWriterType* type,
    const GBinderParent* parent)
{
    test_call("struct(%u)", (guint) type->size);
    test.structs = g_slist_append(test.structs,
        g_bytes_new(ptr, type->size));
}

guint
gbinder_writer_append_buffer_object(
    GBinderWriter* writer,
    const void* buf,
    gsize len)
{
    test_call("buf(%u)", (guint) len);
    test.buffers = g_slist_append(test.buffers, g_bytes_new(buf, len));
    return 0;
}

/*==========================================================================*
 * Stubs for what binder_data.c links against but the tests don't run
 *==========================================================================*/

void ofono_dbg(const struct ofono_debug_desc* desc,
    const char* format, ...) {}
void ofono_warn(const char* format, ...) {}
void ofono_error(const char* format, ...) {}

void
ofono_encode_hex(
    const void* in,
    unsigned int n,
    char out[])
{
    out[0] = 0;
}

enum ofono_radio_access_mode
ofono_radio_access_max_mode(
    enum ofono_radio_access_mode mask)
{
    return mask;
}

const char*
ofono_radio_access_mode_to_string(
    enum ofono_radio_access_mode m)
{
    return "";
}

const char*
ofono_access_technology_to_string(
    enum ofono_access_technology t)
{
    return "";
}

const char*
ofono_netreg_status_to_string(
    enum ofono_netreg_status status)
{
    return "";
}

const struct ofono_gprs_primary_context*
ofono_gprs_context_settings_by_type(
    struct ofono_gprs* gprs,
    enum ofono_gprs_context_type type)
{
    return NULL;
}

struct ofono_watch*
ofono_watch_new(
    const char* path)
{
    return NULL;
}

struct ofono_watch*
ofono_watch_ref(
    struct ofono_watch* w)
{
    return w;
}

void
ofono_watch_unref(
    struct ofono_watch* w)
{
}

unsigned long
ofono_watch_add_modem_changed_handler(
    struct ofono_watch* w,
    ofono_watch_cb_t cb,
    void* user_data)
{
    return 0;
}

unsigned long
ofono_watch_add_imsi_changed_handler(
    struct ofono_watch* w,
    ofono_watch_cb_t cb,
    void* user_data)
{
    return 0;
}

unsigned long
ofono_watch_add_gprs_changed_handler(
    struct ofono_watch* w,
    ofono_watch_cb_t cb,
    void* user_data)
{
    return 0;
}

unsigned long
ofono_watch_add_gprs_settings_changed_handler(
    struct ofono_watch* w,
    ofono_watch_gprs_settings_cb_t cb,
    void* user_data)
{
    return 0;
}

void
ofono_watch_remove_handlers(
    struct ofono_watch* w,
    unsigned long* ids,
    unsigned int count)
{
}

/*==========================================================================*
 * Tests
 *==========================================================================*/

static
void
test_start(
    void)
{
    memset(&test, 0, sizeof(test));
    test.calls = g_string_new(NULL);
    test.bools = g_string_new(NULL);
}

static
void
test_finish(
    void)
{
    g_string_free(test.calls, TRUE);
    g_string_free(test.bools, TRUE);
    g_slist_free_full(test.allocs, g_free);
    g_slist_free_full(test.buffers, (GDestroyNotify) g_bytes_unref);
    g_slist_free_full(test.structs, (GDestroyNotify) g_bytes_unref);
}

static
void
test_setup_init(
    BinderDataRequestSetup* setup,
    BinderDataProfileConfig* config)
{
    memset(setup, 0, sizeof(*setup));
    memset(config, 0, sizeof(*config));
    setup->apn = "internet";
    setup->proto = OFONO_GPRS_PROTO_IPV4V6;
    setup->auth_method = OFONO_GPRS_AUTH_METHOD_NONE;
}

static
gboolean
test_all_zero(
    GBytes* bytes)
{
    gsize i, size;
    const guint8* data = g_bytes_get_data(bytes, &size);

    for (i = 0; i < size; i++) {
        if (data[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

/* The arguments setupDataCall_1_5 has, written the 1.5 way */
static
void
test_setup_data_call_1_5(
    void)
{
    BinderDataRequestSetup setup;
    BinderDataProfileConfig config;
    GBinderWriter writer;

    test_start();
    test_setup_init(&setup, &config);
    memset(&writer, 0, sizeof(writer));
    binder_data_api_write_setup_data_call_args_hidl_1_5(&writer, &setup,
        &config, RADIO_TECH_LTE);
    g_assert_cmpstr(test.calls->str, == ,
        "i32 struct(112) bool i32 strvec strvec");
    test_finish();
}

/*
 * The slice info is a noinit buffer object; the traffic descriptor names
 * the APN as its DNN, as Android's DataConnection does
 */
static
void
test_setup_data_call_1_6(
    void)
{
    BinderDataRequestSetup setup;
    BinderDataProfileConfig config;
    GBinderWriter writer;
    const BinderDataOptionalTrafficDescriptor* td;
    GBytes* bytes;

    test_start();
    test_setup_init(&setup, &config);
    memset(&writer, 0, sizeof(writer));
    binder_data_api_write_setup_data_call_args_hidl_1_6(&writer, &setup,
        &config, RADIO_TECH_LTE);
    g_assert_cmpstr(test.calls->str, == ,
        "i32 struct(112) bool i32 strvec strvec i32 buf(24) struct(56) bool");
    g_assert_cmpuint(g_slist_length(test.buffers), == , 1);
    g_assert(test_all_zero(test.buffers->data));

    /* The profile, then the traffic descriptor */
    g_assert_cmpuint(g_slist_length(test.structs), == , 2);
    bytes = test.structs->next->data;
    g_assert_cmpuint(g_bytes_get_size(bytes), == , sizeof(*td));
    td = g_bytes_get_data(bytes, NULL);
    g_assert_cmpuint(td->discriminator, == , 1);
    g_assert_cmpuint(td->dnn_discriminator, == , 1);
    g_assert_cmpuint(td->dnn.len, == , strlen("internet"));
    g_assert_cmpstr(td->dnn.data.str, == , "internet");
    g_assert_cmpuint(td->os_app_id_discriminator, == , 0);
    g_assert_cmpuint(td->os_app_id.count, == , 0);
    test_finish();
}

/* With no APN there is no DNN, and the traffic descriptor stays noinit */
static
void
test_setup_data_call_1_6_no_apn(
    void)
{
    BinderDataRequestSetup setup;
    BinderDataProfileConfig config;
    GBinderWriter writer;

    test_start();
    test_setup_init(&setup, &config);
    setup.apn = "";
    memset(&writer, 0, sizeof(writer));
    binder_data_api_write_setup_data_call_args_hidl_1_6(&writer, &setup,
        &config, RADIO_TECH_LTE);
    g_assert_cmpstr(test.calls->str, == ,
        "i32 struct(112) bool i32 strvec strvec i32 buf(24) buf(56) bool");
    g_assert_cmpuint(g_slist_length(test.buffers), == , 2);
    g_assert(test_all_zero(test.buffers->data));
    g_assert(test_all_zero(test.buffers->next->data));
    test_finish();
}

/*
 * The AIDL DataProfileInfo's traffic descriptor names the APN as its DNN,
 * and the match-all rule is allowed, for the IMS APN as for any other
 */
static
void
test_setup_data_call_aidl(
    void)
{
    BinderDataRequestSetup setup;
    BinderDataProfileConfig config;
    GBinderWriter writer;

    test_start();
    test_setup_init(&setup, &config);
    setup.apn = "ims";
    setup.profile_id = RADIO_DATA_PROFILE_IMS;
    memset(&writer, 0, sizeof(writer));
    binder_data_api_write_setup_data_call_args_aidl(&writer, &setup,
        &config, RADIO_TECH_LTE);
    g_assert_cmpstr(test.calls->str, == , "i32 { i32 s16(ims) i32 i32 i32 "
        "s16(null) s16(null) i32 i32 i32 i32 bool i32 i32 i32 i32 "
        "bool bool bool { s16(ims) nullp } } "
        "bool i32 i32 i32 i32 nullp bool");
    /* enabled, preferred, persistent, alwaysOn, roamingAllowed, matchAll */
    g_assert_cmpstr(test.bools->str, == , "100011");
    test_finish();
}

/* With no APN the DNN is null; the match-all rule is still allowed */
static
void
test_setup_data_call_aidl_no_apn(
    void)
{
    BinderDataRequestSetup setup;
    BinderDataProfileConfig config;
    GBinderWriter writer;

    test_start();
    test_setup_init(&setup, &config);
    setup.apn = "";
    memset(&writer, 0, sizeof(writer));
    binder_data_api_write_setup_data_call_args_aidl(&writer, &setup,
        &config, RADIO_TECH_LTE);
    g_assert(strstr(test.calls->str, "{ s16(null) nullp }"));
    g_assert_cmpstr(test.bools->str, == , "100011");
    test_finish();
}

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    gutil_log_default.level = g_test_verbose() ?
        GLOG_LEVEL_VERBOSE : GLOG_LEVEL_NONE;
    gutil_log_timestamp = FALSE;
    g_test_add_func(TEST_("setup_data_call_1_5"), test_setup_data_call_1_5);
    g_test_add_func(TEST_("setup_data_call_1_6"), test_setup_data_call_1_6);
    g_test_add_func(TEST_("setup_data_call_1_6_no_apn"),
        test_setup_data_call_1_6_no_apn);
    g_test_add_func(TEST_("setup_data_call_aidl"), test_setup_data_call_aidl);
    g_test_add_func(TEST_("setup_data_call_aidl_no_apn"),
        test_setup_data_call_aidl_no_apn);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
