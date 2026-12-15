/*
 * Production-callback integration test harness for src/binder_felix_ims.c.
 *
 * Compiles src/binder_felix_ims.c directly with a deterministic in-process
 * mock HIDL/GBinder + GDBus transport, exercising the real felix_on_ind(),
 * felix_on_res(), felix_dial(), felix_hangup(), felix_set_registration_state(),
 * felix_maybe_send_reg_feedback(), binder_felix_ims_prepare_offline(),
 * binder_felix_ims_cancel_offline(), and binder_felix_ims_should_block_cs_dial()
 * production callbacks end-to-end.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gbinder.h>
#include <gio/gio.h>
#include <glib.h>

#include "binder_data.h"
#include "binder_ext_call.h"
#include "binder_ext_ims.h"
#include "binder_ext_plugin_impl.h"
#include "binder_ext_slot_impl.h"
#include "felix_ims_protocol.h"

/* ---------------- Mock GBinder / HIDL Transport ---------------- */

struct gbinder_servicemanager { int dummy; };
struct gbinder_remote_object { int dummy; };
struct gbinder_client { int dummy; };
struct gbinder_local_object {
    char* iface;
    GBinderLocalTransactFunc txfunc;
    void* user_data;
};

#define MOCK_MAX_INTS 8
#define MOCK_MAX_VEC 2048

struct gbinder_local_request {
    gint32 ints[MOCK_MAX_INTS];
    int int_count;
    guint8 vec[MOCK_MAX_VEC];
    gsize vec_len;
    int local_objs;
};

struct gbinder_remote_reply {
    gint32 ints[MOCK_MAX_INTS];
    int int_count;
};

struct gbinder_remote_request {
    const char* iface;
    gint32 ints[MOCK_MAX_INTS];
    int int_count;
    const void* struct_ptr;
    const guint8* vec;
    gsize vec_len;
};

typedef struct mock_reader_state {
    const gint32* ints;
    int int_count;
    int int_pos;
    const void* struct_ptr;
    const guint8* vec;
    gsize vec_len;
} MockReaderState;

typedef struct mock_tx_record {
    guint serial;
    guint message;
    gsize len;
    guint8 data[MOCK_MAX_VEC];
} MockTxRecord;

static MockTxRecord g_tx[64];
static int g_tx_count = 0;
static GBinderLocalObject* g_res_obj = NULL;
static GBinderLocalObject* g_ind_obj = NULL;
static gboolean g_dbus_context_active = TRUE;
static int g_dbus_get_calls = 0;
static int g_dbus_set_calls = 0;
static int g_ims_state_signals = 0;
static int g_calls_changed_signals = 0;
static int g_call_disconnected_signals = 0;
static int g_dial_cb_count = 0;
static BINDER_EXT_CALL_RESULT g_last_dial_result = BINDER_EXT_CALL_RESULT_ERROR;
static int g_offline_done_count = 0;

static int g_data_unref_count = 0;
static int g_clear_callbacks_count = 0;
static int g_ring_signals = 0;
static gboolean g_fail_oneway_tx = FALSE;
static gboolean g_auto_respond_shutdown = FALSE;
static gboolean g_inject_delayed_during_shutdown = FALSE;
static int g_auto_respond_tx_idx = 0;

static void inject_res(guint serial, guint message, guint error);
static void inject_ind(gint32 message, const guint8* data, gsize len);
static void inject_3012(uint8_t state, uint16_t reason, uint8_t feature);

static gboolean mock_shutdown_auto_pump(gpointer user_data)
{
    (void)user_data;
    if (!g_auto_respond_shutdown) return G_SOURCE_REMOVE;
    if (g_inject_delayed_during_shutdown) {
        guint8 ring_buf[12];
        memset(ring_buf, 0, sizeof(ring_buf));
        ring_buf[0] = 1;
        g_inject_delayed_during_shutdown = FALSE;
        inject_ind(3010, ring_buf, sizeof(ring_buf));
        inject_3012(2, 0, 3);
    }
    while (g_auto_respond_tx_idx < g_tx_count) {
        const MockTxRecord* r = &g_tx[g_auto_respond_tx_idx++];
        inject_res(r->serial, r->message, 0);
        if (r->message == 103) {
            inject_3012(1, 0, 3);
        }
    }
    return G_SOURCE_CONTINUE;
}

