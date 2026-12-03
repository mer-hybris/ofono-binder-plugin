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

/* When the SIM status transaction lets the slot's other requests through */

#include "binder_sim_card.c"

#include <gutil_log.h>

GLOG_MODULE_DEFINE("unit_sim_card");

#define TEST_PREFIX "/sim_card/"
#define TEST_(t) TEST_PREFIX t

struct radio_request {
    int refcount;
    RADIO_REQ code;
    RadioRequestCompleteFunc complete;
    GDestroyNotify destroy;
    gpointer user_data;
};

typedef struct test_request_group {
    RadioRequestGroup pub;
    RADIO_BLOCK block;
} TestRequestGroup;

/* pub comes first, so a group is its TestRequestGroup */
#define TEST_GROUP(g) ((TestRequestGroup*)(g))

struct radio_client {
    int dummy;
};

static struct test_state {
    GPtrArray* pending; /* Submitted, not yet completed */
    BinderSimCardStatus* next_status; /* Returned by the next status read */
} test;

/*==========================================================================*
 * Stubs for the oFono core
 *==========================================================================*/

void
ofono_dbg(
    const struct ofono_debug_desc* desc,
    const char* format,
    ...)
{
}

void
ofono_warn(
    const char* format,
    ...)
{
}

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

/*==========================================================================*
 * Fake libgbinder-radio
 *==========================================================================*/

RadioRequest*
radio_request_new2(
    RadioRequestGroup* group,
    RADIO_REQ code,
    GBinderWriter* args,
    RadioRequestCompleteFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    RadioRequest* req = g_new0(RadioRequest, 1);

    if (args) {
        memset(args, 0, sizeof(*args));
    }
    req->refcount = 1;
    req->code = code;
    req->complete = complete;
    req->destroy = destroy;
    req->user_data = user_data;
    return req;
}

static
RadioRequest*
test_request_ref(
    RadioRequest* req)
{
    req->refcount++;
    return req;
}

void
radio_request_unref(
    RadioRequest* req)
{
    if (req && !--req->refcount) {
        if (req->destroy) {
            req->destroy(req->user_data);
        }
        g_free(req);
    }
}

gboolean
radio_request_submit(
    RadioRequest* req)
{
    if (req) {
        g_ptr_array_add(test.pending, test_request_ref(req));
        return TRUE;
    }
    return FALSE;
}

RadioRequest*
radio_request_try_submit(
    RadioRequest* req)
{
    if (radio_request_submit(req)) {
        return req;
    } else {
        radio_request_unref(req);
        return NULL;
    }
}

void
radio_request_drop(
    RadioRequest* req)
{
    if (req) {
        /* Cancel it if it's still pending, then drop the caller's ref */
        if (g_ptr_array_remove(test.pending, req)) {
            radio_request_unref(req);
        }
        radio_request_unref(req);
    }
}

gboolean
radio_request_retry(
    RadioRequest* req)
{
    return TRUE;
}

void
radio_request_set_timeout(
    RadioRequest* req,
    guint ms)
{
}

void
radio_request_set_retry(
    RadioRequest* req,
    guint delay_ms,
    int max_count)
{
}

RadioRequestGroup*
radio_request_group_new(
    RadioClient* client)
{
    TestRequestGroup* group = g_new0(TestRequestGroup, 1);

    group->pub.client = client;
    return &group->pub;
}

void
radio_request_group_unref(
    RadioRequestGroup* group)
{
    g_free(TEST_GROUP(group));
}

void
radio_request_group_cancel(
    RadioRequestGroup* group)
{
}

RADIO_BLOCK
radio_request_group_block_status(
    RadioRequestGroup* group)
{
    return TEST_GROUP(group)->block;
}

RADIO_BLOCK
radio_request_group_block(
    RadioRequestGroup* group)
{
    /* Nothing else is going on, the block is acquired right away */
    return (TEST_GROUP(group)->block = RADIO_BLOCK_ACQUIRED);
}

void
radio_request_group_unblock(
    RadioRequestGroup* group)
{
    TEST_GROUP(group)->block = RADIO_BLOCK_NONE;
}

RADIO_AIDL_INTERFACE
radio_client_aidl_interface(
    RadioClient* client)
{
    return RADIO_AIDL_INTERFACE_NONE;
}

gulong
radio_client_add_indication_handler(
    RadioClient* client,
    RADIO_IND code,
    RadioClientIndicationFunc func,
    gpointer user_data)
{
    return 1;
}

void
radio_client_remove_handlers(
    RadioClient* client,
    gulong* ids,
    int count)
{
    memset(ids, 0, sizeof(*ids) * count);
}

/*==========================================================================*
 * The card under test
 *==========================================================================*/

