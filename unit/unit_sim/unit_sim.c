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

/* What binder_sim.c tells oFono about the SIM as the card status changes */

#include "binder_sim.c"

#include <gutil_log.h>

GLOG_MODULE_DEFINE("unit_sim");

#define TEST_PREFIX "/sim/"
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
    guint inserted; /* ofono_sim_inserted_notify(TRUE) calls */
    guint removed;  /* ofono_sim_inserted_notify(FALSE) calls */
    guint errors;   /* ofono_error() calls */
    void* sim_data; /* ofono_sim_get_data() */
} test;

/*==========================================================================*
 * Stubs for the oFono core
 *==========================================================================*/

void ofono_dbg(const struct ofono_debug_desc* desc,
    const char* format, ...) {}
void ofono_info(const char* format, ...) {}
void ofono_warn(const char* format, ...) {}
void ofono_error(const char* format, ...) { test.errors++; }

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

void
ofono_sim_inserted_notify(
    struct ofono_sim* sim,
    ofono_bool_t inserted)
{
    if (inserted) {
        test.inserted++;
    } else {
        test.removed++;
    }
}

/* Nothing else in the oFono core is reached by these tests */
#define TEST_NOT_REACHED(ret) \
    do { g_assert_not_reached(); return ret; } while (0)

unsigned int ofono_get_ef_path_2g(unsigned short id, unsigned char path[])
    { TEST_NOT_REACHED(0); }
unsigned int ofono_get_ef_path_3g(unsigned short id, unsigned char path[])
    { TEST_NOT_REACHED(0); }
void* ofono_modem_get_data(struct ofono_modem* modem)
    { TEST_NOT_REACHED(NULL); }
const char* ofono_modem_get_path(struct ofono_modem* modem)
    { TEST_NOT_REACHED(NULL); }
ofono_bool_t ofono_parse_get_response_2g(const void* response,
    unsigned int len, unsigned int* file_len, unsigned int* record_len,
    unsigned int* structure, unsigned char* access,
    unsigned char* file_status)
    { TEST_NOT_REACHED(FALSE); }
ofono_bool_t ofono_parse_get_response_3g(const void* response,
    unsigned int len, unsigned int* file_len, unsigned int* record_len,
    unsigned int* structure, unsigned char* access, unsigned short* efid)
    { TEST_NOT_REACHED(FALSE); }
void* ofono_sim_get_data(struct ofono_sim* sim)
    { return test.sim_data; }
enum ofono_sim_state ofono_sim_get_state(struct ofono_sim* sim)
    { TEST_NOT_REACHED(OFONO_SIM_STATE_NOT_PRESENT); }
void ofono_sim_initialized_notify(struct ofono_sim* sim)
    { g_assert_not_reached(); }
enum ofono_sim_password_type ofono_sim_puk2pin(
    enum ofono_sim_password_type type)
    { TEST_NOT_REACHED(OFONO_SIM_PASSWORD_INVALID); }
void ofono_sim_refresh_full(struct ofono_sim* sim)
    { g_assert_not_reached(); }
void ofono_sim_register(struct ofono_sim* sim)
    { g_assert_not_reached(); }
void ofono_sim_set_active_card_slot(struct ofono_sim* sim, unsigned int val)
    { g_assert_not_reached(); }
void ofono_sim_set_card_slot_count(struct ofono_sim* sim, unsigned int val)
    { g_assert_not_reached(); }
void ofono_sim_set_data(struct ofono_sim* sim, void* data)
    { test.sim_data = data; }
int ofono_sim_driver_register_version(const struct ofono_sim_driver* d,
    int version)
    { TEST_NOT_REACHED(0); }
void ofono_sim_driver_unregister(const struct ofono_sim_driver* d)
    { g_assert_not_reached(); }
unsigned long ofono_watch_add_sim_state_changed_handler(struct ofono_watch* w,
    ofono_watch_cb_t cb, void* user_data)
    { TEST_NOT_REACHED(0); }