/* Mock GBinder API */
GBinderServiceManager* gbinder_servicemanager_new(const char* dev)
{
    (void)dev;
    return g_new0(GBinderServiceManager, 1);
}
void gbinder_servicemanager_unref(GBinderServiceManager* sm) { g_free(sm); }
GBinderRemoteObject* gbinder_servicemanager_get_service_sync(
    GBinderServiceManager* sm, const char* name, int* status)
{
    (void)sm; (void)name;
    if (status) *status = 0;
    return g_new0(GBinderRemoteObject, 1);
}
void gbinder_remote_object_unref(GBinderRemoteObject* obj) { g_free(obj); }
GBinderClient* gbinder_client_new(GBinderRemoteObject* remote, const char* iface)
{
    (void)remote; (void)iface;
    return g_new0(GBinderClient, 1);
}
void gbinder_client_unref(GBinderClient* client) { g_free(client); }
GBinderLocalObject* gbinder_servicemanager_new_local_object(
    GBinderServiceManager* sm, const char* iface,
    GBinderLocalTransactFunc txfunc, void* user_data)
{
    GBinderLocalObject* obj = g_new0(GBinderLocalObject, 1);
    (void)sm;
    obj->iface = g_strdup(iface);
    obj->txfunc = txfunc;
    obj->user_data = user_data;
    if (strstr(iface, "RadioExternalRes")) g_res_obj = obj;
    if (strstr(iface, "RadioExternalInd")) g_ind_obj = obj;
    return obj;
}
void gbinder_local_object_drop(GBinderLocalObject* obj)
{
    if (!obj) return;
    if (g_res_obj == obj) g_res_obj = NULL;
    if (g_ind_obj == obj) g_ind_obj = NULL;
    g_free(obj->iface);
    g_free(obj);
}
GBinderLocalRequest* gbinder_client_new_request(GBinderClient* client)
{
    (void)client;
    return g_new0(GBinderLocalRequest, 1);
}
void gbinder_local_request_unref(GBinderLocalRequest* req) { g_free(req); }
static GBinderLocalRequest* g_active_writer_req = NULL;
static MockReaderState g_active_reader;

void gbinder_local_request_init_writer(GBinderLocalRequest* req, GBinderWriter* writer)
{
    memset(writer, 0, sizeof(*writer));
    g_active_writer_req = req;
}
void gbinder_writer_append_int32(GBinderWriter* writer, guint32 value)
{
    GBinderLocalRequest* req = g_active_writer_req;
    (void)writer;
    assert(req->int_count < MOCK_MAX_INTS);
    req->ints[req->int_count++] = (gint32)value;
}
void gbinder_writer_append_hidl_vec(GBinderWriter* writer, const void* base,
    guint count, guint elemsize)
{
    GBinderLocalRequest* req = g_active_writer_req;
    const gsize bytes = (gsize)count * (gsize)elemsize;
    (void)writer;
    assert(bytes <= MOCK_MAX_VEC);
    if (bytes && base) memcpy(req->vec, base, bytes);
    req->vec_len = bytes;
}
void gbinder_writer_append_local_object(GBinderWriter* writer, GBinderLocalObject* obj)
{
    GBinderLocalRequest* req = g_active_writer_req;
    (void)writer; (void)obj;
    req->local_objs++;
}
int gbinder_client_transact_sync_oneway(GBinderClient* client, guint32 code,
    GBinderLocalRequest* req)
{
    (void)client;
    assert(code == 1);
    assert(req->int_count >= 5);
    if (g_fail_oneway_tx) {
        return -1;
    }
    assert(g_tx_count < 64);
    MockTxRecord* r = &g_tx[g_tx_count++];
    r->serial = (guint)req->ints[0];
    r->message = (guint)req->ints[2];
    r->len = req->vec_len;
    if (r->len) memcpy(r->data, req->vec, r->len);
    return 0;
}
static void mock_reset_tx(void)
{
    g_tx_count = 0;
    g_auto_respond_tx_idx = 0;
}