static
BinderSimCardStatus*
test_read_icc_card_status(
    GBinderReader* reader,
    RADIO_RESP resp)
{
    BinderSimCardStatus* status = test.next_status;

    test.next_status = NULL;
    return status;
}

static
void
test_write_set_uicc_subscription_args(
    GBinderWriter* writer,
    const RadioSelectUiccSub* sub)
{
}

/* The HIDL codes with a status parser that hands out test.next_status */
static const BinderSimCardApi test_api = {
    "test",
    RADIO_IND_SIM_STATUS_CHANGED,
    RADIO_IND_SUBSCRIPTION_STATUS_CHANGED,
    RADIO_REQ_GET_ICC_CARD_STATUS,
    test_read_icc_card_status,
    RADIO_REQ_SET_UICC_SUBSCRIPTION,
    test_write_set_uicc_subscription_args
};

/*
 * A status allocated the way binder_sim_card_status_free() frees it:
 * the apps in the same block as the status.
 */
static
BinderSimCardStatus*
test_status_new(
    RADIO_CARD_STATE card_state,
    int gsm_umts_index,
    guint num_apps,
    RADIO_APP_TYPE app_type)
{
    BinderSimCardStatus* status = g_malloc0(sizeof(BinderSimCardStatus) +
        num_apps * sizeof(BinderSimCardApp));
    guint i;

    status->card_state = card_state;
    status->pin_state = RADIO_PIN_STATE_UNKNOWN;
    status->gsm_umts_index = gsm_umts_index;
    status->ims_index = -1;
    status->num_apps = num_apps;
    if (num_apps) {
        status->apps = (BinderSimCardApp*)(status + 1);
        for (i = 0; i < num_apps; i++) {
            status->apps[i].app_type = app_type;
            status->apps[i].app_state = RADIO_APP_STATE_READY;
        }
    }
    return status;
}

typedef struct test_setup {
    RadioClient client;
    BinderSimCard* card;
    BinderSimCardObject* self;
} TestSetup;

static
void
test_setup_init(
    TestSetup* setup)
{
    memset(&test, 0, sizeof(test));
    test.pending = g_ptr_array_new();
    memset(setup, 0, sizeof(*setup));
    setup->card = binder_sim_card_new(&setup->client, 1);
    setup->self = THIS(setup->card);
    setup->self->api = &test_api;
}

static
void
test_setup_deinit(
    TestSetup* setup)
{
    binder_sim_card_unref(setup->card);
    g_assert_cmpuint(test.pending->len, ==, 0);
    g_ptr_array_free(test.pending, TRUE);
    g_free(test.next_status);
}

static
guint
test_pending_count(
    RADIO_REQ code)
{
    guint i, n = 0;

    for (i = 0; i < test.pending->len; i++) {
        const RadioRequest* req = g_ptr_array_index(test.pending, i);

        if (req->code == code) {
            n++;
        }
    }
    return n;
}

/* Complete the pending request with this code, successfully */
static
void
test_complete(
    RADIO_REQ code)
{
    guint i;

    for (i = 0; i < test.pending->len; i++) {
        RadioRequest* req = g_ptr_array_index(test.pending, i);

        if (req->code == code) {
            GBinderReader reader;

            memset(&reader, 0, sizeof(reader));
            g_ptr_array_remove_index(test.pending, i);
            req->complete(req, RADIO_TX_STATUS_OK, RADIO_RESP_NONE,
                RADIO_ERROR_NONE, &reader, req->user_data);
            radio_request_unref(req);
            return;
        }
    }
    g_assert_not_reached();
}

/* Answer the pending status query */
static
void
test_answer_status(
    BinderSimCardStatus* status)
{
    g_assert_cmpuint(test_pending_count(RADIO_REQ_GET_ICC_CARD_STATUS),
        ==, 1);
    g_free(test.next_status);
    test.next_status = status;
    test_complete(RADIO_REQ_GET_ICC_CARD_STATUS);
}

/* Fire the subscription start timer now instead of in 5 seconds */
static
void
test_sub_start_timeout(
    TestSetup* setup)
{
    BinderSimCardObject* self = setup->self;

    g_assert(self->sub_start_timer);
    g_source_remove(self->sub_start_timer);
    binder_sim_card_sub_start_timeout(self);
}

static
RADIO_BLOCK
test_block(
    TestSetup* setup)
{
    return radio_request_group_block_status(setup->self->g);
}

/*==========================================================================*
 * Tests
 *==========================================================================*/

/* No card: the status query was all there was to it */
static
void
test_absent(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);
    test_answer_status(test_status_new(RADIO_CARD_STATE_ABSENT, -1, 0,
        RADIO_APP_TYPE_UNKNOWN));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    g_assert(!setup.card->app);
    test_setup_deinit(&setup);
}

