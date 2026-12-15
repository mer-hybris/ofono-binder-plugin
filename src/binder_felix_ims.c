/* Experimental native IMS transport for Pixel Fold (felix), slot 1. */
#include "binder_felix_ims.h"
#include "binder_data.h"
#include "binder_ext_call_impl.h"
#include "binder_ext_ims_impl.h"
#include "binder_ext_plugin_impl.h"
#include "binder_ext_slot_impl.h"
#include "felix_ims_protocol.h"

#include <gbinder.h>
#include <gio/gio.h>
#include <glib-unix.h>

#include <string.h>

#define FELIX_SVC "vendor.samsung_slsi.telephony.hardware.radioExternal@1.0::IOemSlsiRadioExternal"
#define FELIX_RES "vendor.samsung_slsi.telephony.hardware.radioExternal@1.0::IOemSlsiRadioExternalRes"
#define FELIX_IND "vendor.samsung_slsi.telephony.hardware.radioExternal@1.0::IOemSlsiRadioExternalInd"
#define FELIX_SLOT 1
#define OFONO_CALL_ID_BASE 256
#define FELIX_CALL_COUNT 256
#define FELIX_CONFIG_DEFAULT "/etc/ofono/binder.d/felix-ims-104.conf"
#define FELIX_CONTEXT_PATH "/ril_1/context3"
#define FELIX_INIT_COUNT FELIX_IMS_INIT_STEPS

typedef struct felix_ext FelixExt;
typedef struct felix_ext_class FelixExtClass;
typedef struct felix_plugin FelixPlugin;
typedef struct felix_plugin_class FelixPluginClass;
typedef struct felix_slot FelixSlot;
typedef struct felix_slot_class FelixSlotClass;

typedef struct felix_response_info {
    gint32 slot_id, serial, message, length, error;
} FelixResponseInfo;

typedef struct felix_call {
    BinderExtCallInfo info;
    char number[514];
    gboolean present;
    gboolean local_hangup;
} FelixCall;

typedef struct felix_op {
    guint id;
    BinderExtCallResultFunc call_complete;
    BinderExtImsResultFunc ims_complete;
    GDestroyNotify destroy;
    void* user_data;
} FelixOp;

typedef struct felix_reg_idle {
    FelixExt* self;
    FelixOp* op;
} FelixRegIdle;

struct felix_ext {
    GObject parent;
    BinderData* data;
    gulong data_handler;
    GDBusConnection* bus;
    GBinderServiceManager* sm;
    GBinderRemoteObject* remote;
    GBinderClient* client;
    GBinderLocalObject* res_object;
    GBinderLocalObject* ind_object;
    gint32 client_id;
    guint8* config[2];
    gsize config_len[2];
    guint8 pdn[1024];
    gsize pdn_len;
    guint8 last_pdn[1024];
    gsize last_pdn_len;
    guint8 dial_payload[FELIX_IMS_DIAL_LEN];
    char dial_number[514];
    /* Each call contains a 514-byte number buffer. Keep these tables outside
     * the GObject instance, whose size is limited to 65535 bytes by GLib. */
    FelixCall* calls;
    const BinderExtCallInfo** call_ptrs;
    guint serial;
    guint next_op_id;
    guint timeout_id;
    guint pending_msg;
    guint pending_serial;
    guint init_step;
    guint context_retry_id;
    FelixOp* op;
    gboolean connected;
    gboolean initialized;
    gboolean pdn_acked;
    gboolean registration_seen;
    gboolean cp_registered;
    gboolean registration_ok;
    gboolean fault;
    gboolean reinit_pending;
    gboolean radio_off;
    gboolean bearer_dropped;
    FelixOfflinePhase offline_phase;
    guint offline_deadline_id;
    guint offline_dereg_wait_id;
    BinderFelixOfflineDoneFunc offline_done[2];
    gpointer offline_user_data[2];
    guint offline_done_count;
    gboolean reg_feedback_sent;
    gboolean reg_feedback_val;
    gint pending_answer_cp_id;
    gint pending_hangup_cp_id;
    gboolean waiting_pdn;
    gboolean context_pending;
    gboolean context_ready;
    gboolean context_recovering;
    gboolean bus_pending;
    gboolean dial_wait;
    gint64 call_deadline;
    gint64 reg_deadline;
    guint reg_retry_count;
    gboolean shutting_down;
    gboolean shutdown_ref_held;
    guint8 registration_feature;
    gint64 deadline;
    GList* registration_waiters;
    GHashTable* registration_idle;
};
struct felix_ext_class { GObjectClass parent; };

/* GType stores instance sizes in 16 bits; fail the build if a future change
 * moves the call table back into this instance. */
G_STATIC_ASSERT(sizeof(FelixExt) <= G_MAXUINT16);

struct felix_plugin { BinderExtPlugin parent; };
struct felix_plugin_class { BinderExtPluginClass parent; };
struct felix_slot { BinderExtSlot parent; FelixExt* ext; };
struct felix_slot_class { BinderExtSlotClass parent; };

static void felix_ext_call_iface_init(BinderExtCallInterface* iface);
static void felix_ext_ims_iface_init(BinderExtImsInterface* iface);

#define FELIX_TYPE_EXT (felix_ext_get_type())
#define FELIX_EXT(obj) ((FelixExt*)(obj))
#define FELIX_TYPE_PLUGIN (felix_plugin_get_type())
#define FELIX_PLUGIN(obj) ((FelixPlugin*)(obj))
#define FELIX_TYPE_SLOT (felix_slot_get_type())
#define FELIX_SLOT_OBJ(obj) ((FelixSlot*)(obj))

GType felix_ext_get_type(void);
GType felix_plugin_get_type(void);
GType felix_slot_get_type(void);

G_DEFINE_TYPE_WITH_CODE(FelixExt, felix_ext, G_TYPE_OBJECT,
    G_IMPLEMENT_INTERFACE(BINDER_EXT_TYPE_CALL, felix_ext_call_iface_init)
    G_IMPLEMENT_INTERFACE(BINDER_EXT_TYPE_IMS, felix_ext_ims_iface_init))
G_DEFINE_TYPE(FelixPlugin, felix_plugin, BINDER_EXT_TYPE_PLUGIN)
G_DEFINE_TYPE(FelixSlot, felix_slot, BINDER_EXT_TYPE_SLOT)

enum felix_signal {
    SIGNAL_CALLS_CHANGED,
    SIGNAL_CALL_DISCONNECTED,
    SIGNAL_RING,
    SIGNAL_RINGBACK,
    SIGNAL_IMS_STATE_CHANGED,
    SIGNAL_COUNT
};
static guint felix_signals[SIGNAL_COUNT];
static FelixExt* felix_active_ext;

static void felix_start(FelixExt* self);
static void felix_start_next(FelixExt* self);
static void felix_refresh_pdn(FelixExt* self, gboolean force);
static void felix_ensure_context(FelixExt* self, gboolean retry);
static void felix_connect_bus(FelixExt* self);
static void felix_clear_callbacks(FelixExt* self);
static gboolean felix_clear_callbacks_idle(gpointer user_data);
static GBinderLocalReply* felix_on_res(GBinderLocalObject*, GBinderRemoteRequest*,
    guint, guint, int*, void*);
static GBinderLocalReply* felix_on_ind(GBinderLocalObject*, GBinderRemoteRequest*,
    guint, guint, int*, void*);
static void felix_complete_registration_waiters(FelixExt*, gboolean);

static void
felix_set_registration_state(
    FelixExt* self,
    gboolean seen,
    gboolean registered,
    guint8 feature)
{
    const FelixImsLifecycle lc = {
        .initialized = self->initialized,
        .pdn_acked = self->pdn_acked,
        .cp_registered = registered,
        .reg_feedback_sent = self->reg_feedback_sent,
        .radio_off = self->radio_off,
        .fault = self->fault,
        .offline_phase = self->offline_phase,
    };
    const gboolean new_ok = felix_ims_lifecycle_is_registered(&lc);
    const gboolean changed = self->registration_seen != seen ||
        self->registration_ok != new_ok ||
        self->registration_feature != feature;

    self->registration_seen = seen;
    self->registration_ok = new_ok;
    self->registration_feature = feature;
    if (changed) {
        g_message("felix IMS: state seen=%d cp=%d initialized=%d pdn_ack=%d fb=%d fault=%d => registered=%d",
            seen, registered, self->initialized, self->pdn_acked,
            self->reg_feedback_sent, self->fault, self->registration_ok);
        g_signal_emit(self, felix_signals[SIGNAL_IMS_STATE_CHANGED], 0);
    }
    if (self->registration_ok && self->registration_waiters) {
        felix_complete_registration_waiters(self, TRUE);
    } else if (self->fault && self->registration_waiters) {
        felix_complete_registration_waiters(self, FALSE);
    }
}

static void
felix_complete_op(
    FelixExt* self,
    gboolean success)
{
    FelixOp* op = self->op;

    self->op = NULL;
    if (op) {
        if (op->call_complete) {
            op->call_complete(BINDER_EXT_CALL(self), success ?
                BINDER_EXT_CALL_RESULT_OK : BINDER_EXT_CALL_RESULT_ERROR,
                op->user_data);
        }
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
    }
}

static void
felix_complete_registration_waiters(FelixExt* self, gboolean success)
{
    GList* list = self->registration_waiters;
    self->registration_waiters = NULL;
    while (list) {
        FelixOp* op = list->data;
        GList* next = list->next;
        if (op->ims_complete) {
            op->ims_complete(BINDER_EXT_IMS(self), success ?
                BINDER_EXT_IMS_RESULT_OK : BINDER_EXT_IMS_RESULT_ERROR,
                op->user_data);
        }
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
        g_list_free_1(list);
        list = next;
    }
}