GBinderRemoteReply* gbinder_client_transact_sync_reply(GBinderClient* client,
    guint32 code, GBinderLocalRequest* req, int* status)
{
    GBinderRemoteReply* reply = g_new0(GBinderRemoteReply, 1);
    (void)client; (void)req;
    if (status) *status = 0;
    if (code == 3) {
        /* setCallback -> transport=0, client_id=7 */
        reply->ints[0] = 0;
        reply->ints[1] = 7;
        reply->int_count = 2;
    } else if (code == 4) {
        /* clearCallback: BinderData MUST already be unref'd before this! */
        assert(g_data_unref_count > 0);
        g_clear_callbacks_count++;
    }
    return reply;
}
void gbinder_remote_reply_unref(GBinderRemoteReply* reply) { g_free(reply); }
void gbinder_remote_reply_init_reader(GBinderRemoteReply* reply, GBinderReader* reader)
{
    g_active_reader.ints = reply->ints;
    g_active_reader.int_count = reply->int_count;
    g_active_reader.int_pos = 0;
    g_active_reader.struct_ptr = NULL;
    g_active_reader.vec = NULL;
    g_active_reader.vec_len = 0;
    memset(reader, 0, sizeof(*reader));
}
const char* gbinder_remote_request_interface(GBinderRemoteRequest* req)
{
    return req->iface;
}
void gbinder_remote_request_init_reader(GBinderRemoteRequest* req, GBinderReader* reader)
{
    g_active_reader.ints = req->ints;
    g_active_reader.int_count = req->int_count;
    g_active_reader.int_pos = 0;
    g_active_reader.struct_ptr = req->struct_ptr;
    g_active_reader.vec = req->vec;
    g_active_reader.vec_len = req->vec_len;
    memset(reader, 0, sizeof(*reader));
}
gboolean gbinder_reader_read_int32(GBinderReader* reader, gint32* value)
{
    (void)reader;
    if (g_active_reader.int_pos >= g_active_reader.int_count) return FALSE;
    *value = g_active_reader.ints[g_active_reader.int_pos++];
    return TRUE;
}
const void* gbinder_reader_read_hidl_struct1(GBinderReader* reader, gsize size)
{
    (void)reader; (void)size;
    return g_active_reader.struct_ptr;
}
const void* gbinder_reader_read_hidl_vec1(GBinderReader* reader, gsize* count, guint elemsize)
{
    (void)reader; (void)elemsize;
    if (count) *count = g_active_reader.vec_len;
    return g_active_reader.vec;
}

/* Mock BinderData */
static BinderData g_mock_data;
static BinderDataPropertyFunc g_data_cb = NULL;
static void* g_data_cb_user = NULL;

BinderData* binder_data_ref(BinderData* data) { return data; }
void binder_data_unref(BinderData* data)
{
    if (data) g_data_unref_count++;
}
gulong binder_data_add_property_handler(BinderData* data, BINDER_DATA_PROPERTY prop,
    BinderDataPropertyFunc cb, void* user_data)
{
    (void)data; (void)prop;
    g_data_cb = cb;
    g_data_cb_user = user_data;
    return 1;
}
void binder_data_remove_handler(BinderData* data, gulong id)
{
    (void)data; (void)id;
    g_data_cb = NULL;
    g_data_cb_user = NULL;
}

