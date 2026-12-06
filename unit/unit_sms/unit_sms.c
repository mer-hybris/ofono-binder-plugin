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

/* binder_sms.c's send and status report paths, on a fake radio */

#include "binder_sms.c"

#include "binder_ext_sms_impl.h"

GLOG_MODULE_DEFINE("unit_sms");

/*==========================================================================*
 * Fake radio
 *==========================================================================*/

struct radio_request {
    int refcount;
    guint32 code;
    RadioRequestCompleteFunc complete;
    GDestroyNotify destroy;
    gpointer user_data;
};

typedef enum test_event {
    TEST_SUBMIT_DONE = 1,
    TEST_REPORT
} TEST_EVENT;

typedef struct test_context {
    RadioRequestGroup group;
    GSList* pending;         /* RadioRequest* */
    gboolean submit_fails;
    char hex[1024];

    /* IRadio sendSms answer, read by the test api */
    gint32 resp_msg_ref;
    gint32 resp_error;

    /* What happened, in order */
    TEST_EVENT events[32];
    guint event_count;
    int last_msg_ref;
    gboolean last_ok;
    guint reports;           /* ofono_sms_status_notify calls */
    guint report_acks;       /* Over the extension */
    guint radio_acks;        /* acknowledgeLastIncomingGsmSms */
    guint8 report_pdu[64];   /* What the radio indication carries */
    gsize report_pdu_len;
    guint8 last_report[64];
    int last_report_len;
    int first_report_mr;
} TestContext;

/* Offset of TP-MR in the status reports these tests use */
#define TEST_MR_AT 9

static TestContext test;

static
void
test_event(
    TEST_EVENT event)
{
    g_assert_cmpuint(test.event_count, <, G_N_ELEMENTS(test.events));
    test.events[test.event_count++] = event;
}

static
void
test_request_free(
    RadioRequest* req)
{
    if (req->destroy) {
        req->destroy(req->user_data);
    }
    g_free(req);
}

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

    req->refcount = 1;
    req->code = code;
    req->complete = complete;
    req->destroy = destroy;
    req->user_data = user_data;
    return req;
}

gboolean
radio_request_submit(
    RadioRequest* req)
{
    if (req->code == RADIO_REQ_ACKNOWLEDGE_LAST_INCOMING_GSM_SMS) {
        test.radio_acks++;
    }
    if (test.submit_fails) {
        return FALSE;
    }
    if (req->complete) {
        req->refcount++;
        test.pending = g_slist_append(test.pending, req);
    }
    return TRUE;
}

void
radio_request_unref(
    RadioRequest* req)
{
    if (req && !--req->refcount) {
        test_request_free(req);
    }
}

void
radio_request_group_cancel(
    RadioRequestGroup* group)
{
    GSList* l = test.pending;

    test.pending = NULL;
    g_slist_free_full(l, (GDestroyNotify) radio_request_unref);
}

void
radio_request_group_unref(
    RadioRequestGroup* group)
{
}

void
radio_client_remove_handlers(
    RadioClient* client,
    gulong* ids,
    int count)
{
}

static
RadioRequest*
test_find_pending(
    guint32 code)
{
    GSList* l;

    for (l = test.pending; l; l = l->next) {
        RadioRequest* req = l->data;

        if (req->code == code) {
            return req;
        }
    }
    return NULL;
}

/* The IRadio sendSms answer */
static
void
test_respond_send_sms(
    RADIO_TX_STATUS status,
    RADIO_ERROR error)
{
    RadioRequest* req = test_find_pending(RADIO_REQ_SEND_SMS);
    GBinderReader reader;

    g_assert(req);
    memset(&reader, 0, sizeof(reader));
    test.pending = g_slist_remove(test.pending, req);
    req->complete(req, status, RADIO_RESP_SEND_SMS, error, &reader,
        req->user_data);
    radio_request_unref(req);
}

void*
gbinder_writer_malloc(
    GBinderWriter* writer,
    gsize size)
{
    g_assert_cmpuint(size, <=, sizeof(test.hex));
    return test.hex;
}

void
gbinder_writer_append_int32(
    GBinderWriter* writer,
    guint32 value)
{
}

void
gbinder_writer_append_bool(
    GBinderWriter* writer,
    gboolean value)
{
}

void
radio_request_set_retry(
    RadioRequest* req,
    guint delay_ms,
    int max_count)
{
}