static gboolean
felix_send(
    FelixExt* self,
    guint message,
    const guint8* data,
    gsize len,
    FelixOp* op)
{
    static const guint8 empty = 0;
    GBinderLocalRequest* req;
    GBinderWriter writer;
    gint status;
    guint serial;

    if (!self->connected || self->pending_msg || self->fault || len > G_MAXINT32) {
        return FALSE;
    }
    serial = ++self->serial;
    req = gbinder_client_new_request(self->client);
    if (!req) return FALSE;
    gbinder_local_request_init_writer(req, &writer);
    gbinder_writer_append_int32(&writer, serial);
    gbinder_writer_append_int32(&writer, self->client_id);
    gbinder_writer_append_int32(&writer, message);
    gbinder_writer_append_int32(&writer, FELIX_SLOT);
    gbinder_writer_append_int32(&writer, (gint32)len);
    gbinder_writer_append_hidl_vec(&writer, len ? data : &empty,
        (guint)len, 1);
    status = gbinder_client_transact_sync_oneway(self->client, 1, req);
    gbinder_local_request_unref(req);
    if (status) {
        g_warning("felix IMS: transport rejected request %u (status %d)",
            message, status);
        return FALSE;
    }

    self->pending_msg = message;
    self->pending_serial = serial;
    self->deadline = g_get_monotonic_time() + 15000000;
    self->op = op;
    g_message("felix IMS: sent request %u serial %u (%" G_GSIZE_FORMAT
        " bytes)", message, serial, len);
    return TRUE;
}

static gboolean
felix_send_init_step(
    FelixExt* self)
{
    static const guint8 stop[] = {1,2};
    static const guint8 voice[] = {1,0,0,0};
    static const guint8 start[] = {1,2};
    guint8 del_pdn[FELIX_IMS_DEL_PDN_LEN];
    guint8 clear_feedback[FELIX_IMS_REG_FEEDBACK_LEN];

    switch (self->init_step) {
    case 0:
        return felix_ims_encode_del_pdn(del_pdn) &&
            felix_send(self, 136, del_pdn, sizeof(del_pdn), NULL);
    case 1: return felix_send(self, 138, stop, sizeof(stop), NULL);
    case 2:
        return felix_ims_encode_reg_feedback(FALSE, clear_feedback) &&
            felix_send(self, 48, clear_feedback, sizeof(clear_feedback), NULL);
    case 3: return felix_send(self, 45, voice, sizeof(voice), NULL);
    case 4: return felix_send(self, 137, start, sizeof(start), NULL);
    case 5: return felix_send(self, 104, self->config[0], self->config_len[0], NULL);
    case 6: return felix_send(self, 104, self->config[1], self->config_len[1], NULL);
    default: return FALSE;
    }
}

static void
felix_maybe_send_reg_feedback(
    FelixExt* self)
{
    guint8 feedback[FELIX_IMS_REG_FEEDBACK_LEN];

    if (self->shutting_down || self->fault || self->pending_msg ||
        !self->initialized || !self->pdn_acked || !self->cp_registered) {
        return;
    }
    if (self->reg_feedback_sent && self->reg_feedback_val) {
        return;
    }
    if (felix_ims_encode_reg_feedback(TRUE, feedback) &&
        felix_send(self, 48, feedback, sizeof(feedback), NULL)) {
        g_message("felix IMS: sent registration feedback (registered=1 rat=1)");
    }
}

static gboolean
felix_data_is_ims_candidate(
    const BinderDataCall* call)
{
    return call && call->active != RADIO_DATA_CALL_INACTIVE &&
        call->status == 0 &&
        call->pcscf && call->pcscf[0] && call->addresses && call->addresses[0];
}

static gboolean
felix_build_pdn(
    FelixExt* self,
    guint8* out,
    gsize* len)
{
    const GSList* l;

    for (l = self->data ? self->data->calls : NULL; l; l = l->next) {
        const BinderDataCall* call = l->data;
        if (felix_data_is_ims_candidate(call)) {
            const char* const* addresses = (const char* const*)call->addresses;
            const char* const* pcscf = (const char* const*)call->pcscf;
            const char* const* dns = (const char* const*)call->dnses;
            const gsize an = g_strv_length(call->addresses);
            const gsize pn = g_strv_length(call->pcscf);
            const gsize dn = call->dnses ? g_strv_length(call->dnses) : 0;

            return felix_ims_encode_pdn(addresses, an, pcscf, pn, dns, dn,
                out, 1024, len);
        }
    }
    return FALSE;
}

static gboolean
felix_context_retry_cb(
    gpointer user_data)
{
    FelixExt* self = user_data;
    self->context_retry_id = 0;
    if (self->bus) felix_ensure_context(self, FALSE);
    else felix_connect_bus(self);
    return G_SOURCE_REMOVE;
}

static void
felix_context_schedule_retry(
    FelixExt* self)
{
    if (!self->context_retry_id && !self->shutting_down) {
        self->context_retry_id = g_timeout_add_seconds_full(
            G_PRIORITY_DEFAULT, 5, felix_context_retry_cb,
            g_object_ref(self), g_object_unref);
    }
}

static void
felix_context_set_done(
    GObject* object,
    GAsyncResult* result,
    gpointer user_data)
{
    FelixExt* self = user_data;
    GError* error = NULL;
    GVariant* reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(object), result, &error);

    self->context_pending = FALSE;
    self->context_recovering = FALSE;
    if (self->shutting_down) {
        if (reply) g_variant_unref(reply);
        g_clear_error(&error);
        g_object_unref(self);
        return;
    }
    if (reply) {
        g_variant_unref(reply);
        self->context_ready = TRUE;
        self->context_retry_id = 0;
        g_message("felix IMS: IMS data context activation accepted; waiting for bearer");
        felix_start_next(self);
    } else {
        g_warning("felix IMS: IMS data context activation failed: %s",
            error ? error->message : "unknown D-Bus error");
        self->context_ready = FALSE;
        felix_context_schedule_retry(self);
    }
    g_clear_error(&error);
    g_object_unref(self);
}

static void
felix_context_properties_done(
    GObject* object,
    GAsyncResult* result,
    gpointer user_data)
{
    FelixExt* self = user_data;
    GError* error = NULL;
    GVariant* reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(object), result, &error);
    gboolean active = FALSE;

    self->context_pending = FALSE;
    if (reply) {
        GVariant* properties = NULL;
        GVariant* value;
        g_variant_get(reply, "(@a{sv})", &properties);
        value = g_variant_lookup_value(properties, "Active",
            G_VARIANT_TYPE_BOOLEAN);
        active = value && g_variant_get_boolean(value);
        if (value) g_variant_unref(value);
        g_variant_unref(properties);
        g_variant_unref(reply);
    }
    if (self->shutting_down) {
        g_clear_error(&error);
        g_object_unref(self);
        return;
    }
    if (active) {
        self->context_ready = TRUE;
        self->context_recovering = FALSE;
        self->context_retry_id = 0;
        g_message("felix IMS: IMS data context is active");
        felix_start_next(self);
    } else if (!error) {
        self->context_pending = TRUE;
        self->context_ready = FALSE;
        self->context_recovering = TRUE;
        g_message("felix IMS: requesting IMS data context activation");
        g_dbus_connection_call(self->bus, "org.ofono", FELIX_CONTEXT_PATH,
            "org.ofono.ConnectionContext", "SetProperty",
            g_variant_new("(sv)", "Active", g_variant_new_boolean(TRUE)),
            NULL, G_DBUS_CALL_FLAGS_NONE, 15000, NULL,
            felix_context_set_done, g_object_ref(self));
    } else {
        g_warning("felix IMS: cannot query IMS data context state: %s",
            error->message);
        self->context_ready = FALSE;
        felix_context_schedule_retry(self);
    }
    g_clear_error(&error);
    g_object_unref(self);
}

static void
felix_ensure_context(
    FelixExt* self,
    gboolean retry)
{
    if (!self->bus || self->context_pending || self->shutting_down) return;
    if (retry) {
        self->context_ready = FALSE;
        self->context_recovering = TRUE;
    }
    if (!retry && self->context_ready) {
        felix_start_next(self);
        return;
    }
    if (self->context_retry_id) {
        g_source_remove(self->context_retry_id);
        self->context_retry_id = 0;
    }
    self->context_pending = TRUE;
    g_dbus_connection_call(self->bus, "org.ofono", FELIX_CONTEXT_PATH,
        "org.ofono.ConnectionContext", "GetProperties", NULL,
        G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
        felix_context_properties_done, g_object_ref(self));
}

static void
felix_bus_ready(
    GObject* object,
    GAsyncResult* result,
    gpointer user_data)
{
    FelixExt* self = user_data;
    GError* error = NULL;
    GDBusConnection* bus = g_bus_get_finish(result, &error);
    (void)object;

    self->bus_pending = FALSE;
    if (self->shutting_down) {
        if (bus) g_object_unref(bus);
    } else if (bus) {
        self->bus = bus;
        felix_ensure_context(self, FALSE);
    } else {
        g_warning("felix IMS: system bus connection failed: %s",
            error ? error->message : "unknown GDBus error");
        felix_context_schedule_retry(self);
    }
    g_clear_error(&error);
    g_object_unref(self);
}

static void
felix_connect_bus(
    FelixExt* self)
{
    if (!self->bus && !self->bus_pending && !self->shutting_down) {
        self->bus_pending = TRUE;
        g_bus_get(G_BUS_TYPE_SYSTEM, NULL, felix_bus_ready, g_object_ref(self));
    }
}

static void
felix_refresh_pdn(
    FelixExt* self,
    gboolean force)
{
    gsize len = 0;

    if (self->fault || self->pending_msg || !self->context_ready ||
        self->init_step < FELIX_INIT_COUNT) return;
    if (!felix_build_pdn(self, self->pdn, &len)) {
        if (!self->waiting_pdn) {
            g_message("felix IMS: waiting for an active IMS data call (%u calls)",
                g_slist_length(self->data ? self->data->calls : NULL));
        }
        self->waiting_pdn = TRUE;
        self->pdn_acked = FALSE;
        self->cp_registered = FALSE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
        return;
    }
    if (!force && self->pdn_acked && len == self->last_pdn_len &&
        !memcmp(self->pdn, self->last_pdn, len)) return;
    self->pdn_acked = FALSE;
    self->cp_registered = FALSE;
    felix_set_registration_state(self, self->registration_seen, FALSE,
        self->registration_feature);
    if (felix_send(self, 105, self->pdn, len, NULL)) {
        const guint offering = self->pdn[28] | (self->pdn[29] << 8);
        g_message("felix IMS: request 105 PDN metadata ip_type=%u offering=%u",
            self->pdn[1], offering);
        self->pdn_len = len;
        self->waiting_pdn = FALSE;
    } else {
        self->fault = TRUE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
    }
}

static void felix_rebuild_call_list(FelixExt* self);
static void felix_offline_step(FelixExt* self);