/* Mock GDBus (intercepted via macros before including binder_felix_ims.c) */
static GObject* g_fake_bus = NULL;
static void mock_g_bus_get(GBusType type, GCancellable* c,
    GAsyncReadyCallback cb, gpointer user_data)
{
    (void)type; (void)c;
    if (!g_fake_bus) g_fake_bus = g_object_new(G_TYPE_OBJECT, NULL);
    cb(g_fake_bus, (GAsyncResult*)g_fake_bus, user_data);
}
static GDBusConnection* mock_g_bus_get_finish(GAsyncResult* res, GError** err)
{
    (void)res; (void)err;
    return (GDBusConnection*)g_object_ref(g_fake_bus);
}
static void mock_g_dbus_connection_call(GDBusConnection* bus, const gchar* name,
    const gchar* path, const gchar* iface, const gchar* method,
    GVariant* params, const GVariantType* reply_type, GDBusCallFlags flags,
    gint timeout, GCancellable* c, GAsyncReadyCallback cb, gpointer user_data)
{
    (void)name; (void)path; (void)iface; (void)reply_type;
    (void)flags; (void)timeout; (void)c;
    if (params) g_variant_unref(g_variant_ref_sink(params));
    if (!strcmp(method, "GetProperties")) {
        g_dbus_get_calls++;
        cb((GObject*)bus, (GAsyncResult*)"GET", user_data);
    } else {
        g_dbus_set_calls++;
        g_dbus_context_active = TRUE;
        cb((GObject*)bus, (GAsyncResult*)"SET", user_data);
    }
}
static GVariant* mock_g_dbus_connection_call_finish(GDBusConnection* bus,
    GAsyncResult* res, GError** err)
{
    (void)bus; (void)err;
    if (!strcmp((const char*)res, "GET")) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "Active",
            g_variant_new_boolean(g_dbus_context_active));
        return g_variant_ref_sink(g_variant_new("(a{sv})", &b));
    }
    return g_variant_ref_sink(g_variant_new("()"));
}

#define g_bus_get mock_g_bus_get
#define g_bus_get_finish mock_g_bus_get_finish
#define g_dbus_connection_call mock_g_dbus_connection_call
#define g_dbus_connection_call_finish mock_g_dbus_connection_call_finish
#undef G_DBUS_CONNECTION
#define G_DBUS_CONNECTION(o) ((GDBusConnection*)(o))

/* Include the REAL production binder_felix_ims.c! */
#include "../src/binder_felix_ims.c"

#undef g_bus_get
#undef g_bus_get_finish
#undef g_dbus_connection_call
#undef g_dbus_connection_call_finish

/* ---------------- Test Helpers ---------------- */

static void inject_res(guint serial, guint message, guint error)
{
    FelixResponseInfo info = {
        .slot_id = FELIX_SLOT,
        .serial = (gint32)serial,
        .message = (gint32)message,
        .length = 0,
        .error = (gint32)error,
    };
    GBinderRemoteRequest req = {
        .iface = FELIX_RES,
        .struct_ptr = &info,
        .vec = NULL,
        .vec_len = 0,
    };
    int status = 0;
    assert(g_res_obj != NULL);
    g_res_obj->txfunc(g_res_obj, &req, 1, 0, &status, g_res_obj->user_data);
}

static void inject_ind(gint32 message, const guint8* data, gsize len)
{
    GBinderRemoteRequest req = {
        .iface = FELIX_IND,
        .ints = { message, FELIX_SLOT, (gint32)len },
        .int_count = 3,
        .vec = data,
        .vec_len = len,
    };
    int status = 0;
    assert(g_ind_obj != NULL);
    g_ind_obj->txfunc(g_ind_obj, &req, 1, 0, &status, g_ind_obj->user_data);
}

static void inject_3012(uint8_t state, uint16_t reason, uint8_t feature)
{
    guint8 buf[16];
    memset(buf, 0, sizeof(buf));
    buf[0] = state;
    buf[1] = feature;
    buf[6] = (uint8_t)(reason & 0xff);
    buf[7] = (uint8_t)(reason >> 8);
    inject_ind(3012, buf, sizeof(buf));
}

static void inject_3011(uint8_t id, uint8_t state, uint8_t end_cause)
{
    guint8 buf[16];
    memset(buf, 0, sizeof(buf));
    buf[0] = 1; /* voice */
    buf[2] = id;
    buf[3] = state;
    buf[6] = 0;
    buf[7] = end_cause;
    inject_ind(3011, buf, sizeof(buf));
}

static void inject_1002(gboolean radio_on)
{
    guint8 buf[4] = { radio_on ? 10 : 0, 0, 0, 0 };
    inject_ind(1002, buf, sizeof(buf));
}

static void on_ims_state_changed(BinderExtIms* ext, void* data)
{
    (void)ext; (void)data;
    g_ims_state_signals++;
}

static void on_calls_changed(BinderExtCall* ext, void* data)
{
    (void)ext; (void)data;
    g_calls_changed_signals++;
}