struct ofono_watch* ofono_watch_new(const char* path)
    { TEST_NOT_REACHED(NULL); }
void ofono_watch_remove_handler(struct ofono_watch* w, unsigned long id)
    { g_assert_not_reached(); }
void ofono_watch_unref(struct ofono_watch* w)
    { g_assert_not_reached(); }

/*==========================================================================*
 * Fake libgbinder-radio, enough for binder_sim_card to come up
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
    req->refcount++;
    g_ptr_array_add(test.pending, req);
    return TRUE;
}

RadioRequest*
radio_request_try_submit(
    RadioRequest* req)
{
    radio_request_submit(req);
    return req;
}

void
radio_request_drop(
    RadioRequest* req)
{
    if (req) {
        /*
         * Cancel it if it's still pending. The caller's ref is still
         * held then, so dropping the pending one doesn't free it.
         */
        if (g_ptr_array_remove(test.pending, req)) {
            g_assert_cmpint(req->refcount, >, 1);
            req->refcount--;
        }
        radio_request_unref(req);
    }
}

gboolean radio_request_retry(RadioRequest* req)
    { return TRUE; }
void radio_request_set_timeout(RadioRequest* req, guint ms)
    {}
void radio_request_set_retry(RadioRequest* req, guint ms, int count)
    {}
void radio_request_set_retry_func(RadioRequest* req,
    RadioRequestRetryFunc retry)
    {}
void radio_request_set_blocking(RadioRequest* req, gboolean blocking)
    {}

RadioRequestGroup*
radio_request_group_new(
    RadioClient* client)
{
    TestRequestGroup* group = g_new0(TestRequestGroup, 1);

    group->pub.client = client;
    return &group->pub;
}

void radio_request_group_unref(RadioRequestGroup* group)
    { g_free(TEST_GROUP(group)); }
void radio_request_group_cancel(RadioRequestGroup* group)
    {}
RADIO_BLOCK radio_request_group_block_status(RadioRequestGroup* group)
    { return TEST_GROUP(group)->block; }
RADIO_BLOCK radio_request_group_block(RadioRequestGroup* group)
    { return (TEST_GROUP(group)->block = RADIO_BLOCK_ACQUIRED); }
void radio_request_group_unblock(RadioRequestGroup* group)
    { TEST_GROUP(group)->block = RADIO_BLOCK_NONE; }

RADIO_AIDL_INTERFACE radio_client_aidl_interface(RadioClient* client)
    { return RADIO_AIDL_INTERFACE_NONE; }
RADIO_INTERFACE radio_client_interface(RadioClient* client)
    { return RADIO_INTERFACE_1_4; }
gulong radio_client_add_indication_handler(RadioClient* client,
    RADIO_IND code, RadioClientIndicationFunc func, gpointer user_data)
    { return 1; }

void
radio_client_remove_handlers(
    RadioClient* client,
    gulong* ids,
    int count)
{
    memset(ids, 0, sizeof(*ids) * count);
}

RadioConfig* radio_config_new(void)
    { TEST_NOT_REACHED(NULL); }
void radio_config_unref(RadioConfig* config)
    { g_assert_not_reached(); }
RADIO_INTERFACE_TYPE radio_config_interface_type(RadioConfig* config)
    { TEST_NOT_REACHED(RADIO_INTERFACE_TYPE_NONE); }
RadioRequest* radio_config_request_new(RadioConfig* config,
    RADIO_CONFIG_REQ code, GBinderWriter* args,
    RadioConfigRequestCompleteFunc complete, GDestroyNotify destroy,
    void* user_data)
    { TEST_NOT_REACHED(NULL); }

/*==========================================================================*
 * The SIM under test
 *==========================================================================*/

typedef struct test_setup {
    RadioClient client;
    BinderSimCard* card;
    BinderSim* self;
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
    setup->self = g_new0(BinderSim, 1);
    setup->self->card = setup->card;
    binder_sim_invalidate_passwd_state(setup->self);
}