/* A SIM with its USIM app already active */
static
void
test_usim(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, 0, 1,
        RADIO_APP_TYPE_USIM));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    g_assert(setup.card->app);
    g_assert_cmpuint(test_pending_count(RADIO_REQ_SET_UICC_SUBSCRIPTION),
        ==, 0);
    test_setup_deinit(&setup);
}

/*
 * A USIM app that doesn't activate by itself. The card gets subscribed,
 * and nothing else may reach the slot until that is done.
 */
static
void
test_subscribe(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, -1, 1,
        RADIO_APP_TYPE_USIM));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);

    test_sub_start_timeout(&setup);
    g_assert_cmpuint(test_pending_count(RADIO_REQ_SET_UICC_SUBSCRIPTION),
        ==, 1);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);

    /* The subscription is done, but the app isn't active yet */
    test_complete(RADIO_REQ_SET_UICC_SUBSCRIPTION);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);

    /* Now it is */
    binder_sim_card_get_status(setup.self);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, 0, 1,
        RADIO_APP_TYPE_USIM));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    test_setup_deinit(&setup);
}

/* A blank eUICC: once it has had time to come up, unblock the slot */
static
void
test_no_apps(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, -1, 0,
        RADIO_APP_TYPE_UNKNOWN));

    /* The card has just appeared, give it time */
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);

    test_sub_start_timeout(&setup);
    g_assert_cmpuint(test_pending_count(RADIO_REQ_SET_UICC_SUBSCRIPTION),
        ==, 0);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    g_assert(!setup.card->app);

    /* Asking again with nothing changed doesn't block it for good */
    binder_sim_card_get_status(setup.self);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_ACQUIRED);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, -1, 0,
        RADIO_APP_TYPE_UNKNOWN));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    test_setup_deinit(&setup);
}

/* A profile gets enabled on the eUICC: its USIM app shows up later */
static
void
test_no_apps_then_usim(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, -1, 0,
        RADIO_APP_TYPE_UNKNOWN));
    test_sub_start_timeout(&setup);
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);

    binder_sim_card_get_status(setup.self);
    test_answer_status(test_status_new(RADIO_CARD_STATE_PRESENT, 0, 1,
        RADIO_APP_TYPE_USIM));
    g_assert_cmpint(test_block(&setup), ==, RADIO_BLOCK_NONE);
    g_assert(setup.card->app);
    test_setup_deinit(&setup);
}

/*==========================================================================*
 * Card status 1.5: the applications in their own list
 *==========================================================================*/

/* Hands out test_hidl_struct instead of reading a parcel */
static const void* test_hidl_struct;
static gsize test_hidl_struct_size;

const void*
gbinder_reader_read_hidl_struct1(
    GBinderReader* reader,
    gsize size)
{
    if (test_hidl_struct && size == test_hidl_struct_size) {
        const void* data = test_hidl_struct;

        test_hidl_struct = NULL;
        return data;
    }
    return NULL;
}

/* The card status as binder_sim_card_api_read_icc_card_status_hidl reads it */
static
BinderSimCardStatus*
test_read_status_1_5(
    const RadioCardStatus_1_5* radio_status)
{
    GBinderReader reader;

    memset(&reader, 0, sizeof(reader));
    test_hidl_struct = radio_status;
    test_hidl_struct_size = sizeof(*radio_status);
    return binder_sim_card_api_read_icc_card_status_hidl(&reader,
        RADIO_RESP_GET_ICC_CARD_STATUS_1_5);
}

/* An app in the 1.0 shape */
static
void
test_app_init(
    RadioAppStatus* app,
    RADIO_APP_TYPE type,
    RADIO_PERSO_SUBSTATE perso,
    const char* aid)
{
    memset(app, 0, sizeof(*app));
    app->appType = type;
    app->appState = RADIO_APP_STATE_READY;
    app->persoSubstate = perso;
    app->aid.data.str = aid;
    app->aid.len = strlen(aid);
    app->aid.owns_buffer = TRUE;
    app->label.data.str = "";
    app->pin1 = RADIO_PIN_STATE_ENABLED_VERIFIED;
    app->pin2 = RADIO_PIN_STATE_UNKNOWN;
}

/* A 1.5 card status around base_apps (1.0 list) and apps (1.5 list) */
static
void
test_status_1_5_init(
    RadioCardStatus_1_5* status,
    const RadioAppStatus* base_apps,
    guint base_count,
    const RadioAppStatus_1_5* apps,
    guint count)
{
    RadioCardStatus* base = &status->base.base;

    memset(status, 0, sizeof(*status));
    base->cardState = RADIO_CARD_STATE_PRESENT;
    base->universalPinState = RADIO_PIN_STATE_UNKNOWN;
    base->gsmUmtsSubscriptionAppIndex = 0;
    base->imsSubscriptionAppIndex = -1;
    base->apps.data.ptr = base_apps;
    base->apps.count = base_count;
    status->applications.data.ptr = apps;
    status->applications.count = count;
}