static void on_call_disconnected(BinderExtCall* ext, guint id,
    BINDER_EXT_CALL_DISCONNECT_REASON reason, void* data)
{
    (void)ext; (void)id; (void)reason; (void)data;
    g_call_disconnected_signals++;
}

static void on_ring(BinderExtCall* ext, void* data)
{
    (void)ext; (void)data;
    g_ring_signals++;
}

static void on_dial_complete(BinderExtCall* ext, BINDER_EXT_CALL_RESULT result,
    void* data)
{
    (void)ext; (void)data;
    g_dial_cb_count++;
    g_last_dial_result = result;
}

static void on_offline_done(gpointer data)
{
    (void)data;
    g_offline_done_count++;
}

static void write_test_104_config(const char* path)
{
    FILE* f = fopen(path, "w");
    assert(f != NULL);
    /* Two valid minimal 104 records: [type=1, len=0,0] and [type=0, len=0,0] */
    fprintf(f, "104:010000\n104:000000\n");
    fclose(f);
}

static void drive_full_init_to_105(void)
{
    static const guint expected[] = { 136, 138, 48, 45, 137, 104, 104, 105 };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        assert(g_tx_count > 0);
        const MockTxRecord* last = &g_tx[g_tx_count - 1];
        assert(last->message == expected[i]);
        inject_res(last->serial, last->message, 0);
    }
}