static
void
test_setup_deinit(
    TestSetup* setup)
{
    binder_sim_card_unref(setup->card);
    g_free(setup->self);
    g_assert_cmpuint(test.pending->len, ==, 0);
    g_ptr_array_free(test.pending, TRUE);
}

/* As binder_sim_card leaves it: apps in the same block, the USIM picked */
static
void
test_card_status(
    TestSetup* setup,
    RADIO_CARD_STATE card_state,
    guint num_apps)
{
    BinderSimCard* card = setup->card;
    BinderSimCardStatus* status = g_malloc0(sizeof(BinderSimCardStatus) +
        num_apps * sizeof(BinderSimCardApp));

    status->card_state = card_state;
    status->pin_state = RADIO_PIN_STATE_UNKNOWN;
    status->gsm_umts_index = num_apps ? 0 : -1;
    status->ims_index = -1;
    status->num_apps = num_apps;
    if (num_apps) {
        status->apps = (BinderSimCardApp*)(status + 1);
        status->apps[0].app_type = RADIO_APP_TYPE_USIM;
        status->apps[0].app_state = RADIO_APP_STATE_READY;
    }

    g_free(card->status);
    card->status = status;
    card->app = num_apps ? status->apps : NULL;
    binder_sim_status_changed_cb(card, setup->self);
}

/*==========================================================================*
 * Tests
 *==========================================================================*/

/* A SIM shows up, and is reported once */
static
void
test_inserted(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 1);
    g_assert_cmpuint(test.inserted, ==, 1);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 1);
    g_assert_cmpuint(test.inserted, ==, 1);
    g_assert_cmpuint(test.removed, ==, 0);
    test_setup_deinit(&setup);
}

/* The SIM is taken out */
static
void
test_removed(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 1);
    test_card_status(&setup, RADIO_CARD_STATE_ABSENT, 0);
    g_assert_cmpuint(test.inserted, ==, 1);
    g_assert_cmpuint(test.removed, ==, 1);
    test_setup_deinit(&setup);
}

/* A blank eSIM is a SIM with no apps */
static
void
test_no_apps(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 0);
    g_assert_cmpuint(test.inserted, ==, 1);
    g_assert_cmpuint(test.removed, ==, 0);
    test_setup_deinit(&setup);
}

/* The apps come and go, the card stays */
static
void
test_apps_gone(
    void)
{
    TestSetup setup;

    test_setup_init(&setup);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 1);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 0);
    test_card_status(&setup, RADIO_CARD_STATE_PRESENT, 1);
    g_assert_cmpuint(test.inserted, ==, 1);
    g_assert_cmpuint(test.removed, ==, 0);

    test_card_status(&setup, RADIO_CARD_STATE_ABSENT, 0);
    g_assert_cmpuint(test.removed, ==, 1);
    test_setup_deinit(&setup);
}


/*==========================================================================*
 * Logical channel APDUs and their GET RESPONSE chains
 *==========================================================================*/

static
void
test_setup_driver(
    TestSetup* setup)
{
    setup->self->g = radio_request_group_new(&setup->client);
    ofono_sim_set_data(NULL, setup->self);
}

static
void
test_teardown_driver(
    TestSetup* setup)
{
    radio_request_group_unref(setup->self->g);
}