/* The RIL fills only the 1.5 list, as the q25's MediaTek RIL does */
static
void
test_status_1_5_apps(
    void)
{
    RadioAppStatus_1_5 apps[2];
    RadioCardStatus_1_5 radio_status;
    BinderSimCardStatus* status;

    memset(apps, 0, sizeof(apps));
    test_app_init(&apps[0].base, RADIO_APP_TYPE_USIM,
        RADIO_PERSO_SUBSTATE_UNKNOWN, "a0000000871002");
    apps[0].persoSubstate = RADIO_PERSO_SUBSTATE_READY;
    test_app_init(&apps[1].base, RADIO_APP_TYPE_ISIM,
        RADIO_PERSO_SUBSTATE_UNKNOWN, "a0000000871004");
    apps[1].persoSubstate = RADIO_PERSO_SUBSTATE_SIM_NETWORK;
    test_status_1_5_init(&radio_status, NULL, 0, apps, 2);

    status = test_read_status_1_5(&radio_status);
    g_assert_cmpuint(status->num_apps, ==, 2);
    g_assert_cmpint(status->card_state, ==, RADIO_CARD_STATE_PRESENT);
    g_assert_cmpint(status->gsm_umts_index, ==, 0);
    g_assert_cmpint(status->apps[0].app_type, ==, RADIO_APP_TYPE_USIM);
    g_assert_cmpint(status->apps[0].app_state, ==, RADIO_APP_STATE_READY);
    g_assert_cmpstr(status->apps[0].aid, ==, "a0000000871002");
    /* The 1.5 persoSubstate, not the one in the 1.0 part */
    g_assert_cmpint(status->apps[0].perso_substate, ==,
        RADIO_PERSO_SUBSTATE_READY);
    g_assert_cmpint(status->apps[0].pin1_state, ==,
        RADIO_PIN_STATE_ENABLED_VERIFIED);
    /* The second entry is a whole RadioAppStatus_1_5 further on */
    g_assert_cmpint(status->apps[1].app_type, ==, RADIO_APP_TYPE_ISIM);
    g_assert_cmpstr(status->apps[1].aid, ==, "a0000000871004");
    g_assert_cmpint(status->apps[1].perso_substate, ==,
        RADIO_PERSO_SUBSTATE_SIM_NETWORK);
    binder_sim_card_status_free(status);
}

/* A RIL that fills only the 1.0 list still works */
static
void
test_status_1_5_base_apps(
    void)
{
    RadioAppStatus base_apps[1];
    RadioCardStatus_1_5 radio_status;
    BinderSimCardStatus* status;

    test_app_init(&base_apps[0], RADIO_APP_TYPE_USIM,
        RADIO_PERSO_SUBSTATE_READY, "a0000000871002");
    test_status_1_5_init(&radio_status, base_apps, 1, NULL, 0);

    status = test_read_status_1_5(&radio_status);
    g_assert_cmpuint(status->num_apps, ==, 1);
    g_assert_cmpint(status->apps[0].app_type, ==, RADIO_APP_TYPE_USIM);
    g_assert_cmpstr(status->apps[0].aid, ==, "a0000000871002");
    binder_sim_card_status_free(status);
}

/* Both lists empty: a card without applications */
static
void
test_status_1_5_no_apps(
    void)
{
    RadioCardStatus_1_5 radio_status;
    BinderSimCardStatus* status;

    test_status_1_5_init(&radio_status, NULL, 0, NULL, 0);
    status = test_read_status_1_5(&radio_status);
    g_assert_cmpuint(status->num_apps, ==, 0);
    g_assert(!status->apps);
    binder_sim_card_status_free(status);
}

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    gutil_log_default.level = g_test_verbose() ?
        GLOG_LEVEL_VERBOSE : GLOG_LEVEL_NONE;
    gutil_log_timestamp = FALSE;

    g_test_add_func(TEST_("absent"), test_absent);
    g_test_add_func(TEST_("usim"), test_usim);
    g_test_add_func(TEST_("subscribe"), test_subscribe);
    g_test_add_func(TEST_("no_apps"), test_no_apps);
    g_test_add_func(TEST_("no_apps_then_usim"), test_no_apps_then_usim);
    g_test_add_func(TEST_("status_1_5_apps"), test_status_1_5_apps);
    g_test_add_func(TEST_("status_1_5_base_apps"), test_status_1_5_base_apps);
    g_test_add_func(TEST_("status_1_5_no_apps"), test_status_1_5_no_apps);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