static
const void*
test_read_byte_array(
    GBinderReader* reader,
    gsize* len)
{
    *len = test.report_pdu_len;
    return test.report_pdu;
}

static
void
test_write_send_sms_args(
    GBinderWriter* writer,
    const char* smsc,
    const char* tpdu_hex)
{
}

static
gboolean
test_read_send_sms_resp(
    GBinderReader* reader,
    gint32* message_ref,
    gint32* error_code)
{
    *message_ref = test.resp_msg_ref;
    *error_code = test.resp_error;
    return TRUE;
}

/*==========================================================================*
 * Fake oFono
 *==========================================================================*/

static gpointer test_sms_data;

void
ofono_sms_set_data(
    struct ofono_sms* sms,
    void* data)
{
    test_sms_data = data;
}

void*
ofono_sms_get_data(
    struct ofono_sms* sms)
{
    return test_sms_data;
}

void
ofono_sms_status_notify(
    struct ofono_sms* sms,
    const unsigned char* pdu,
    int len,
    int tpdu_len)
{
    if (!test.reports++) {
        test.first_report_mr = len > TEST_MR_AT ? pdu[TEST_MR_AT] : -1;
    }
    test_event(TEST_REPORT);
    g_assert_cmpint(len, <=, sizeof(test.last_report));
    memcpy(test.last_report, pdu, len);
    test.last_report_len = len;
}

void
ofono_sms_deliver_notify(
    struct ofono_sms* sms,
    const unsigned char* pdu,
    int len,
    int tpdu_len)
{
    g_assert_not_reached();
}

void
ofono_encode_hex(
    const void* in,
    unsigned int size,
    char* out)
{
    static const char hex[] = "0123456789ABCDEF";
    const guint8* bytes = in;
    unsigned int i;

    for (i = 0; i < size; i++) {
        *out++ = hex[bytes[i] >> 4];
        *out++ = hex[bytes[i] & 0xf];
    }
    *out = 0;
}

void ofono_dbg(const struct ofono_debug_desc* desc, const char* format, ...) {}

void
gbinder_reader_copy(
    GBinderReader* dest,
    const GBinderReader* src)
{
    memcpy(dest, src, sizeof(*dest));
}

void ofono_debug(const char* format, ...) {}


void
ofono_sim_context_free(
    struct ofono_sim_context* context)
{
    g_assert(!context);
}
void ofono_info(const char* format, ...) {}
void ofono_warn(const char* format, ...) {}
void ofono_error(const char* format, ...) {}

void
ofono_watch_unref(
    struct ofono_watch* watch)
{
}

/*==========================================================================*
 * Fake SMS extension
 *==========================================================================*/

typedef GObject TestExtSmsParent;
typedef GObjectClass TestExtSmsClass;
typedef struct test_ext_sms {
    TestExtSmsParent parent;
    guint send_id;
    guint last_send_id;
    guint sends;
    guint cancels;
    BinderExtSmsSendFunc complete;
    GDestroyNotify destroy;
    void* user_data;
} TestExtSms;

static void test_ext_sms_iface_init(BinderExtSmsInterface* iface);
G_DEFINE_TYPE_WITH_CODE(TestExtSms, test_ext_sms, G_TYPE_OBJECT,
G_IMPLEMENT_INTERFACE(BINDER_EXT_TYPE_SMS, test_ext_sms_iface_init))
#define TEST_TYPE_EXT_SMS test_ext_sms_get_type()
#define TEST_EXT_SMS(obj) G_TYPE_CHECK_INSTANCE_CAST(obj, \
    TEST_TYPE_EXT_SMS, TestExtSms)

static
void
test_ext_sms_drop(
    TestExtSms* self)
{
    GDestroyNotify destroy = self->destroy;
    void* user_data = self->user_data;

    self->send_id = 0;
    self->complete = NULL;
    self->destroy = NULL;
    self->user_data = NULL;
    if (destroy) {
        destroy(user_data);
    }
}

static
guint
test_ext_sms_send(
    BinderExtSms* ext,
    const char* smsc,
    const void* pdu,
    gsize pdu_len,
    guint msg_ref,
    BINDER_EXT_SMS_SEND_FLAGS flags,
    BinderExtSmsSendFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    TestExtSms* self = TEST_EXT_SMS(ext);

    g_assert(!self->send_id);
    self->sends++;
    self->send_id = ++self->last_send_id;
    self->complete = complete;
    self->destroy = destroy;
    self->user_data = user_data;
    return self->send_id;
}