/* How many requests with this code are pending */
static
guint
test_pending(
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

static struct test_apdu {
    guint calls;
    enum ofono_error_type error;
    GByteArray* resp;
    guint sent;     /* APDUs written for the modem */
    int last_ins;   /* and the last one's INS and P3 */
    int last_p3;
} apdu;

/* The HIDL flavour, but writing nothing: these tests have no binder */
static BinderSimApi test_apdu_api;

static
void
test_apdu_write_args(
    GBinderWriter* args,
    BinderSimSessionCbData* cbd,
    int ins,
    int p1,
    int p2,
    int p3,
    const char* hex_data)
{
    g_assert_cmpint(cbd->channel, ==, 1);
    g_assert_cmpint(cbd->cla, ==, 0x81);
    apdu.sent++;
    apdu.last_ins = ins;
    apdu.last_p3 = p3;
}

static
void
test_apdu_done(
    const struct ofono_error* error,
    const unsigned char* resp,
    unsigned int len,
    void* data)
{
    g_assert(data == &apdu);
    apdu.calls++;
    apdu.error = error->type;
    g_byte_array_set_size(apdu.resp, 0);
    if (len) {
        g_byte_array_append(apdu.resp, resp, len);
    }
}

static
void
test_apdu_setup(
    TestSetup* setup)
{
    test_setup_init(setup);
    test_setup_driver(setup);
    test_apdu_api = binder_sim_api_hidl;
    test_apdu_api.write_icc_transmit_apdu_logical_channel_args =
        test_apdu_write_args;
    setup->self->api = &test_apdu_api;
    memset(&apdu, 0, sizeof(apdu));
    apdu.resp = g_byte_array_new();
}

static
void
test_apdu_teardown(
    TestSetup* setup)
{
    g_byte_array_free(apdu.resp, TRUE);
    test_teardown_driver(setup);
    test_setup_deinit(setup);
}

/* Sends ES10x STORE DATA (81 E2 91 00 03 BF 2E 00) on channel 1 */
static
void
test_apdu_send(
    void)
{
    static const guchar pdu[] = { 0x81, 0xE2, 0x91, 0x00, 0x03,
        0xBF, 0x2E, 0x00 };

    binder_sim_driver.logical_access(NULL, 1, pdu, sizeof(pdu),
        test_apdu_done, &apdu);
}

#define TEST_APDU_REQ (binder_sim_api_hidl.icc_transmit_apdu_logical_channel_req)

/* The card answers the one pending APDU with this */
static
void
test_apdu_answer(
    guint sw1,
    guint sw2,
    guint8 first,
    guint len)
{
    guint i;

    for (i = 0; i < test.pending->len; i++) {
        RadioRequest* req = g_ptr_array_index(test.pending, i);

        if (req->code == TEST_APDU_REQ) {
            BinderSimIoResponse res;
            guint8* data = g_malloc(len ? len : 1);
            guint k;

            for (k = 0; k < len; k++) {
                data[k] = (guint8) (first + k);
            }
            memset(&res, 0, sizeof(res));
            res.sw1 = sw1;
            res.sw2 = sw2;
            res.data = data;
            res.data_len = len;
            g_ptr_array_remove_index(test.pending, i);
            binder_sim_logical_access_response(req->user_data, &res);
            radio_request_unref(req);
            g_free(data);
            return;
        }
    }
    g_assert_not_reached();
}

/* The response is one run of bytes counting up from first, then SW */
static
void
test_apdu_check(
    guint8 first,
    guint len,
    guint sw1,
    guint sw2)
{
    guint k;

    g_assert_cmpuint(apdu.calls, ==, 1);
    g_assert_cmpint(apdu.error, ==, OFONO_ERROR_TYPE_NO_ERROR);
    g_assert_cmpuint(apdu.resp->len, ==, len + 2);
    for (k = 0; k < len; k++) {
        g_assert_cmpuint(apdu.resp->data[k], ==, (guint8) (first + k));
    }
    g_assert_cmpuint(apdu.resp->data[len], ==, sw1);
    g_assert_cmpuint(apdu.resp->data[len + 1], ==, sw2);
}

/* A short answer comes straight back, status word last */
static
void
test_apdu_short(
    void)
{
    TestSetup setup;

    test_apdu_setup(&setup);
    test_apdu_send();
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 1);
    test_apdu_answer(0x90, 0x00, 0x10, 21);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 0);
    g_assert_cmpuint(apdu.sent, ==, 1);
    test_apdu_check(0x10, 21, 0x90, 0x00);
    test_apdu_teardown(&setup);
}