static void
felix_offline_clear_timers(
    FelixExt* self)
{
    if (self->offline_deadline_id) {
        g_source_remove(self->offline_deadline_id);
        self->offline_deadline_id = 0;
    }
    if (self->offline_dereg_wait_id) {
        g_source_remove(self->offline_dereg_wait_id);
        self->offline_dereg_wait_id = 0;
    }
}

static void
felix_offline_finish(
    FelixExt* self,
    const char* reason,
    gboolean invoke_cb)
{
    BinderFelixOfflineDoneFunc done[2];
    gpointer user_data[2];
    guint count = self->offline_done_count;

    if (count > 2) count = 2;
    for (guint i = 0; i < count; i++) {
        done[i] = self->offline_done[i];
        user_data[i] = self->offline_user_data[i];
        self->offline_done[i] = NULL;
        self->offline_user_data[i] = NULL;
    }
    self->offline_done_count = 0;

    felix_offline_clear_timers(self);
    self->offline_phase = FELIX_OFFLINE_IDLE;
    g_message("felix IMS: graceful offline finished (%s)", reason);
    if (invoke_cb) {
        self->radio_off = TRUE;
        self->bearer_dropped = FALSE;
        self->context_ready = FALSE;
        self->init_step = 0;
        self->initialized = FALSE;
        self->pdn_acked = FALSE;
        self->last_pdn_len = 0;
        self->cp_registered = FALSE;
        self->registration_seen = FALSE;
        self->reg_feedback_sent = FALSE;
        self->reg_feedback_val = FALSE;
        self->reg_deadline = 0;
        self->reg_retry_count = 0;
        if (felix_ims_is_offline_msg(self->pending_msg)) {
            self->reinit_pending = TRUE;
        }
        felix_set_registration_state(self, FALSE, FALSE, 0);
        for (guint i = 0; i < count; i++) {
            if (done[i]) {
                done[i](user_data[i]);
            }
        }
    }
}

static gboolean
felix_offline_deadline_cb(
    gpointer user_data)
{
    FelixExt* self = user_data;
    self->offline_deadline_id = 0;
    if (self->offline_phase != FELIX_OFFLINE_IDLE) {
        g_warning("felix IMS: graceful offline deadline reached (phase=%d pending=%u); proceeding with radio-off",
            (int)self->offline_phase, self->pending_msg);
        felix_offline_finish(self, "deadline timeout", TRUE);
    }
    return G_SOURCE_REMOVE;
}

static gboolean
felix_offline_dereg_timeout_cb(
    gpointer user_data)
{
    FelixExt* self = user_data;
    self->offline_dereg_wait_id = 0;
    if (self->offline_phase == FELIX_OFFLINE_WAIT_3012) {
        FelixImsLifecycle lc = {
            .offline_phase = self->offline_phase,
        };
        g_message("felix IMS: 3012 deregistration wait timed out; continuing teardown");
        self->offline_phase = felix_ims_offline_on_dereg_timeout(&lc);
        felix_offline_step(self);
    }
    return G_SOURCE_REMOVE;
}

static void
felix_offline_step(
    FelixExt* self)
{
    guint8 dereg[FELIX_IMS_DEREG_LEN];
    guint8 del_pdn[FELIX_IMS_DEL_PDN_LEN];
    guint8 clear_reg[FELIX_IMS_REG_FEEDBACK_LEN];
    static const guint8 stop[] = {1, 2};
    gboolean sent = FALSE;

    if (self->offline_phase == FELIX_OFFLINE_IDLE) {
        felix_offline_finish(self, "complete", TRUE);
        return;
    }
    if (self->offline_phase == FELIX_OFFLINE_WAIT_PENDING) {
        return;
    }
    if (self->offline_phase == FELIX_OFFLINE_WAIT_3012) {
        if (!self->offline_dereg_wait_id) {
            self->offline_dereg_wait_id = g_timeout_add(1500,
                felix_offline_dereg_timeout_cb, self);
        }
        return;
    }
    if (self->pending_msg) {
        felix_offline_finish(self, "busy transport", TRUE);
        return;
    }

    switch (self->offline_phase) {
    case FELIX_OFFLINE_DEREG:
        sent = felix_ims_encode_dereg(dereg) &&
            felix_send(self, 103, dereg, sizeof(dereg), NULL);
        break;
    case FELIX_OFFLINE_DEL_PDN:
        sent = felix_ims_encode_del_pdn(del_pdn) &&
            felix_send(self, 136, del_pdn, sizeof(del_pdn), NULL);
        break;
    case FELIX_OFFLINE_STACK_STOP:
        sent = felix_send(self, 138, stop, sizeof(stop), NULL);
        break;
    case FELIX_OFFLINE_CLEAR_REG:
        sent = felix_ims_encode_reg_feedback(FALSE, clear_reg) &&
            felix_send(self, 48, clear_reg, sizeof(clear_reg), NULL);
        break;
    default:
        break;
    }
    if (!sent) {
        felix_offline_finish(self, "send failed", TRUE);
    }
}

static void
felix_release_call_local(
    FelixExt* self,
    guint8 cp_id,
    BINDER_EXT_CALL_DISCONNECT_REASON reason)
{
    FelixCall* call = &self->calls[cp_id];
    if (!call->present) return;
    call->present = FALSE;
    call->local_hangup = FALSE;
    felix_rebuild_call_list(self);
    g_signal_emit(self, felix_signals[SIGNAL_CALL_DISCONNECTED], 0,
        call->info.call_id, reason);
}

static void
felix_reset_init_state(
    FelixExt* self,
    const char* reason)
{
    FelixImsLifecycle lc = {
        .init_step = self->init_step,
        .pending_msg = self->pending_msg,
        .initialized = self->initialized,
        .pdn_acked = self->pdn_acked,
        .cp_registered = self->cp_registered,
        .registration_seen = self->registration_seen,
        .reinit_pending = self->reinit_pending,
        .fault = self->fault,
    };
    gboolean had_calls = FALSE;

    for (guint i = 0; i < FELIX_CALL_COUNT; i++) {
        if (self->calls[i].present) {
            had_calls = TRUE;
            felix_release_call_local(self, (guint8)i,
                BINDER_EXT_CALL_DISCONNECT_UNKNOWN);
        }
    }
    self->pending_answer_cp_id = -1;
    self->pending_hangup_cp_id = -1;
    self->reg_feedback_sent = FALSE;
    self->reg_feedback_val = FALSE;

    if (!self->init_step && !self->initialized && !self->pdn_acked &&
        !self->cp_registered && !self->registration_seen && !self->fault) {
        (void)had_calls;
        return;
    }
    g_message("felix IMS: resetting init state (%s; step=%u init=%d pdn=%d pending=%u)",
        reason, self->init_step, self->initialized ? 1 : 0,
        self->pdn_acked ? 1 : 0, self->pending_msg);
    felix_ims_lifecycle_invalidate(&lc);
    self->init_step = lc.init_step;
    self->initialized = lc.initialized;
    self->pdn_acked = lc.pdn_acked;
    self->last_pdn_len = 0;
    self->cp_registered = lc.cp_registered;
    self->registration_seen = lc.registration_seen;
    self->reinit_pending = lc.reinit_pending;
    if (!self->shutting_down) {
        self->fault = lc.fault;
    }
    self->waiting_pdn = FALSE;
    self->context_ready = FALSE;
    self->reg_deadline = 0;
    felix_set_registration_state(self, FALSE, FALSE, 0);
}

static void
felix_data_changed(
    BinderData* data,
    BINDER_DATA_PROPERTY property,
    void* user_data)
{
    FelixExt* self = user_data;
    (void)data;
    if (property == BINDER_DATA_PROPERTY_CALLS || property == BINDER_DATA_PROPERTY_ANY) {
        guint8 pdn[1024];
        gsize pdn_len = 0;
        const guint call_count = g_slist_length(data ? data->calls : NULL);
        const gboolean has_pdn = felix_build_pdn(self, pdn, &pdn_len);
        FelixImsLifecycle lc = {
            .init_step = self->init_step,
            .pending_msg = self->pending_msg,
            .initialized = self->initialized,
            .pdn_acked = self->pdn_acked,
            .cp_registered = self->cp_registered,
            .registration_seen = self->registration_seen,
            .reinit_pending = self->reinit_pending,
            .radio_off = self->radio_off,
            .bearer_dropped = self->bearer_dropped,
            .fault = self->fault,
            .offline_phase = self->offline_phase,
        };

        g_message("felix IMS: data-call list changed (%u calls)", call_count);
        if (!has_pdn) {
            if (call_count == 0) {
                self->bearer_dropped = TRUE;
                self->reg_retry_count = 0;
                felix_reset_init_state(self, "IMS bearer lost");
                if (!self->radio_off) {
                    felix_ensure_context(self, TRUE);
                }
            } else {
                /* A non-IMS data call (e.g. internet) came up after bearer
                 * drop, proving radio is back online even if 1002(ON) lagged. */
                if (self->radio_off && self->bearer_dropped) {
                    g_message("felix IMS: data call active after bearer drop; clearing radio_off");
                    self->radio_off = FALSE;
                    self->bearer_dropped = FALSE;
                }
                felix_reset_init_state(self, "IMS bearer lost");
                if (!self->radio_off) {
                    felix_ensure_context(self, TRUE);
                }
            }
            return;
        }
        if (!felix_ims_lifecycle_can_init(&lc, TRUE)) {
            if (self->radio_off && !self->bearer_dropped) {
                g_message("felix IMS: ignoring dying IMS bearer while radio is off");
            }
            return;
        }
        self->radio_off = lc.radio_off;
        self->bearer_dropped = lc.bearer_dropped;
        if (self->init_step < FELIX_INIT_COUNT) {
            felix_start_next(self);
        } else {
            felix_refresh_pdn(self, FALSE);
        }
    }
}

static gboolean
felix_hex(
    const char* text,
    guint8** bytes,
    gsize* len)
{
    const gsize chars = text ? strlen(text) : 0;
    guint8* out;

    if (!chars || (chars & 1) || chars > 4096) return FALSE;
    out = g_malloc(chars / 2);
    for (gsize i = 0; i < chars / 2; i++) {
        const int a = g_ascii_xdigit_value(text[i * 2]);
        const int b = g_ascii_xdigit_value(text[i * 2 + 1]);
        if (a < 0 || b < 0) {
            g_free(out);
            return FALSE;
        }
        out[i] = (guint8)((a << 4) | b);
    }
    *bytes = out;
    *len = chars / 2;
    return TRUE;
}