static
void
test_ext_sms_cancel(
    BinderExtSms* ext,
    guint id)
{
    TestExtSms* self = TEST_EXT_SMS(ext);

    if (id && id == self->send_id) {
        self->cancels++;
        test_ext_sms_drop(self);
    }
}

static
void
test_ext_sms_ack_report(
    BinderExtSms* ext,
    guint msg_ref,
    gboolean ok)
{
    g_assert(ok);
    test.report_acks++;
}

static
void
test_ext_sms_remove_handler(
    BinderExtSms* ext,
    gulong id)
{
}

static
void
test_ext_sms_complete(
    TestExtSms* self,
    BINDER_EXT_SMS_SEND_RESULT result,
    guint msg_ref)
{
    BinderExtSmsSendFunc complete = self->complete;

    g_assert(complete);
    complete(BINDER_EXT_SMS(self), result, msg_ref, self->user_data);
    test_ext_sms_drop(self);
}

static
void
test_ext_sms_iface_init(
    BinderExtSmsInterface* iface)
{
    iface->version = BINDER_EXT_SMS_INTERFACE_VERSION;
    iface->send = test_ext_sms_send;
    iface->cancel = test_ext_sms_cancel;
    iface->ack_report = test_ext_sms_ack_report;
    iface->remove_handler = test_ext_sms_remove_handler;
}

static
void
test_ext_sms_init(
    TestExtSms* self)
{
}

static
void
test_ext_sms_class_init(
    TestExtSmsClass* klass)
{
}

/*==========================================================================*
 * Common
 *==========================================================================*/

/* Status report for message reference 94 (0x5E), as the Q25 got it */
static const guint8 test_report_pdu[] = {
    0x07, 0x91, 0x13, 0x26, 0x04, 0x00, 0x00, 0xf2, /* SMSC */
    0x06, 0x5e, 0x0b, 0x91, 0x13, 0x16, 0x52, 0x64, 0x06, 0xf6,
    0x62, 0x11, 0x92, 0x90, 0x82, 0x60, 0x40, 0x62, 0x11, 0x92,
    0x90, 0x82, 0x70, 0x40, 0x00
};

/* Any submit PDU: no SMSC (zero length), then a TPDU */
static const guint8 test_submit_pdu[] = {
    0x00, 0x31, 0x00, 0x0b, 0x91, 0x13, 0x16, 0x52, 0x64, 0x06, 0xf6,
    0x00, 0x00, 0xa7, 0x01, 0x41
};

static struct ofono_sms* const test_sms = (struct ofono_sms*) &test;
static BinderSmsApi test_api;
static TestExtSms* test_ext;

static
void
test_submit_cb(
    const struct ofono_error* error,
    int mr,
    void* data)
{
    g_assert(data == &test);
    test_event(TEST_SUBMIT_DONE);
    test.last_ok = (error->type == OFONO_ERROR_TYPE_NO_ERROR);
    test.last_msg_ref = mr;
}

static
BinderSms*
test_start(
    gboolean with_ext)
{
    BinderSms* self = g_new0(BinderSms, 1);

    memset(&test, 0, sizeof(test));
    test_api = binder_sms_api_hidl;
    test_api.write_send_sms_args = test_write_send_sms_args;
    test_api.read_send_sms_resp = test_read_send_sms_resp;
    test_api.read_byte_array = test_read_byte_array;

    self->log_prefix = g_strdup("");
    self->sms = test_sms;
    self->api = &test_api;
    self->g = &test.group;
    if (with_ext) {
        test_ext = g_object_new(TEST_TYPE_EXT_SMS, NULL);
        self->sms_ext = BINDER_EXT_SMS(test_ext);
    } else {
        test_ext = NULL;
    }
    ofono_sms_set_data(test_sms, self);
    return self;
}

static
void
test_finish(
    void)
{
    /* binder_sms_remove drops the extension reference */
    binder_sms_remove(test_sms);
    g_assert(!test.pending);
    g_assert(!test_sms_data);
}

static
void
test_submit(
    void)
{
    binder_sms_submit(test_sms, test_submit_pdu, sizeof(test_submit_pdu),
        sizeof(test_submit_pdu) - 1, FALSE, test_submit_cb, &test);
}