int main(void)
{
    const char* cfg_path = "/tmp/test-felix-104.txt";
    char* addrs[] = { "2001:db8::1", NULL };
    char* pcscf[] = { "2001:db8::2", NULL };
    char* dns[] = { "2001:db8::3", NULL };
    BinderDataCall ims_call;
    memset(&ims_call, 0, sizeof(ims_call));
    ims_call.active = 2; /* link up */
    ims_call.status = 0;
    ims_call.addresses = addrs;
    ims_call.pcscf = pcscf;
    ims_call.dnses = dns;

    write_test_104_config(cfg_path);
    g_mock_data.calls = g_slist_append(NULL, &ims_call);

    GHashTable* params = g_hash_table_new(g_str_hash, g_str_equal);
    g_hash_table_insert(params, "config", (gpointer)cfg_path);

    FelixPlugin* plugin = g_object_new(FELIX_TYPE_PLUGIN, NULL);
    BinderExtSlot* slot = felix_plugin_new_slot_with_data(
        (BinderExtPlugin*)plugin, NULL, params, &g_mock_data);
    BinderExtIms* ims = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_IMS);
    BinderExtCall* call = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_CALL);
    FelixExt* ext = FELIX_EXT(ims);

    binder_ext_ims_add_state_handler(ims, on_ims_state_changed, NULL);
    binder_ext_call_add_calls_changed_handler(call, on_calls_changed, NULL);
    binder_ext_call_add_disconnect_handler(call, on_call_disconnected, NULL);

    /* 1. Startup init: 136 -> 138 -> 48(0) -> 45 -> 137 -> 104 -> 104 -> 105 */
    drive_full_init_to_105();
    assert(ext->initialized && ext->pdn_acked);
    assert(felix_ims_get_state(ims) == BINDER_EXT_IMS_STATE_REGISTERING);
    /* Premature dial between 105 ACK and 3012: ordinary blocked, 911 and *611 allowed */
    assert(binder_felix_ims_should_block_cs_dial(call, "2025550123"));
    assert(!binder_felix_ims_should_block_cs_dial(call, "911"));
    assert(!binder_felix_ims_should_block_cs_dial(call, "*611"));

    /* 2. 3012 state=2 arrives -> sends 48(1,1); reproduces d46a2250 Cycles 6 & 8 */
    g_ims_state_signals = 0;
    inject_3012(2, 0, 3);
    assert(g_tx[g_tx_count - 1].message == 48);
    assert(ext->pending_msg == 48);
    /* During 48(1,1) in flight: NOT yet REGISTERED, dial declines, CS fallback BLOCKED */
    assert(!ext->registration_ok);
    assert(felix_ims_get_state(ims) == BINDER_EXT_IMS_STATE_REGISTERING);
    assert(binder_ext_call_dial(call, "2025550123", BINDER_EXT_TOA_LOCAL,
        BINDER_EXT_CALL_CLIR_DEFAULT, 0, on_dial_complete, NULL, NULL) == 0);
    assert(binder_felix_ims_should_block_cs_dial(call, "2025550123"));
    assert(!binder_felix_ims_should_block_cs_dial(call, "911"));

    /* 3. Response 48 error 0 -> NOW REGISTERED and transport idle */
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->reg_feedback_sent && ext->reg_feedback_val);
    assert(ext->registration_ok);
    assert(ext->pending_msg == 0);
    assert(felix_ims_get_state(ims) == BINDER_EXT_IMS_STATE_REGISTERED);
    assert(g_ims_state_signals >= 1);

    /* 4. Native IMS dial + deferred dial completion + hangup + busy CS guard */
    g_dial_cb_count = 0;
    g_calls_changed_signals = 0;
    guint op_id = binder_ext_call_dial(call, "2025550123", BINDER_EXT_TOA_LOCAL,
        BINDER_EXT_CALL_CLIR_DEFAULT, 0, on_dial_complete, NULL, NULL);
    assert(op_id != 0);
    assert(g_tx[g_tx_count - 1].message == 100);
    assert(g_tx[g_tx_count - 1].len == FELIX_IMS_DIAL_LEN);
    inject_res(g_tx[g_tx_count - 1].serial, 100, 0);
    assert(g_dial_cb_count == 0); /* deferred until 3011 arrives! */
    inject_3011(0, 2, 31); /* DIALING */
    assert(g_calls_changed_signals >= 1);
    assert(g_dial_cb_count == 1 && g_last_dial_result == BINDER_EXT_CALL_RESULT_OK);

    /* Hangup -> 102 in flight -> immediate redial must NOT fall back to CS RIL */
    guint h_op = binder_ext_call_hangup(call, OFONO_CALL_ID_BASE + 0,
        BINDER_EXT_CALL_HANGUP_TERMINATE, 0, NULL, NULL, NULL);
    assert(h_op != 0 && g_tx[g_tx_count - 1].message == 102);
    assert(binder_ext_call_dial(call, "2025550123", BINDER_EXT_TOA_LOCAL,
        BINDER_EXT_CALL_CLIR_DEFAULT, 0, on_dial_complete, NULL, NULL) == 0);
    assert(binder_felix_ims_should_block_cs_dial(call, "2025550123"));
    inject_res(g_tx[g_tx_count - 1].serial, 102, 0);
    inject_3011(0, 6, 16); /* RELEASED */
    assert(g_call_disconnected_signals == 1);

    /* 5. Sibling-slot graceful pre-offline teardown + recovery */
    g_offline_done_count = 0;
    assert(binder_felix_ims_prepare_offline(NULL, on_offline_done, NULL));
    assert(g_tx[g_tx_count - 1].message == 103);
    inject_res(g_tx[g_tx_count - 1].serial, 103, 0);
    inject_3012(1, 0, 3);
    assert(g_tx[g_tx_count - 1].message == 136);
    inject_res(g_tx[g_tx_count - 1].serial, 136, 0);
    assert(g_tx[g_tx_count - 1].message == 138);
    inject_res(g_tx[g_tx_count - 1].serial, 138, 0);
    assert(g_tx[g_tx_count - 1].message == 48);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(g_offline_done_count == 1);
    assert(ext->radio_off && !ext->context_ready && !ext->registration_ok);

    /* Bearer drops -> 1002 radio on -> fresh bearer -> full re-init -> dial */
    g_mock_data.calls = NULL;
    g_data_cb(&g_mock_data, BINDER_DATA_PROPERTY_CALLS, g_data_cb_user);
    g_dbus_context_active = FALSE;
    int prev_set_calls = g_dbus_set_calls;
    inject_1002(TRUE);
    assert(g_dbus_set_calls == prev_set_calls + 1); /* context3 reactivated! */
    mock_reset_tx();
    g_mock_data.calls = g_slist_append(NULL, &ims_call);
    g_data_cb(&g_mock_data, BINDER_DATA_PROPERTY_CALLS, g_data_cb_user);
    drive_full_init_to_105();

    /* 6. Airplane mode ON during 48(1,1) in flight -> WAIT_PENDING -> DEREG */
    inject_3012(2, 0, 3);
    assert(ext->pending_msg == 48);
    g_offline_done_count = 0;
    assert(binder_felix_ims_prepare_offline(slot, on_offline_done, NULL));
    assert(ext->offline_phase == FELIX_OFFLINE_WAIT_PENDING);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->offline_phase == FELIX_OFFLINE_DEREG);
    assert(g_tx[g_tx_count - 1].message == 103);
    inject_res(g_tx[g_tx_count - 1].serial, 103, 0);
    inject_3012(1, 0, 3);
    inject_res(g_tx[g_tx_count - 1].serial, 136, 0);
    inject_res(g_tx[g_tx_count - 1].serial, 138, 0);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(g_offline_done_count == 1);

    /* 7. Graceful service shutdown (felix_slot_shutdown) when registered & idle:
     *    re-register, then shut down and verify BinderData is released before
     *    clearCallback (no SIGSEGV) AND 103->3012(1)->136->138->48(0) runs. */
    g_mock_data.calls = NULL;
    g_data_cb(&g_mock_data, BINDER_DATA_PROPERTY_CALLS, g_data_cb_user);
    inject_1002(TRUE);
    mock_reset_tx();
    g_mock_data.calls = g_slist_append(NULL, &ims_call);
    g_data_cb(&g_mock_data, BINDER_DATA_PROPERTY_CALLS, g_data_cb_user);
    drive_full_init_to_105();
    inject_3012(2, 0, 3);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->registration_ok);

    mock_reset_tx();
    g_data_unref_count = 0;
    g_clear_callbacks_count = 0;
    g_auto_respond_shutdown = TRUE;
    guint pump_id = g_idle_add(mock_shutdown_auto_pump, NULL);
    felix_slot_shutdown(slot);
    g_auto_respond_shutdown = FALSE;
    g_source_remove(pump_id);
    g_object_unref(slot);

    assert(g_data_unref_count == 1);
    assert(g_data_cb == NULL);
    assert(g_clear_callbacks_count == 1);
    assert(felix_active_ext == NULL);
    assert(g_tx_count == 4);
    assert(g_tx[0].message == 103 && g_tx[1].message == 136 &&
           g_tx[2].message == 138 && g_tx[3].message == 48);

    /* 8. Simulated service restart: fresh FelixSlot registers, places a call,
     *    and handles shutdown during an active call (preserves callbacks until
     *    RELEASED while still dropping BinderData immediately). */
    mock_reset_tx();
    g_data_unref_count = 0;
    g_clear_callbacks_count = 0;
    slot = felix_plugin_new_slot_with_data(
        (BinderExtPlugin*)plugin, NULL, params, &g_mock_data);
    ims = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_IMS);
    call = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_CALL);
    ext = FELIX_EXT(ims);
    drive_full_init_to_105();
    inject_3012(2, 0, 3);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->registration_ok);
    assert(binder_ext_call_dial(call, "2025550123", BINDER_EXT_TOA_LOCAL,
        BINDER_EXT_CALL_CLIR_DEFAULT, 0, on_dial_complete, NULL, NULL) != 0);
    inject_res(g_tx[g_tx_count - 1].serial, 100, 0);
    inject_3011(0, 2, 31);

    mock_reset_tx();
    felix_slot_shutdown(slot);
    assert(g_data_unref_count == 1);
    assert(g_clear_callbacks_count == 0); /* deferred while call active! */
    assert(g_tx_count == 0); /* no 103 mid-call! */
    assert(ext->shutdown_ref_held);
    inject_3011(0, 6, 16); /* RELEASED -> schedules clearCallback idle */
    while (g_main_context_iteration(NULL, FALSE)) {}
    assert(g_clear_callbacks_count == 1);
    g_object_unref(slot);

    /* 9. Shutdown transport loss: oneway send fails -> exits immediately
     *    (no 1.5s hang) and still releases BinderData + callbacks cleanly. */
    mock_reset_tx();
    g_data_unref_count = 0;
    g_clear_callbacks_count = 0;
    g_fail_oneway_tx = FALSE;
    slot = felix_plugin_new_slot_with_data(
        (BinderExtPlugin*)plugin, NULL, params, &g_mock_data);
    ims = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_IMS);
    ext = FELIX_EXT(ims);
    drive_full_init_to_105();
    inject_3012(2, 0, 3);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->registration_ok);
    g_fail_oneway_tx = TRUE;
    {
        const gint64 t0 = g_get_monotonic_time();
        felix_slot_shutdown(slot);
        const gint64 elapsed_us = g_get_monotonic_time() - t0;
        assert(elapsed_us < 200000); /* <200ms, never blocks on dead transport */
    }
    g_fail_oneway_tx = FALSE;
    assert(g_data_unref_count == 1 && g_clear_callbacks_count == 1);
    g_object_unref(slot);

    /* 10. Shutdown with outstanding request + caller op + delayed callbacks:
     *     pending 48(1,1) enters WAIT_PENDING, late 3010 ring & 3012(2) are
     *     ignored, and cancelled caller dial callback is never invoked. */
    mock_reset_tx();
    g_data_unref_count = 0;
    g_clear_callbacks_count = 0;
    g_ring_signals = 0;
    g_dial_cb_count = 0;
    slot = felix_plugin_new_slot_with_data(
        (BinderExtPlugin*)plugin, NULL, params, &g_mock_data);
    ims = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_IMS);
    call = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_CALL);
    ext = FELIX_EXT(ims);
    binder_ext_call_add_ring_handler(call, on_ring, NULL);
    drive_full_init_to_105();
    inject_3012(2, 0, 3); /* 48(1,1) now in flight! */
    assert(ext->pending_msg == 48);
    /* Attach a synthetic caller op to verify cancel does not invoke it. */
    ext->op = g_new0(FelixOp, 1);
    ext->op->id = 999;
    ext->op->call_complete = on_dial_complete;
    g_auto_respond_tx_idx = g_tx_count - 1; /* reply to in-flight 48 first */
    g_inject_delayed_during_shutdown = TRUE;
    g_auto_respond_shutdown = TRUE;
    pump_id = g_idle_add(mock_shutdown_auto_pump, NULL);
    felix_slot_shutdown(slot);
    g_auto_respond_shutdown = FALSE;
    g_source_remove(pump_id);
    assert(!g_inject_delayed_during_shutdown); /* confirmed injected during shutdown! */
    assert(g_dial_cb_count == 0);
    assert(g_ring_signals == 0);
    assert(g_data_unref_count == 1 && g_clear_callbacks_count == 1);
    g_object_unref(slot);

    /* 11. Shutdown timeout: unresponsive modem never replies to 103 ->
     *     exits cleanly at the 1.5s deadline without deadlocking. */
    mock_reset_tx();
    g_data_unref_count = 0;
    g_clear_callbacks_count = 0;
    slot = felix_plugin_new_slot_with_data(
        (BinderExtPlugin*)plugin, NULL, params, &g_mock_data);
    ims = binder_ext_slot_get_interface(slot, BINDER_EXT_TYPE_IMS);
    ext = FELIX_EXT(ims);
    drive_full_init_to_105();
    inject_3012(2, 0, 3);
    inject_res(g_tx[g_tx_count - 1].serial, 48, 0);
    assert(ext->registration_ok);
    mock_reset_tx();
    {
        const gint64 t0 = g_get_monotonic_time();
        felix_slot_shutdown(slot);
        const gint64 elapsed_us = g_get_monotonic_time() - t0;
        assert(elapsed_us >= 1400000 && elapsed_us < 2500000);
    }
    assert(g_tx_count == 1 && g_tx[0].message == 103);
    assert(ext->offline_phase == FELIX_OFFLINE_IDLE);
    assert(g_data_unref_count == 1 && g_clear_callbacks_count == 1);
    g_object_unref(slot);

    g_object_unref(plugin);
    g_hash_table_unref(params);
    g_slist_free(g_mock_data.calls);
    printf("FELIX_IMS_INTEGRATION_TESTS_PASSED\n");
    return 0;
}