static gboolean
felix_load_config(
    FelixExt* self,
    const char* path)
{
    gchar* contents = NULL;
    gchar** lines;
    gboolean ok = FALSE;

    if (!g_file_get_contents(path, &contents, NULL, NULL)) return FALSE;
    lines = g_strsplit(contents, "\n", -1);
    for (guint i = 0, found = 0; lines[i] && found < 2; i++) {
        gchar* line = g_strstrip(lines[i]);
        if (g_str_has_prefix(line, "104:")) {
            guint8* payload = NULL;
            gsize n = 0;
            if (!felix_hex(line + 4, &payload, &n) || n < 3 || n > 903 ||
                payload[0] != (found == 0 ? 1 : 0) ||
                (gsize)(payload[1] | (payload[2] << 8)) != n - 3) {
                g_free(payload);
                goto done;
            }
            self->config[found] = payload;
            self->config_len[found] = n;
            found++;
        }
    }
    ok = self->config[0] && self->config[1];
done:
    g_strfreev(lines);
    g_free(contents);
    return ok;
}

static gboolean
felix_connected(
    FelixExt* self)
{
    GBinderRemoteObject* remote = NULL;
    GBinderLocalRequest* req = NULL;
    GBinderRemoteReply* reply = NULL;
    GBinderWriter writer;
    GBinderReader reader;
    gint32 transport = -1;
    gint32 status = 0;

    self->sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!self->sm) return FALSE;
    remote = gbinder_servicemanager_get_service_sync(self->sm,
        FELIX_SVC "/rilExternal", &status);
    if (!remote) return FALSE;
    self->remote = remote;
    self->client = gbinder_client_new(remote, FELIX_SVC);
    self->res_object = gbinder_servicemanager_new_local_object(self->sm,
        FELIX_RES, felix_on_res, self);
    self->ind_object = gbinder_servicemanager_new_local_object(self->sm,
        FELIX_IND, felix_on_ind, self);
    if (!self->client || !self->res_object || !self->ind_object) return FALSE;

    req = gbinder_client_new_request(self->client);
    if (!req) return FALSE;
    gbinder_local_request_init_writer(req, &writer);
    gbinder_writer_append_local_object(&writer, self->res_object);
    gbinder_writer_append_local_object(&writer, self->ind_object);
    reply = gbinder_client_transact_sync_reply(self->client, 3, req, &status);
    gbinder_local_request_unref(req);
    if (!reply || status) {
        if (reply) gbinder_remote_reply_unref(reply);
        return FALSE;
    }
    gbinder_remote_reply_init_reader(reply, &reader);
    if (!gbinder_reader_read_int32(&reader, &transport) ||
        !gbinder_reader_read_int32(&reader, &self->client_id) || transport ||
        self->client_id < 0) {
        gbinder_remote_reply_unref(reply);
        return FALSE;
    }
    gbinder_remote_reply_unref(reply);
    self->connected = TRUE;
    felix_active_ext = self;
    g_message("felix IMS: RadioExternal connected; callbacks registered");
    return TRUE;
}

static void
felix_start_next(
    FelixExt* self)
{
    if (self->fault || self->pending_msg || self->shutting_down) return;
    if (self->offline_phase != FELIX_OFFLINE_IDLE) return;
    if (self->radio_off && !self->bearer_dropped) return;
    if (!self->context_ready) return;
    if (self->init_step < FELIX_INIT_COUNT) {
        guint8 pdn[1024];
        gsize pdn_len = 0;

        /* Mirror the verified standalone precondition: establish the IMS
         * bearer before resetting or initializing the modem IMS stack. */
        if (!felix_build_pdn(self, pdn, &pdn_len)) {
            if (!self->waiting_pdn) {
                g_message("felix IMS: waiting for an active IMS data call before stack initialization");
                self->waiting_pdn = TRUE;
            }
            return;
        }
        self->waiting_pdn = FALSE;
        if (!felix_send_init_step(self)) {
            self->fault = TRUE;
            felix_set_registration_state(self, self->registration_seen, FALSE,
                self->registration_feature);
        }
    } else if (!self->initialized) {
        felix_refresh_pdn(self, TRUE);
    } else {
        felix_refresh_pdn(self, !self->pdn_acked);
    }
}

static void
felix_start(
    FelixExt* self)
{
    if (self->connected || self->fault) return;
    if (!self->config[0] && !felix_load_config(self, FELIX_CONFIG_DEFAULT)) {
        self->fault = TRUE;
        g_warning("felix IMS: cannot load verified 104 media configuration");
        return;
    }
    g_message("felix IMS: loaded both 104 media configuration records");
    if (!felix_connected(self)) {
        self->fault = TRUE;
        g_warning("felix IMS: RadioExternal setup failed");
        return;
    }
    felix_connect_bus(self);
}

static guint
felix_call_id_to_o(guint8 id)
{
    return OFONO_CALL_ID_BASE + id;
}

static void
felix_rebuild_call_list(
    FelixExt* self)
{
    guint n = 0;
    for (guint i = 0; i < FELIX_CALL_COUNT; i++) {
        if (self->calls[i].present) {
            self->calls[i].info.call_id = felix_call_id_to_o((guint8)i);
            self->call_ptrs[n++] = &self->calls[i].info;
        }
    }
    self->call_ptrs[n] = NULL;
    g_signal_emit(self, felix_signals[SIGNAL_CALLS_CHANGED], 0);
}

static BINDER_EXT_CALL_STATE
felix_call_state(guint8 state)
{
    switch (state) {
    case 0: return BINDER_EXT_CALL_STATE_ACTIVE;
    case 1: return BINDER_EXT_CALL_STATE_HOLDING;
    case 2: return BINDER_EXT_CALL_STATE_DIALING;
    case 3: return BINDER_EXT_CALL_STATE_ALERTING;
    case 4: return BINDER_EXT_CALL_STATE_INCOMING;
    case 5: return BINDER_EXT_CALL_STATE_WAITING;
    default: return BINDER_EXT_CALL_STATE_INVALID;
    }
}

static void
felix_call_status(
    FelixExt* self,
    const guint8* data,
    gsize len)
{
    FelixImsCallInd ci;
    FelixCall* call;
    if (!felix_ims_decode_call_status(data, len, &ci) || ci.type != 1) {
        self->fault = TRUE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
        return;
    }
    g_message("felix IMS: call status id=%u state=%u state_reason=%u end_cause=%u sip_error=%u%s",
        ci.id, ci.state, ci.state_reason, ci.end_cause, ci.sip_error_code,
        ci.has_sip_error_code ? "" : " (absent)");
    call = &self->calls[ci.id];
    if (ci.state == 6) {
        if (call->present) {
            const guint o_id = felix_call_id_to_o(ci.id);
            const BINDER_EXT_CALL_DISCONNECT_REASON reason = call->local_hangup ?
                BINDER_EXT_CALL_DISCONNECT_LOCAL : BINDER_EXT_CALL_DISCONNECT_REMOTE;
            memset(call, 0, sizeof(*call));
            if (self->dial_wait) self->dial_wait = FALSE;
            self->dial_number[0] = 0;
            self->call_deadline = 0;
            g_signal_emit(self, felix_signals[SIGNAL_CALL_DISCONNECTED], 0,
                o_id, (gint)reason);
            felix_rebuild_call_list(self);
            if (self->shutting_down) {
                /* A plugin removal must not abandon the HIDL callbacks while
                 * a call is live. Defer callback removal until RELEASED. */
                g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,
                    felix_clear_callbacks_idle, g_object_ref(self),
                    g_object_unref);
            }
        } else if (self->dial_wait) {
            self->dial_wait = FALSE;
            self->dial_number[0] = 0;
            self->call_deadline = 0;
            if (!self->pending_msg) {
                felix_complete_op(self, FALSE);
            }
        }
        return;
    }
    gboolean dial_established = FALSE;
    if (!call->present && (ci.state == 4 || ci.state == 5 ||
        (self->dial_wait && (ci.state == 0 || ci.state == 2 || ci.state == 3)))) {
        memset(call, 0, sizeof(*call));
        call->present = TRUE;
        call->info.type = BINDER_EXT_CALL_TYPE_VOICE;
        call->info.flags = BINDER_EXT_CALL_FLAG_IMS |
            ((ci.state == 4 || ci.state == 5) ?
                BINDER_EXT_CALL_FLAG_INCOMING : 0);
        if (!(call->info.flags & BINDER_EXT_CALL_FLAG_INCOMING)) {
            call->info.toa = self->dial_number[0] == '+' ?
                BINDER_EXT_TOA_INTERNATIONAL : BINDER_EXT_TOA_LOCAL;
            g_strlcpy(call->number, self->dial_number, sizeof(call->number));
        }
        call->info.number = call->number;
        if (!(call->info.flags & BINDER_EXT_CALL_FLAG_INCOMING)) {
            self->dial_wait = FALSE;
            self->call_deadline = 0;
            dial_established = TRUE;
        }
    }
    if (call->present) {
        call->info.state = felix_call_state(ci.state);
        if (call->info.state != BINDER_EXT_CALL_STATE_INVALID) {
            felix_rebuild_call_list(self);
        }
    }
    if (dial_established && !self->pending_msg) {
        /* Notify oFono of the real call first (above), then complete the
         * pending dial operation so oFono core never synthesizes a duplicate
         * /ril_1/voicecall01. */
        felix_complete_op(self, TRUE);
    }
}

static void
felix_call_ring(
    FelixExt* self,
    const guint8* data,
    gsize len)
{
    FelixImsRingInd ri;
    FelixCall* call;

    if (!felix_ims_decode_call_ring(data, len, &ri) || ri.type != 1 ||
        ri.number_len >= sizeof(call->number)) {
        self->fault = TRUE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
        return;
    }
    g_message("felix IMS: ring id=%u type=%u release_cause=%u%s",
        ri.id, ri.type, ri.release_cause,
        ri.has_release_cause ? "" : " (absent)");
    if (ri.has_release_cause && ri.release_cause != 0) {
        g_message("felix IMS: ignoring ring id=%u with non-zero release_cause=%u",
            ri.id, ri.release_cause);
        return;
    }
    call = &self->calls[ri.id];
    if (!call->present) memset(call, 0, sizeof(*call));
    call->present = TRUE;
    call->info.call_id = felix_call_id_to_o(ri.id);
    call->info.type = BINDER_EXT_CALL_TYPE_VOICE;
    call->info.state = BINDER_EXT_CALL_STATE_INCOMING;
    call->info.flags = BINDER_EXT_CALL_FLAG_INCOMING | BINDER_EXT_CALL_FLAG_IMS;
    memcpy(call->number, ri.number, ri.number_len);
    call->number[ri.number_len] = 0;
    call->info.number = call->number;
    call->info.toa = call->number[0] == '+' ?
        BINDER_EXT_TOA_INTERNATIONAL : BINDER_EXT_TOA_LOCAL;
    felix_rebuild_call_list(self);
    g_signal_emit(self, felix_signals[SIGNAL_RING], 0);
}