/* Offset of TP-MR in test_report_pdu */
#define TEST_REPORT_MR_OFFSET TEST_MR_AT

/* A newSmsStatusReport indication from the radio */
static
void
test_radio_report_mr(
    BinderSms* self,
    guint8 mr)
{
    const guint acks = test.radio_acks;
    GBinderReader reader;

    memset(&reader, 0, sizeof(reader));
    memcpy(test.report_pdu, test_report_pdu, sizeof(test_report_pdu));
    test.report_pdu[TEST_REPORT_MR_OFFSET] = mr;
    test.report_pdu_len = sizeof(test_report_pdu);
    binder_sms_incoming_status_report(NULL,
        RADIO_IND_NEW_SMS_STATUS_REPORT, &reader, self);

    /* Acked to the modem at once, whether or not oFono sees it yet */
    g_assert_cmpuint(test.radio_acks, ==, acks + 1);
}

static
void
test_radio_report(
    BinderSms* self)
{
    test_radio_report_mr(self, test_report_pdu[TEST_REPORT_MR_OFFSET]);
}

static
void
test_ext_report(
    BinderSms* self)
{
    binder_sms_ext_status_report(self->sms_ext, test_report_pdu,
        sizeof(test_report_pdu), 0x5e, self);
}

/*==========================================================================*
 * Tests
 *==========================================================================*/

/* With nothing being sent, a report goes straight to oFono */
static
void
test_report_idle(
    void)
{
    BinderSms* self = test_start(TRUE);

    test_radio_report(self);
    g_assert_cmpuint(test.reports, ==, 1);
    g_assert_cmpint(test.last_report_len, ==, sizeof(test_report_pdu));
    g_assert(!memcmp(test.last_report, test_report_pdu,
        sizeof(test_report_pdu)));
    test_ext_report(self);
    g_assert_cmpuint(test.reports, ==, 2);
    g_assert_cmpuint(test.report_acks, ==, 1);
    test_finish();
}

/*
 * What the Q25 did: the report arrived over IRadio while the IMS send
 * was still waiting for its answer. oFono must get the answer (and the
 * message reference with it) first.
 */
static
void
test_report_before_ext_answer(
    void)
{
    BinderSms* self = test_start(TRUE);

    test_submit();
    g_assert_cmpuint(test_ext->sends, ==, 1);
    test_radio_report(self);
    test_ext_report(self);
    g_assert_cmpuint(test.reports, ==, 0);
    g_assert_cmpuint(test.report_acks, ==, 1); /* Acked all the same */

    test_ext_sms_complete(test_ext, BINDER_EXT_SMS_SEND_RESULT_OK, 0x5e);
    g_assert_cmpuint(test.event_count, ==, 3);
    g_assert_cmpint(test.events[0], ==, TEST_SUBMIT_DONE);
    g_assert_cmpint(test.events[1], ==, TEST_REPORT);
    g_assert_cmpint(test.events[2], ==, TEST_REPORT);
    g_assert(test.last_ok);
    g_assert_cmpint(test.last_msg_ref, ==, 0x5e);
    g_assert(!memcmp(test.last_report, test_report_pdu,
        sizeof(test_report_pdu)));

    /* And the next one goes straight through again */
    test_radio_report(self);
    g_assert_cmpuint(test.reports, ==, 3);
    test_finish();
}

/* The same over IRadio sendSms */
static
void
test_report_before_radio_answer(
    void)
{
    BinderSms* self = test_start(FALSE);

    test_submit();
    g_assert(test_find_pending(RADIO_REQ_SEND_SMS));
    test_radio_report(self);
    g_assert_cmpuint(test.reports, ==, 0);

    test.resp_msg_ref = 0x5e;
    test.resp_error = -1;
    test_respond_send_sms(RADIO_TX_STATUS_OK, RADIO_ERROR_NONE);
    g_assert_cmpuint(test.event_count, ==, 2);
    g_assert_cmpint(test.events[0], ==, TEST_SUBMIT_DONE);
    g_assert_cmpint(test.events[1], ==, TEST_REPORT);
    g_assert(test.last_ok);
    g_assert_cmpint(test.last_msg_ref, ==, 0x5e);
    test_finish();
}