/* An error status with no data is passed on as it is */
static
void
test_apdu_error_status(
    void)
{
    TestSetup setup;

    test_apdu_setup(&setup);
    test_apdu_send();
    test_apdu_answer(0x6A, 0x82, 0, 0);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 0);
    test_apdu_check(0, 0, 0x6A, 0x82);
    test_apdu_teardown(&setup);
}

/*
 * What the sargo's modem does with an eUICC's AuthenticateServer answer:
 * 61 00, then GET RESPONSEs that each bring 256 bytes and 61 xx, and a
 * last one with the rest and 90 00. Every piece must arrive, in order,
 * and oFono must be answered once.
 */
static
void
test_apdu_chain(
    void)
{
    TestSetup setup;

    test_apdu_setup(&setup);
    test_apdu_send();
    test_apdu_answer(0x61, 0x00, 0, 0);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 1);
    test_apdu_answer(0x61, 0x00, 0, 256);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 1);
    test_apdu_answer(0x61, 0x00, 0, 256);   /* bytes 256.. wrap to 0.. */
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 1);
    test_apdu_answer(0x61, 0xD2, 0, 256);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 1);
    g_assert_cmpuint(apdu.calls, ==, 0);
    /* The command, then four GET RESPONSEs, the last asking for D2 */
    g_assert_cmpuint(apdu.sent, ==, 5);
    g_assert_cmpint(apdu.last_ins, ==, CMD_GET_RESPONSE);
    g_assert_cmpint(apdu.last_p3, ==, 0xD2);
    test_apdu_answer(0x90, 0x00, 0, 0xD2);
    g_assert_cmpuint(test_pending(TEST_APDU_REQ), ==, 0);
    /* 3 x 256 + 210, the counting restarts every 256 by construction */
    test_apdu_check(0, 3 * 256 + 0xD2, 0x90, 0x00);
    test_apdu_teardown(&setup);
}

/* A modem that hands back data along with the first 61 xx keeps it */
static
void
test_apdu_data_with_first_61(
    void)
{
    TestSetup setup;

    test_apdu_setup(&setup);
    test_apdu_send();
    test_apdu_answer(0x61, 0x04, 0x20, 4);
    test_apdu_answer(0x90, 0x00, 0x24, 4);
    test_apdu_check(0x20, 8, 0x90, 0x00);
    test_apdu_teardown(&setup);
}

/* A card that never stops saying 61 xx is given up on, once */
static
void
test_apdu_endless(
    void)
{
    TestSetup setup;
    guint n = 0;

    test_apdu_setup(&setup);
    test_apdu_send();
    test_apdu_answer(0x61, 0x00, 0, 0);
    while (test_pending(TEST_APDU_REQ)) {
        test_apdu_answer(0x61, 0x00, 0, 256);
        g_assert_cmpuint(++n, <, 1000);
    }
    g_assert_cmpuint(apdu.calls, ==, 1);
    g_assert_cmpint(apdu.error, ==, OFONO_ERROR_TYPE_FAILURE);
    g_assert_cmpuint(test.errors, ==, 1);
    test_apdu_teardown(&setup);
}

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    gutil_log_default.level = g_test_verbose() ?
        GLOG_LEVEL_VERBOSE : GLOG_LEVEL_NONE;
    gutil_log_timestamp = FALSE;

    g_test_add_func(TEST_("inserted"), test_inserted);
    g_test_add_func(TEST_("removed"), test_removed);
    g_test_add_func(TEST_("no_apps"), test_no_apps);
    g_test_add_func(TEST_("apps_gone"), test_apps_gone);
    g_test_add_func(TEST_("apdu_short"), test_apdu_short);
    g_test_add_func(TEST_("apdu_error_status"), test_apdu_error_status);
    g_test_add_func(TEST_("apdu_chain"), test_apdu_chain);
    g_test_add_func(TEST_("apdu_data_with_first_61"),
        test_apdu_data_with_first_61);
    g_test_add_func(TEST_("apdu_endless"), test_apdu_endless);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