static GBinderLocalReply*
felix_on_res(
    GBinderLocalObject* object,
    GBinderRemoteRequest* request,
    guint code,
    guint flags,
    int* status,
    void* user_data)
{
    FelixExt* self = user_data;
    GBinderReader reader;
    gsize count = 0;
    const FelixResponseInfo* info;
    const guint8* response;
    guint message;
    guint error;
    (void)object;
    (void)flags;
    *status = GBINDER_STATUS_OK;
    if (g_strcmp0(gbinder_remote_request_interface(request), FELIX_RES) || code != 1) {
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    info = gbinder_reader_read_hidl_struct(&reader, FelixResponseInfo);
    response = gbinder_reader_read_hidl_byte_vec(&reader, &count);
    if (!info) {
        g_warning("felix IMS: response callback had no response header");
        return NULL;
    }
    if (info->slot_id != FELIX_SLOT || !self->pending_msg ||
        info->serial != (gint32)self->pending_serial ||
        info->message != (gint32)self->pending_msg) {
        g_message("felix IMS: unmatched response slot %d serial %d message %d",
            info->slot_id, info->serial, info->message);
        return NULL;
    }
    message = self->pending_msg;
    error = info->error;
    g_message("felix IMS: response %u serial %u error %u", message,
        self->pending_serial, error);
    self->pending_msg = 0;
    self->deadline = 0;

    if (self->offline_phase != FELIX_OFFLINE_IDLE) {
        FelixImsLifecycle lc = {
            .init_step = self->init_step,
            .initialized = self->initialized,
            .pdn_acked = self->pdn_acked,
            .cp_registered = self->cp_registered,
            .pending_msg = message,
            .offline_phase = self->offline_phase,
        };
        if (self->op) {
            felix_complete_op(self, !error);
        }
        self->offline_phase = felix_ims_offline_on_response(&lc, message, error);
        self->initialized = lc.initialized;
        self->pdn_acked = lc.pdn_acked;
        felix_offline_step(self);
    } else if (self->reinit_pending && felix_ims_is_offline_msg(message)) {
        g_message("felix IMS: absorbed delayed response %u after cancelled offline",
            message);
        self->reinit_pending = FALSE;
        felix_start_next(self);
    } else if (message == 48 && self->initialized && !self->reinit_pending) {
        self->reg_feedback_sent = TRUE;
        self->reg_feedback_val = !error;
        if (error) {
            g_warning("felix IMS: registration feedback 48 returned error %u",
                error);
        }
        felix_set_registration_state(self, self->registration_seen,
            self->cp_registered, self->registration_feature);
    } else if (felix_ims_is_init_or_pdn_msg(message)) {
        FelixImsLifecycle lc = {
            .init_step = self->init_step,
            .pending_msg = message,
            .initialized = self->initialized,
            .pdn_acked = self->pdn_acked,
            .cp_registered = self->cp_registered,
            .registration_seen = self->registration_seen,
            .reinit_pending = self->reinit_pending,
            .fault = self->fault,
        };
        const gboolean advance = felix_ims_lifecycle_on_init_response(&lc,
            message, error);
        self->init_step = lc.init_step;
        self->initialized = lc.initialized;
        self->pdn_acked = lc.pdn_acked;
        self->reinit_pending = lc.reinit_pending;
        self->fault = lc.fault;
        if (self->fault) {
            felix_set_registration_state(self, self->registration_seen, FALSE,
                self->registration_feature);
        } else if (advance) {
            felix_start_next(self);
        } else if (message == 105 && self->pdn_acked) {
            memcpy(self->last_pdn, self->pdn, self->pdn_len);
            self->last_pdn_len = self->pdn_len;
            self->waiting_pdn = FALSE;
            self->reg_deadline = self->cp_registered ? 0 :
                (g_get_monotonic_time() + 15000000);
            felix_set_registration_state(self, self->registration_seen,
                self->cp_registered, self->registration_feature);
            felix_maybe_send_reg_feedback(self);
        }
    } else if (message == 100) {
        if (error) {
            self->dial_wait = FALSE;
            self->call_deadline = 0;
            felix_complete_op(self, FALSE);
        } else if (!self->dial_wait) {
            /* Indication 3011 already arrived and notified oFono. */
            felix_complete_op(self, TRUE);
        }
        /* Otherwise defer dial completion until indication 3011 notifies
         * oFono of the real call, preventing a synthesized duplicate call. */
    } else if (message == 101) {
        const gint cp_id = self->pending_answer_cp_id;
        self->pending_answer_cp_id = -1;
        if (error && cp_id >= 0 && cp_id < FELIX_CALL_COUNT &&
            self->calls[cp_id].present &&
            self->calls[cp_id].info.state == BINDER_EXT_CALL_STATE_INCOMING) {
            g_warning("felix IMS: answer rejected (error %u); clearing orphaned incoming call id=%d",
                error, cp_id);
            felix_release_call_local(self, (guint8)cp_id,
                BINDER_EXT_CALL_DISCONNECT_UNKNOWN);
        }
        felix_complete_op(self, !error);
    } else if (message == 102) {
        const gint cp_id = self->pending_hangup_cp_id;
        self->pending_hangup_cp_id = -1;
        if (error && cp_id >= 0 && cp_id < FELIX_CALL_COUNT &&
            self->calls[cp_id].present && self->calls[cp_id].local_hangup) {
            g_warning("felix IMS: hangup rejected (error %u); clearing orphaned call id=%d",
                error, cp_id);
            felix_release_call_local(self, (guint8)cp_id,
                BINDER_EXT_CALL_DISCONNECT_LOCAL);
        }
        felix_complete_op(self, !error);
    } else {
        felix_complete_op(self, !error);
    }
    (void)response;
    (void)count;
    return NULL;
}

static GBinderLocalReply*
felix_on_ind(
    GBinderLocalObject* object,
    GBinderRemoteRequest* request,
    guint code,
    guint flags,
    int* status,
    void* user_data)
{
    FelixExt* self = user_data;
    GBinderReader reader;
    gint32 message = -1, slot = -1, length = -1;
    gsize count = 0;
    const guint8* data;
    (void)object;
    (void)flags;
    *status = GBINDER_STATUS_OK;
    if (g_strcmp0(gbinder_remote_request_interface(request), FELIX_IND)) return NULL;
    if (code != 1) {
        self->fault = TRUE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    if (!gbinder_reader_read_int32(&reader, &message) ||
        !gbinder_reader_read_int32(&reader, &slot)) return NULL;
    data = gbinder_reader_read_hidl_byte_vec(&reader, &count);
    gbinder_reader_read_int32(&reader, &length);
    if (message == 1002 && data && count >= 4) {
        if (data[0] == 10 && !data[1] && !data[2] && !data[3]) {
            if (self->radio_off) {
                g_message("felix IMS: indication 1002 radio on");
                self->radio_off = FALSE;
                self->bearer_dropped = FALSE;
                felix_ensure_context(self, FALSE);
                felix_start_next(self);
            }
        } else {
            self->radio_off = TRUE;
            self->bearer_dropped = FALSE;
            felix_reset_init_state(self, "indication 1002 radio off");
        }
        return NULL;
    }
    if (slot != FELIX_SLOT) return NULL;
    if (message == 3012 || message == 3010 || message == 3011) {
        g_message("felix IMS: indication %d received (%" G_GSIZE_FORMAT
            " bytes)", message, count);
    }
    if (!data || length < 0 || (gsize)length != count) {
        if (message == 3010 || message == 3011 || message == 3012) {
            self->fault = TRUE;
            felix_set_registration_state(self, self->registration_seen, FALSE,
                self->registration_feature);
        }
        return NULL;
    }
    if (message == 3012) {
        FelixImsRegInd ri;
        if (!felix_ims_decode_registration(data, count, &ri)) {
            self->fault = TRUE;
            felix_set_registration_state(self, FALSE, FALSE, 0);
        } else {
            if (self->offline_phase == FELIX_OFFLINE_WAIT_3012) {
                FelixImsLifecycle lc = {
                    .cp_registered = self->cp_registered,
                    .offline_phase = self->offline_phase,
                };
                g_message("felix IMS: offline 3012 state %u reason %u feature %u",
                    ri.state, ri.reason, ri.feature);
                self->offline_phase = felix_ims_offline_on_3012(&lc, ri.state);
                self->cp_registered = lc.cp_registered;
                if (self->offline_phase != FELIX_OFFLINE_WAIT_3012) {
                    if (self->offline_dereg_wait_id) {
                        g_source_remove(self->offline_dereg_wait_id);
                        self->offline_dereg_wait_id = 0;
                    }
                    felix_offline_step(self);
                }
                return NULL;
            }
            const gboolean ok = !self->radio_off &&
                self->offline_phase == FELIX_OFFLINE_IDLE &&
                ri.state == 2 && ri.reason == 0;
            g_message("felix IMS: registration state %u reason %u feature %u%s",
                ri.state, ri.reason, ri.feature,
                self->radio_off ? " (ignored: radio_off)" : "");
            if (self->radio_off || self->shutting_down) {
                return NULL;
            }
            self->cp_registered = ok;
            if (ok) {
                self->reg_deadline = 0;
                self->reg_retry_count = 0;
                felix_maybe_send_reg_feedback(self);
                felix_set_registration_state(self, TRUE, TRUE, ri.feature);
            } else {
                self->reg_feedback_sent = FALSE;
                self->reg_feedback_val = FALSE;
                felix_set_registration_state(self, TRUE, FALSE, ri.feature);
            }
        }
    } else if (message == 3010) {
        if (!self->shutting_down) {
            felix_call_ring(self, data, count);
        }
    } else if (message == 3011) {
        if (!self->shutting_down || self->shutdown_ref_held) {
            felix_call_status(self, data, count);
        }
    } else if (message == 3005 && count >= 5 && (!data[0] || data[4] != 1)) {
        felix_reset_init_state(self, "indication 3005 stack down");
    }
    return NULL;
}

static gboolean
felix_watchdog(gpointer user_data)
{
    FelixExt* self = user_data;
    if (self->pending_msg && self->deadline &&
        g_get_monotonic_time() >= self->deadline) {
        FelixImsLifecycle lc = {
            .init_step = self->init_step,
            .pending_msg = self->pending_msg,
            .initialized = self->initialized,
            .pdn_acked = self->pdn_acked,
            .cp_registered = self->cp_registered,
            .registration_seen = self->registration_seen,
            .reinit_pending = self->reinit_pending,
            .fault = self->fault,
        };
        g_warning("felix IMS: request %u serial %u timed out waiting for response",
            self->pending_msg, self->pending_serial);
        const gboolean absorbed = felix_ims_lifecycle_on_timeout(&lc);
        self->pending_msg = 0;
        self->deadline = 0;
        self->init_step = lc.init_step;
        self->initialized = lc.initialized;
        self->pdn_acked = lc.pdn_acked;
        self->reinit_pending = lc.reinit_pending;
        self->fault = lc.fault;
        if (absorbed) {
            felix_start_next(self);
        } else {
            felix_set_registration_state(self, self->registration_seen, FALSE,
                self->registration_feature);
            felix_complete_op(self, FALSE);
        }
    }
    if (self->dial_wait && self->call_deadline &&
        g_get_monotonic_time() >= self->call_deadline) {
        self->dial_wait = FALSE;
        self->call_deadline = 0;
        self->fault = TRUE;
        felix_set_registration_state(self, self->registration_seen, FALSE,
            self->registration_feature);
        felix_complete_op(self, FALSE);
    }
    if (self->initialized && self->pdn_acked && !self->cp_registered &&
        !self->pending_msg && !self->radio_off && !self->fault &&
        self->offline_phase == FELIX_OFFLINE_IDLE && !self->dial_wait &&
        self->reg_deadline && g_get_monotonic_time() >= self->reg_deadline) {
        gboolean any_call = FALSE;
        for (guint i = 0; i < FELIX_CALL_COUNT; i++) {
            if (self->calls[i].present) { any_call = TRUE; break; }
        }
        self->reg_deadline = 0;
        if (!any_call && self->reg_retry_count < 2) {
            self->reg_retry_count++;
            g_warning("felix IMS: 3012 registration not received within 15s of request 105; retrying initialization (attempt %u/2)",
                self->reg_retry_count);
            felix_reset_init_state(self, "registration timeout");
            felix_start_next(self);
        }
    }
    return G_SOURCE_CONTINUE;
}

static const BinderExtCallInfo* const*
felix_get_calls(BinderExtCall* ext)
{
    return FELIX_EXT(ext)->call_ptrs;
}

static guint
felix_call_operation(
    FelixExt* self,
    guint msg,
    const guint8* payload,
    gsize len,
    gboolean require_registration,
    BinderExtCallResultFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    FelixOp* op;
    if ((require_registration && !self->registration_ok) ||
        !self->connected || self->pending_msg || self->fault) return 0;
    op = g_new0(FelixOp, 1);
    op->id = ++self->next_op_id;
    op->call_complete = complete;
    op->destroy = destroy;
    op->user_data = user_data;
    if (!felix_send(self, msg, payload, len, op)) {
        g_free(op);
        return 0;
    }
    return op->id;
}

static guint
felix_dial(
    BinderExtCall* ext,
    const char* number,
    BINDER_EXT_TOA toa,
    BINDER_EXT_CALL_CLIR clir,
    BINDER_EXT_CALL_DIAL_FLAGS flags,
    BinderExtCallResultFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    FelixExt* self = FELIX_EXT(ext);
    (void)toa;
    (void)flags;
    if (clir != BINDER_EXT_CALL_CLIR_DEFAULT) {
        g_message("felix IMS: dial declined (clir=%d)", (int)clir);
        return 0;
    }
    if (self->dial_wait) {
        g_message("felix IMS: dial declined (dial_wait active)");
        return 0;
    }
    for (guint i = 0; i < FELIX_CALL_COUNT; i++) {
        if (self->calls[i].present) {
            g_message("felix IMS: dial declined (active call id=%u)", i);
            return 0;
        }
    }
    if (!felix_ims_encode_dial(number, self->dial_payload)) {
        g_message("felix IMS: dial declined (number format unsupported)");
        return 0;
    }
    g_strlcpy(self->dial_number, number, sizeof(self->dial_number));
    self->dial_wait = TRUE;
    self->call_deadline = g_get_monotonic_time() + 30000000;
    if (felix_call_operation(self, 100, self->dial_payload,
        sizeof(self->dial_payload), TRUE, complete, destroy, user_data)) return self->next_op_id;
    g_message("felix IMS: dial declined (transport/state not ready)");
    self->dial_wait = FALSE;
    self->call_deadline = 0;
    return 0;
}

static guint
felix_answer(
    BinderExtCall* ext,
    BINDER_EXT_CALL_ANSWER_FLAGS flags,
    BinderExtCallResultFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    FelixExt* self = FELIX_EXT(ext);
    guint8 payload[FELIX_IMS_ANSWER_LEN];
    (void)flags;
    for (guint i = 0; i < FELIX_CALL_COUNT; i++) {
        if (self->calls[i].present &&
            (self->calls[i].info.flags & BINDER_EXT_CALL_FLAG_INCOMING)) {
            guint op = felix_ims_encode_answer(payload) ? felix_call_operation(self,
                101, payload, sizeof(payload), TRUE, complete, destroy, user_data) : 0;
            if (op) self->pending_answer_cp_id = (gint)i;
            return op;
        }
    }
    return 0;
}

static guint
felix_hangup(
    BinderExtCall* ext,
    guint call_id,
    BINDER_EXT_CALL_HANGUP_REASON reason,
    BINDER_EXT_CALL_HANGUP_FLAGS flags,
    BinderExtCallResultFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    FelixExt* self = FELIX_EXT(ext);
    guint8 payload[FELIX_IMS_HANGUP_LEN];
    guint8 cp_id;
    (void)flags;
    if ((reason != BINDER_EXT_CALL_HANGUP_TERMINATE &&
        reason != BINDER_EXT_CALL_HANGUP_IGNORE &&
        reason != BINDER_EXT_CALL_HANGUP_REJECT) ||
        call_id < OFONO_CALL_ID_BASE || call_id >= OFONO_CALL_ID_BASE + 256) return 0;
    cp_id = (guint8)(call_id - OFONO_CALL_ID_BASE);
    if (!self->calls[cp_id].present || !felix_ims_encode_hangup(cp_id, payload)) return 0;
    guint op = felix_call_operation(self, 102, payload, sizeof(payload), FALSE,
        complete, destroy, user_data);
    if (op) {
        self->calls[cp_id].local_hangup = TRUE;
        self->pending_hangup_cp_id = (gint)cp_id;
    }
    return op;
}

static void
felix_cancel(BinderExtCall* ext, guint id)
{
    FelixExt* self = FELIX_EXT(ext);
    if (self->op && self->op->id == id) {
        FelixOp* op = self->op;
        self->op = NULL;
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
    }
}

static gulong
felix_add_signal(BinderExtCall* ext, const char* signal,
    GCallback handler, void* data)
{
    return g_signal_connect(ext, signal, handler, data);
}

static gulong felix_add_calls(BinderExtCall* e, BinderExtCallFunc h, void* d)
    { return felix_add_signal(e, "calls-changed", G_CALLBACK(h), d); }
static gulong felix_add_ring(BinderExtCall* e, BinderExtCallFunc h, void* d)
    { return felix_add_signal(e, "ring", G_CALLBACK(h), d); }
static gulong felix_add_disconnect(BinderExtCall* e, BinderExtCallDisconnectFunc h, void* d)
    { return felix_add_signal(e, "call-disconnected", G_CALLBACK(h), d); }
static gulong felix_add_ringback(BinderExtCall* e, BinderExtCallRingbackToneFunc h, void* d)
    { return felix_add_signal(e, "ringback-tone", G_CALLBACK(h), d); }

static void
felix_remove_handler(BinderExtCall* ext, gulong id)
{
    if (id) g_signal_handler_disconnect(ext, id);
}

static void
felix_ext_call_iface_init(BinderExtCallInterface* iface)
{
    iface->flags = BINDER_EXT_CALL_INTERFACE_FLAG_IMS_SUPPORT |
        BINDER_EXT_CALL_INTERFACE_FLAG_IMS_REQUIRED;
    iface->version = BINDER_EXT_CALL_INTERFACE_VERSION;
    iface->get_calls = felix_get_calls;
    iface->dial = felix_dial;
    iface->answer = felix_answer;
    iface->hangup = felix_hangup;
    iface->cancel = felix_cancel;
    iface->add_calls_changed_handler = felix_add_calls;
    iface->add_disconnect_handler = felix_add_disconnect;
    iface->add_ring_handler = felix_add_ring;
    iface->add_ringback_tone_handler = felix_add_ringback;
    iface->remove_handler = felix_remove_handler;
}

static BINDER_EXT_IMS_STATE
felix_ims_get_state(BinderExtIms* ext)
{
    FelixExt* self = FELIX_EXT(ext);
    if (self->registration_ok) return BINDER_EXT_IMS_STATE_REGISTERED;
    if (self->pending_msg || (self->connected && !self->fault))
        return BINDER_EXT_IMS_STATE_REGISTERING;
    return self->registration_seen ? BINDER_EXT_IMS_STATE_NOT_REGISTERED :
        BINDER_EXT_IMS_STATE_UNKNOWN;
}

static guint
felix_ims_set_registration(BinderExtIms* ext,
    BINDER_EXT_IMS_REGISTRATION registration,
    BinderExtImsResultFunc complete,
    GDestroyNotify destroy,
    void* user_data);

static gboolean
felix_reg_idle_cb(gpointer user_data)
{
    FelixRegIdle* idle = user_data;
    const guint id = idle->op ? idle->op->id : 0;
    if (idle->op) {
        if (idle->op->ims_complete) {
            idle->op->ims_complete(BINDER_EXT_IMS(idle->self),
                BINDER_EXT_IMS_RESULT_OK, idle->op->user_data);
        }
        if (idle->op->destroy) idle->op->destroy(idle->op->user_data);
        g_free(idle->op);
        idle->op = NULL;
    }
    if (id) g_hash_table_remove(idle->self->registration_idle,
        GUINT_TO_POINTER(id));
    return G_SOURCE_REMOVE;
}

static void
felix_reg_idle_free(gpointer user_data)
{
    FelixRegIdle* idle = user_data;
    if (idle->op) {
        if (idle->op->destroy) idle->op->destroy(idle->op->user_data);
        g_free(idle->op);
    }
    g_object_unref(idle->self);
    g_free(idle);
}

static guint
felix_ims_set_registration(BinderExtIms* ext,
    BINDER_EXT_IMS_REGISTRATION registration,
    BinderExtImsResultFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    FelixExt* self = FELIX_EXT(ext);
    FelixOp* op;
    guint id;
    if (registration != BINDER_EXT_IMS_REGISTRATION_ON) return 0;
    op = g_new0(FelixOp, 1);
    op->ims_complete = complete;
    op->destroy = destroy;
    op->user_data = user_data;
    id = op->id = ++self->next_op_id;
    if (self->registration_ok) {
        FelixRegIdle* idle = g_new0(FelixRegIdle, 1);
        guint source;
        idle->self = g_object_ref(self);
        idle->op = op;
        source = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, felix_reg_idle_cb,
            idle, felix_reg_idle_free);
        g_hash_table_insert(self->registration_idle, GUINT_TO_POINTER(id),
            GUINT_TO_POINTER(source));
        return id;
    }
    self->registration_waiters = g_list_append(self->registration_waiters, op);
    felix_start(self);
    return id;
}

static void
felix_ims_cancel(BinderExtIms* ext, guint id)
{
    FelixExt* self = FELIX_EXT(ext);
    GList* l;
    for (l = self->registration_waiters; l; l = l->next) {
        FelixOp* op = l->data;
        if (op->id == id) {
            self->registration_waiters = g_list_delete_link(self->registration_waiters, l);
            if (op->destroy) op->destroy(op->user_data);
            g_free(op);
            return;
        }
    }
    gpointer value = g_hash_table_lookup(self->registration_idle,
        GUINT_TO_POINTER(id));
    if (value) {
        const guint source = GPOINTER_TO_UINT(value);
        g_hash_table_remove(self->registration_idle, GUINT_TO_POINTER(id));
        g_source_remove(source);
    }
}

static gulong
felix_ims_add_state_handler(BinderExtIms* ext, BinderExtImsFunc handler, void* data)
{
    return g_signal_connect(ext, "state-changed", G_CALLBACK(handler), data);
}

static void
felix_ims_remove_handler(BinderExtIms* ext, gulong id)
{
    if (id) g_signal_handler_disconnect(ext, id);
}

static void
felix_ext_ims_iface_init(BinderExtImsInterface* iface)
{
    iface->flags = BINDER_EXT_IMS_INTERFACE_FLAG_VOICE_SUPPORT;
    iface->version = BINDER_EXT_IMS_INTERFACE_VERSION;
    iface->get_state = felix_ims_get_state;
    iface->set_registration = felix_ims_set_registration;
    iface->cancel = felix_ims_cancel;
    iface->add_state_handler = felix_ims_add_state_handler;
    iface->remove_handler = felix_ims_remove_handler;
}

static void
felix_ext_init(FelixExt* self)
{
    self->client_id = -1;
    self->pending_answer_cp_id = -1;
    self->pending_hangup_cp_id = -1;
    self->next_op_id = 100;
    self->calls = g_new0(FelixCall, FELIX_CALL_COUNT);
    self->call_ptrs = g_new0(const BinderExtCallInfo*, FELIX_CALL_COUNT + 1);
    self->registration_idle = g_hash_table_new(g_direct_hash, g_direct_equal);
    self->timeout_id = g_timeout_add_seconds(1, felix_watchdog, self);
}

static void
felix_clear_callbacks(FelixExt* self)
{
    if (self->connected && self->client && self->client_id >= 0) {
        GBinderLocalRequest* request = gbinder_client_new_request(self->client);
        if (request) {
            GBinderWriter writer;
            GBinderRemoteReply* reply;
            gint status = 0;
            gbinder_local_request_init_writer(request, &writer);
            gbinder_writer_append_int32(&writer, self->client_id);
            reply = gbinder_client_transact_sync_reply(self->client, 4,
                request, &status);
            if (reply) gbinder_remote_reply_unref(reply);
            gbinder_local_request_unref(request);
            if (!status) {
                self->connected = FALSE;
                self->client_id = -1;
            }
        }
    }
}

static gboolean
felix_clear_callbacks_idle(gpointer user_data)
{
    FelixExt* self = user_data;
    gboolean active = FALSE;
    for (guint i = 0; i < FELIX_CALL_COUNT; i++) active |= self->calls[i].present;
    if (!active) {
        felix_clear_callbacks(self);
        if (self->shutdown_ref_held) {
            self->shutdown_ref_held = FALSE;
            g_object_unref(self);
        }
    }
    return G_SOURCE_REMOVE;
}

static void
felix_ext_finalize(GObject* object)
{
    FelixExt* self = FELIX_EXT(object);
    if (self->data && self->data_handler) {
        binder_data_remove_handler(self->data, self->data_handler);
    }
    binder_data_unref(self->data);
    felix_offline_clear_timers(self);
    self->offline_done_count = 0;
    self->offline_done[0] = NULL;
    self->offline_done[1] = NULL;
    self->offline_user_data[0] = NULL;
    self->offline_user_data[1] = NULL;
    if (felix_active_ext == self) {
        felix_active_ext = NULL;
    }
    if (self->timeout_id) g_source_remove(self->timeout_id);
    if (self->context_retry_id) g_source_remove(self->context_retry_id);
    if (self->bus) g_object_unref(self->bus);
    for (guint i = 0; i < 2; i++) g_free(self->config[i]);
    felix_clear_callbacks(self);
    if (self->op) {
        if (self->op->destroy) self->op->destroy(self->op->user_data);
        g_free(self->op);
    }
    while (self->registration_waiters) {
        FelixOp* op = self->registration_waiters->data;
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
        self->registration_waiters = g_list_delete_link(
            self->registration_waiters, self->registration_waiters);
    }
    g_hash_table_destroy(self->registration_idle);
    if (self->ind_object) gbinder_local_object_drop(self->ind_object);
    if (self->res_object) gbinder_local_object_drop(self->res_object);
    if (self->client) gbinder_client_unref(self->client);
    if (self->remote) gbinder_remote_object_unref(self->remote);
    if (self->sm) gbinder_servicemanager_unref(self->sm);
    g_free(self->calls);
    g_free(self->call_ptrs);
    G_OBJECT_CLASS(felix_ext_parent_class)->finalize(object);
}

static void
felix_ext_class_init(FelixExtClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = felix_ext_finalize;
    felix_signals[SIGNAL_CALLS_CHANGED] = g_signal_new("calls-changed",
        G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
        G_TYPE_NONE, 0);
    felix_signals[SIGNAL_CALL_DISCONNECTED] = g_signal_new("call-disconnected",
        G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
        G_TYPE_NONE, 2, G_TYPE_UINT, G_TYPE_INT);
    felix_signals[SIGNAL_RING] = g_signal_new("ring", G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
    felix_signals[SIGNAL_RINGBACK] = g_signal_new("ringback-tone",
        G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
        G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
    felix_signals[SIGNAL_IMS_STATE_CHANGED] = g_signal_new("state-changed",
        G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
        G_TYPE_NONE, 0);
}

static gpointer
felix_slot_get_interface(BinderExtSlot* slot, GType type)
{
    FelixExt* ext = FELIX_SLOT_OBJ(slot)->ext;
    if (type == BINDER_EXT_TYPE_CALL || type == BINDER_EXT_TYPE_IMS) return ext;
    return NULL;
}

static void
felix_shutdown_deregister(FelixExt* self)
{
    FelixImsLifecycle lc;
    gint64 limit;

    if (!self->connected || self->fault || self->radio_off ||
        self->offline_phase != FELIX_OFFLINE_IDLE) {
        return;
    }
    lc = (FelixImsLifecycle) {
        .init_step = self->init_step,
        .pending_msg = self->pending_msg,
        .initialized = self->initialized,
        .pdn_acked = self->pdn_acked,
        .cp_registered = self->cp_registered,
        .reg_feedback_sent = self->reg_feedback_sent,
        .registration_seen = self->registration_seen,
        .reinit_pending = self->reinit_pending,
        .radio_off = self->radio_off,
        .bearer_dropped = self->bearer_dropped,
        .fault = self->fault,
        .offline_phase = self->offline_phase,
    };
    self->offline_phase = felix_ims_offline_begin(&lc);
    if (self->offline_phase == FELIX_OFFLINE_IDLE) {
        return;
    }
    g_message("felix IMS: starting graceful shutdown teardown (phase=%d)",
        (int)self->offline_phase);
    g_object_ref(self);
    felix_offline_step(self);
    limit = g_get_monotonic_time() + 1500000;
    while (self->offline_phase != FELIX_OFFLINE_IDLE &&
        g_get_monotonic_time() < limit) {
        if (!g_main_context_iteration(NULL, FALSE)) {
            g_usleep(5000);
        }
    }
    if (self->offline_phase != FELIX_OFFLINE_IDLE) {
        g_warning("felix IMS: graceful shutdown deadline reached (phase=%d pending=%u)",
            (int)self->offline_phase, self->pending_msg);
        felix_offline_finish(self, "shutdown timeout", FALSE);
    }
    g_object_unref(self);
}

static void
felix_cancel_pending_callbacks(FelixExt* self)
{
    if (self->timeout_id) {
        g_source_remove(self->timeout_id);
        self->timeout_id = 0;
    }
    if (self->context_retry_id) {
        g_source_remove(self->context_retry_id);
        self->context_retry_id = 0;
    }
    if (self->op) {
        FelixOp* op = self->op;
        self->op = NULL;
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
    }
    while (self->registration_waiters) {
        FelixOp* op = self->registration_waiters->data;
        if (op->destroy) op->destroy(op->user_data);
        g_free(op);
        self->registration_waiters = g_list_delete_link(
            self->registration_waiters, self->registration_waiters);
    }
    if (self->registration_idle) {
        GHashTableIter iter;
        gpointer key, value;
        g_hash_table_iter_init(&iter, self->registration_idle);
        while (g_hash_table_iter_next(&iter, &key, &value)) {
            g_source_remove(GPOINTER_TO_UINT(value));
        }
        g_hash_table_remove_all(self->registration_idle);
    }
    felix_offline_clear_timers(self);
    self->offline_done_count = 0;
    self->offline_done[0] = NULL;
    self->offline_done[1] = NULL;
    self->offline_user_data[0] = NULL;
    self->offline_user_data[1] = NULL;
}

static void
felix_slot_shutdown(BinderExtSlot* slot)
{
    FelixSlot* self = FELIX_SLOT_OBJ(slot);
    if (self->ext) {
        gboolean active = FALSE;
        self->ext->shutting_down = TRUE;
        if (felix_active_ext == self->ext) {
            felix_active_ext = NULL;
        }
        /* Drop BinderData reference immediately while RadioClients are still
         * valid, preventing BinderDataObject finalization after service
         * disconnect (which otherwise causes SIGSEGV on oFono shutdown). */
        if (self->ext->data) {
            if (self->ext->data_handler) {
                binder_data_remove_handler(self->ext->data,
                    self->ext->data_handler);
                self->ext->data_handler = 0;
            }
            binder_data_unref(self->ext->data);
            self->ext->data = NULL;
        }
        /* Cancel all timers, idle sources, and caller callbacks before any
         * shutdown pumping so callbacks cannot touch destroyed oFono objects. */
        felix_cancel_pending_callbacks(self->ext);
        for (guint i = 0; i < FELIX_CALL_COUNT; i++) active |= self->ext->calls[i].present;
        if (!active) {
            felix_shutdown_deregister(self->ext);
            felix_set_registration_state(self->ext, self->ext->registration_seen,
                FALSE, self->ext->registration_feature);
            felix_clear_callbacks(self->ext);
        } else {
            felix_set_registration_state(self->ext, self->ext->registration_seen,
                FALSE, self->ext->registration_feature);
            /* Keep the Binder callback targets alive until the modem reports
             * RELEASED. The IMS stack itself is deliberately left running. */
            self->ext->shutdown_ref_held = TRUE;
            g_object_ref(self->ext);
        }
        g_object_unref(self->ext);
        self->ext = NULL;
    }
}

static void
felix_slot_class_init(FelixSlotClass* klass)
{
    BinderExtSlotClass* slot_class = (BinderExtSlotClass*)klass;
    slot_class->get_interface = felix_slot_get_interface;
    slot_class->shutdown = felix_slot_shutdown;
}

static void
felix_slot_init(FelixSlot* self)
{
    self->ext = g_object_new(FELIX_TYPE_EXT, NULL);
}

static BinderExtSlot*
felix_plugin_new_slot(BinderExtPlugin* plugin,
    RadioInstance* radio, GHashTable* params)
{
    return g_object_new(FELIX_TYPE_SLOT, NULL);
}

static BinderExtSlot*
felix_plugin_new_slot_with_data(BinderExtPlugin* plugin,
    RadioInstance* radio, GHashTable* params, gpointer data)
{
    FelixSlot* slot = g_object_new(FELIX_TYPE_SLOT, NULL);
    const char* path = params ? g_hash_table_lookup(params, "config") : NULL;
    if (data) {
        slot->ext->data = binder_data_ref(data);
        slot->ext->data_handler = binder_data_add_property_handler(data,
            BINDER_DATA_PROPERTY_CALLS, felix_data_changed, slot->ext);
    }
    if (path && !felix_load_config(slot->ext, path)) {
        slot->ext->fault = TRUE;
        g_warning("felix IMS: invalid 104 configuration input");
    }
    felix_start(slot->ext);
    return (BinderExtSlot*)slot;
}

static void
felix_plugin_class_init(FelixPluginClass* klass)
{
    BinderExtPluginClass* plugin_class = (BinderExtPluginClass*)klass;
    plugin_class->plugin_name = "felix-ims";
    plugin_class->new_slot = felix_plugin_new_slot;
    plugin_class->new_slot_with_data = felix_plugin_new_slot_with_data;
}

static void
felix_plugin_init(FelixPlugin* self)
{
}

void
binder_felix_ims_register(void)
{
    static FelixPlugin* plugin;
    if (!plugin) {
        plugin = g_object_new(FELIX_TYPE_PLUGIN, NULL);
        binder_ext_plugin_register((BinderExtPlugin*)plugin);
    }
}

static FelixExt*
felix_resolve_ext_for_offline(
    BinderExtSlot* slot)
{
    if (slot && G_TYPE_CHECK_INSTANCE_TYPE(slot, FELIX_TYPE_SLOT)) {
        return FELIX_SLOT_OBJ(slot)->ext;
    }
    /* On dual-SIM shared-baseband devices (e.g. Pixel Fold where URfkill
     * powers off /ril_0 first), coordinate with the active felix-ims slot
     * so 103->136->138->48(0) completes before RF shuts down. Remains NULL
     * on any device where felix-ims is not explicitly enabled. */
    return felix_active_ext;
}

gboolean
binder_felix_ims_prepare_offline(
    BinderExtSlot* slot,
    BinderFelixOfflineDoneFunc done,
    gpointer user_data)
{
    FelixExt* self = felix_resolve_ext_for_offline(slot);
    FelixImsLifecycle lc;

    if (!self || !self->connected || self->shutting_down) {
        return FALSE;
    }
    if (self->offline_phase != FELIX_OFFLINE_IDLE) {
        /* Teardown already in progress (e.g. triggered by sibling slot):
         * queue this slot's continuation so it waits for the same bounded
         * teardown rather than cutting RF early. */
        if (self->offline_done_count < 2) {
            self->offline_done[self->offline_done_count] = done;
            self->offline_user_data[self->offline_done_count] = user_data;
            self->offline_done_count++;
            return TRUE;
        }
        return FALSE;
    }
    lc = (FelixImsLifecycle) {
        .init_step = self->init_step,
        .pending_msg = self->pending_msg,
        .initialized = self->initialized,
        .pdn_acked = self->pdn_acked,
        .cp_registered = self->cp_registered,
        .reg_feedback_sent = self->reg_feedback_sent,
        .registration_seen = self->registration_seen,
        .reinit_pending = self->reinit_pending,
        .radio_off = self->radio_off,
        .bearer_dropped = self->bearer_dropped,
        .fault = self->fault,
        .offline_phase = self->offline_phase,
    };
    self->offline_phase = felix_ims_offline_begin(&lc);
    if (self->offline_phase == FELIX_OFFLINE_IDLE) {
        return FALSE;
    }
    g_message("felix IMS: starting graceful pre-offline teardown (phase=%d, sibling=%d)",
        (int)self->offline_phase,
        (slot && G_TYPE_CHECK_INSTANCE_TYPE(slot, FELIX_TYPE_SLOT)) ? 0 : 1);
    self->offline_done[0] = done;
    self->offline_user_data[0] = user_data;
    self->offline_done_count = 1;
    self->offline_deadline_id = g_timeout_add(3000,
        felix_offline_deadline_cb, self);
    felix_offline_step(self);
    return TRUE;
}

void
binder_felix_ims_cancel_offline(
    BinderExtSlot* slot)
{
    FelixExt* self = felix_resolve_ext_for_offline(slot);

    if (!self || self->offline_phase == FELIX_OFFLINE_IDLE) {
        return;
    }
    g_message("felix IMS: cancelling graceful offline teardown (phase=%d pending=%u)",
        (int)self->offline_phase, self->pending_msg);
    felix_offline_clear_timers(self);
    self->offline_done_count = 0;
    self->offline_done[0] = NULL;
    self->offline_done[1] = NULL;
    self->offline_user_data[0] = NULL;
    self->offline_user_data[1] = NULL;
    {
        FelixImsLifecycle lc = {
            .init_step = self->init_step,
            .pending_msg = self->pending_msg,
            .initialized = self->initialized,
            .pdn_acked = self->pdn_acked,
            .cp_registered = self->cp_registered,
            .registration_seen = self->registration_seen,
            .reinit_pending = self->reinit_pending,
            .radio_off = self->radio_off,
            .bearer_dropped = self->bearer_dropped,
            .fault = self->fault,
            .offline_phase = self->offline_phase,
        };
        felix_ims_offline_cancel(&lc);
        self->offline_phase = lc.offline_phase;
        self->reinit_pending = lc.reinit_pending;
        self->init_step = lc.init_step;
        self->initialized = lc.initialized;
        self->pdn_acked = lc.pdn_acked;
        self->cp_registered = lc.cp_registered;
        self->registration_seen = lc.registration_seen;
        self->radio_off = lc.radio_off;
        self->bearer_dropped = lc.bearer_dropped;
        self->last_pdn_len = 0;
        self->reg_feedback_sent = FALSE;
        self->reg_feedback_val = FALSE;
        self->reg_deadline = 0;
        self->reg_retry_count = 0;
    }
    felix_set_registration_state(self, FALSE, FALSE, 0);
}

gboolean
binder_felix_ims_should_block_cs_dial(
    BinderExtCall* call,
    const char* number)
{
    FelixExt* self;
    FelixImsLifecycle lc;

    if (!call || !G_TYPE_CHECK_INSTANCE_TYPE(call, FELIX_TYPE_EXT)) {
        return FALSE;
    }
    self = FELIX_EXT(call);
    if (!self->connected || self->shutting_down) {
        return FALSE;
    }
    lc = (FelixImsLifecycle) {
        .init_step = self->init_step,
        .pending_msg = self->pending_msg,
        .initialized = self->initialized,
        .pdn_acked = self->pdn_acked,
        .cp_registered = self->cp_registered,
        .reg_feedback_sent = self->reg_feedback_sent,
        .registration_seen = self->registration_seen,
        .reinit_pending = self->reinit_pending,
        .radio_off = self->radio_off,
        .bearer_dropped = self->bearer_dropped,
        .fault = self->fault,
        .offline_phase = self->offline_phase,
    };
    return felix_ims_should_block_cs_dial(&lc,
        self->context_pending || self->waiting_pdn,
        self->reg_deadline != 0, number);
}