/* A failed send lets the held reports go too */
static
void
test_report_failed_send(
    void)
{
    BinderSms* self = test_start(TRUE);

    test_submit();
    test_radio_report(self);
    test_ext_sms_complete(test_ext, BINDER_EXT_SMS_SEND_RESULT_ERROR, 0);
    g_assert_cmpuint(test.event_count, ==, 2);
    g_assert_cmpint(test.events[0], ==, TEST_SUBMIT_DONE);
    g_assert_cmpint(test.events[1], ==, TEST_REPORT);
    g_assert(!test.last_ok);

    test_radio_report(self);
    g_assert_cmpuint(test.reports, ==, 2);
    test_finish();
}

/* The extension says retry: it goes over IRadio, the report waits */
static
void
test_report_during_fallback(
    void)
{
    BinderSms* self = test_start(TRUE);

    test_submit();
    test_radio_report(self);
    test_ext_sms_complete(test_ext, BINDER_EXT_SMS_SEND_RESULT_RETRY, 0);
    g_assert(test_find_pending(RADIO_REQ_SEND_SMS));
    g_assert_cmpuint(test.event_count, ==, 0);

    test.resp_msg_ref = 0x5e;
    test.resp_error = -1;
    test_respond_send_sms(RADIO_TX_STATUS_OK, RADIO_ERROR_NONE);
    g_assert_cmpuint(test.event_count, ==, 2);
    g_assert_cmpint(test.events[0], ==, TEST_SUBMIT_DONE);
    g_assert_cmpint(test.events[1], ==, TEST_REPORT);
    g_assert_cmpint(test.last_msg_ref, ==, 0x5e);
    test_finish();
}

/* A send that can't even be submitted doesn't leave reports waiting */
static
void
test_submit_fails(
    void)
{
    BinderSms* self = test_start(FALSE);

    test.submit_fails = TRUE;
    test_submit();
    g_assert_cmpuint(test.event_count, ==, 1);
    g_assert(!test.last_ok);

    test_radio_report(self);
    g_assert_cmpuint(test.reports, ==, 1);
    test_finish();
}

/* Only so many are held; the oldest give way */
static
void
test_report_overflow(
    void)
{
    BinderSms* self = test_start(TRUE);
    const guint n = BINDER_SMS_MAX_HELD_REPORTS + 3;
    guint i;

    test_submit();
    for (i = 0; i < n; i++) {
        test_radio_report_mr(self, i);
    }
    g_assert_cmpuint(test.reports, ==, 0);
    test_ext_sms_complete(test_ext, BINDER_EXT_SMS_SEND_RESULT_OK, 0x5e);
    g_assert_cmpuint(test.reports, ==, BINDER_SMS_MAX_HELD_REPORTS);

    /* The oldest ones gave way, in order */
    g_assert_cmpint(test.first_report_mr, ==, n - BINDER_SMS_MAX_HELD_REPORTS);
    g_assert_cmpuint(test.last_report[TEST_REPORT_MR_OFFSET], ==, n - 1);
    test_finish();
}

/* Removed with a send in flight and reports held: nothing leaks */
static
void
test_remove_held(
    void)
{
    BinderSms* self = test_start(TRUE);

    test_submit();
    test_radio_report(self);
    test_radio_report(self);
    g_object_ref(test_ext);
    test_finish();
    g_assert_cmpuint(test_ext->cancels, ==, 1);
    g_assert_cmpuint(test.reports, ==, 0);
    g_assert_cmpuint(test.event_count, ==, 0);
    g_object_unref(test_ext);
}

/* Removed with an IRadio send in flight */
static
void
test_remove_radio_send(
    void)
{
    BinderSms* self = test_start(FALSE);

    test_submit();
    test_radio_report(self);
    test_finish();
    g_assert_cmpuint(test.event_count, ==, 0);
}

#define TEST_(name) "/binder_sms/" name

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func(TEST_("report_idle"), test_report_idle);
    g_test_add_func(TEST_("report_before_ext_answer"),
        test_report_before_ext_answer);
    g_test_add_func(TEST_("report_before_radio_answer"),
        test_report_before_radio_answer);
    g_test_add_func(TEST_("report_failed_send"), test_report_failed_send);
    g_test_add_func(TEST_("report_during_fallback"),
        test_report_during_fallback);
    g_test_add_func(TEST_("submit_fails"), test_submit_fails);
    g_test_add_func(TEST_("report_overflow"), test_report_overflow);
    g_test_add_func(TEST_("remove_held"), test_remove_held);
    g_test_add_func(TEST_("remove_radio_send"), test_remove_radio_send);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
