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
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 */

#include "binder_log.h"
#include "binder_modem.h"
#include "binder_sim.h"
#include "binder_sim_card.h"
#include "binder_util.h"

#include <ofono/log.h>
#include <ofono/misc.h>
#include <ofono/sim.h>
#include <ofono/watch.h>

#include <radio_client.h>
#include <radio_config.h>
#include <radio_request.h>
#include <radio_request_group.h>
#include <radio_network_types.h>
#include <radio_sim_types.h>

#include <gbinder_reader.h>
#include <gbinder_writer.h>

#include <gutil_macros.h>
#include <gutil_misc.h>

#define SIM_STATE_CHANGE_TIMEOUT_SECS (5)
#define FAC_LOCK_QUERY_TIMEOUT_SECS   (10)
#define FAC_LOCK_QUERY_RETRIES        (1)
#define SIM_IO_TIMEOUT_SECS           (20)

#define EF_STATUS_INVALIDATED 0
#define EF_STATUS_VALID 1

/* Commands defined for TS 27.007 +CRSM */
#define CMD_READ_BINARY   176 /* 0xB0   */
#define CMD_READ_RECORD   178 /* 0xB2   */
#define CMD_GET_RESPONSE  192 /* 0xC0   */
#define CMD_UPDATE_BINARY 214 /* 0xD6   */
#define CMD_UPDATE_RECORD 220 /* 0xDC   */
#define CMD_STATUS        242 /* 0xF2   */
#define CMD_RETRIEVE_DATA 203 /* 0xCB   */
#define CMD_SET_DATA      219 /* 0xDB   */

/* FID/path of SIM/USIM root directory */
static const char ROOTMF[] = "3F00";

/* P2 coding (modes) for READ RECORD and UPDATE RECORD (see TS 102.221) */
#define MODE_SELECTED (0x00) /* Currently selected EF */
#define MODE_CURRENT  (0x04) /* P1='00' denotes the current record */
#define MODE_ABSOLUTE (0x04) /* The record number is given in P1 */
#define MODE_NEXT     (0x02) /* Next record */
#define MODE_PREVIOUS (0x03) /* Previous record */

enum binder_sim_card_event {
    SIM_CARD_STATUS_EVENT,
    SIM_CARD_APP_EVENT,
    SIM_CARD_EVENT_COUNT
};

enum binder_sim_io_event {
    IO_EVENT_SIM_REFRESH,
    IO_EVENT_COUNT
};

typedef struct binder_sim_api BinderSimApi;
typedef struct binder_sim {
    struct ofono_sim* sim;
    struct ofono_watch* watch;
    enum ofono_sim_password_type ofono_passwd_state;
    const BinderSimApi* api;
    BinderSimCard* card;
    RadioRequestGroup* g;
    RadioRequestGroup* network_g;
    RadioConfig* radio_config;
    RadioRequest* slots_status_req;
    RadioRequest* slot_mapping_req;
    struct binder_sim_slot_set* slot_set;
    guint32* slot_map;   /* logical slot -> physical slot */
    guint slot_map_len;
    RadioRequest* query_pin_retries_req;
    GList* pin_cbd_list;
    int retries[OFONO_SIM_PASSWORD_INVALID];
    gboolean empty_pin_query_allowed;
    gboolean inserted;
    guint idle_id; /* Used by register and SIM reset callbacks */
    guint list_apps_id;
    gulong card_event_id[SIM_CARD_EVENT_COUNT];
    gulong io_event_id[IO_EVENT_COUNT];
    gulong sim_state_watch_id;
    char *log_prefix;

    /* query_passwd_state context */
    ofono_sim_passwd_cb_t query_passwd_state_cb;
    void* query_passwd_state_cb_data;
    guint query_passwd_state_timeout_id;
    gulong query_passwd_state_sim_status_refresh_id;
} BinderSim;

typedef struct binder_sim_io_response {
    guint sw1, sw2;
    guint8* data;
    guint data_len;
} BinderSimIoResponse;

typedef struct binder_sim_cbd_io {
    BinderSim* self;
    BinderSimCard* card;
    union _ofono_sim_cb {
        ofono_sim_file_info_cb_t file_info;
        ofono_sim_read_cb_t read;
        ofono_sim_write_cb_t write;
        ofono_sim_imsi_cb_t imsi;
        ofono_query_facility_lock_cb_t query_facility_lock;
        ofono_sim_open_channel_cb_t open_channel;
        ofono_sim_close_channel_cb_t close_channel;
        BinderCallback ptr;
    } cb;
    gpointer data;
    gpointer req_id; /* Actually RadioRequest pointer (but not a ref) */
} BinderSimCbdIo;

typedef struct binder_sim_session_cbd {
    BinderSim* self;
    BinderSimCard* card;
    ofono_sim_logical_access_cb_t cb;
    gpointer data;
    int ref_count;
    int channel;
    int cla;
    GByteArray* resp; /* What the card has sent back so far */
    gpointer req_id; /* Actually RadioRequest pointer (but not a ref) */
} BinderSimSessionCbData;

typedef struct binder_sim_pin_cbd {
    BinderSim* self;
    ofono_sim_lock_unlock_cb_t cb;
    gpointer data;
    BinderSimCard* card;
    enum ofono_sim_password_type passwd_type;
    RADIO_ERROR status;
    guint state_event_count;
    guint timeout_id;
    gulong card_status_id;
} BinderSimPinCbData;

typedef struct binder_sim_retry_query_cbd {
    BinderSim* self;
    ofono_sim_pin_retries_cb_t cb;
    void* data;
    guint query_index;
} BinderSimRetryQueryCbData;

typedef struct binder_sim_retry_query {
    const char* name;
    enum ofono_sim_password_type passwd_type;
    goffset code_offset; /* Offset in BinderSimApi */
    RadioRequest* (*new_req)(BinderSim* self, RADIO_REQ code,
        RadioRequestCompleteFunc complete, GDestroyNotify destroy,
        void* user_data);
} BinderSimRetryQuery;

/* TS 102.221 */
#define APP_TEMPLATE_TAG 0x61
#define APP_ID_TAG 0x4F

typedef struct binder_sim_list_apps {
    BinderSim* self;
    ofono_sim_list_apps_cb_t cb;
    void* data;
} BinderSimListApps;

struct binder_sim_api {
    const char* name;
    BinderWriteStringArg write_string_arg;
    BinderTakeStringArg take_string_arg;
    BinderReadStringArg read_string_arg;
    RADIO_REQ get_imsi_for_app_req;
    RADIO_REQ supply_icc_pin_for_app_req;
    RADIO_REQ supply_icc_pin2_for_app_req;
    RADIO_REQ supply_icc_puk_for_app_req;
    RADIO_REQ supply_icc_puk2_for_app_req;
    RADIO_REQ change_icc_pin_for_app_req;
    RADIO_REQ change_icc_pin2_for_app_req;
    RADIO_REQ icc_open_logical_channel_req;
    RADIO_REQ icc_close_logical_channel_req;
    RADIO_REQ get_facility_lock_for_app_req;
    RADIO_REQ set_facility_lock_for_app_req;
    RADIO_REQ icc_io_for_app_req;
    void (*write_icc_io_for_app_args)(
        GBinderWriter* args,
        BinderSim* self,
        guint cmd,
        int fid,
        guint p1,
        guint p2,
        guint p3,
        const char* hex_data,
        const guchar* path,
        guint path_len);
    BinderSimIoResponse* (*read_icc_io_result)(
        GBinderReader* reader);
    RADIO_REQ icc_transmit_apdu_logical_channel_req;
    void(*write_icc_transmit_apdu_logical_channel_args)(
        GBinderWriter* args,
        BinderSimSessionCbData* cbd,
        int ins,
        int p1,
        int p2,
        int p3,
        const char* hex_data);
    RadioRequest* (*create_supply_network_depersonalization_req)(
        BinderSimPinCbData* cbd,
        const char* passwd,
        RadioRequestCompleteFunc cb);
    RADIO_IND sim_refresh_ind;
};

#define BINDER_SIM_API_OFFSET(field) G_STRUCT_OFFSET(BinderSimApi,field)

static const BinderSimApi binder_sim_api_hidl;
static const BinderSimApi binder_sim_api_aidl;

static
void
binder_sim_query_retry_count_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data);

#define DBG_(self,fmt,args...) DBG("%s" fmt, (self)->log_prefix, ##args)

static inline BinderSim* binder_sim_get_data(struct ofono_sim* sim)
    { return ofono_sim_get_data(sim); }

static
BinderSimCbdIo*
binder_sim_cbd_io_new(
    BinderSim* self,
    BinderCallback cb,
    void* data)
{
    BinderSimCbdIo* cbd = g_slice_new0(BinderSimCbdIo);

    cbd->self = self;
    cbd->cb.ptr = cb;
    cbd->data = data;
    cbd->card = binder_sim_card_ref(self->card);
    return cbd;
}

static
void
binder_sim_cbd_io_free(
    gpointer data)
{
    BinderSimCbdIo* cbd = data;

    binder_sim_card_sim_io_finished(cbd->card, cbd->req_id);
    binder_sim_card_unref(cbd->card);
    gutil_slice_free(cbd);
}

static
gboolean
binder_sim_cbd_io_start(
    BinderSimCbdIo* cbd,
    RadioRequest* req)
{
    if (radio_request_submit(req)) {
        binder_sim_card_sim_io_started(cbd->card, cbd->req_id = req);
        return TRUE;
    }
    return FALSE;
}

static
BinderSimSessionCbData*
binder_sim_session_cbd_new(
    BinderSim* self,
    int channel,
    int cla,
    ofono_sim_logical_access_cb_t cb,
    void* data)
{
    BinderSimSessionCbData* cbd = g_slice_new0(BinderSimSessionCbData);

    cbd->self = self;
    cbd->cb = cb;
    cbd->data = data;
    cbd->card = binder_sim_card_ref(self->card);
    cbd->channel = channel;
    cbd->cla = cla;
    cbd->ref_count = 1;
    return cbd;
}

static
void
binder_sim_session_cbd_unref(
    gpointer data)
{
    BinderSimSessionCbData* cbd = data;

    if (--(cbd->ref_count) < 1) {
        binder_sim_card_sim_io_finished(cbd->card, cbd->req_id);
        binder_sim_card_unref(cbd->card);
        if (cbd->resp) {
            g_byte_array_free(cbd->resp, TRUE);
        }
        gutil_slice_free(cbd);
    }
}

static
gboolean
binder_sim_session_cbd_start(
    BinderSimSessionCbData* cbd,
    RadioRequest* req)
{
    const gpointer finished_req = cbd->req_id;
    gboolean ok;

    cbd->ref_count++;
    ok = radio_request_submit(req);
    if (ok) {
        binder_sim_card_sim_io_started(cbd->card, cbd->req_id = req);
    } else {
        cbd->req_id = 0;
    }
    binder_sim_card_sim_io_finished(cbd->card, finished_req);
    return ok;
}

static
void
binder_sim_pin_cbd_state_event_count_cb(
    BinderSimCard* sc,
    void* user_data)
{
    BinderSimPinCbData* cbd = user_data;

    /*
     * Cound the SIM status events received while request is pending
     * so that binder_sim_pin_change_state_cb can decide whether to wait
     * for the next event or not
     */
    cbd->state_event_count++;
}

static
BinderSimPinCbData*
binder_sim_pin_cbd_new(
    BinderSim* self,
    enum ofono_sim_password_type passwd_type,
    gboolean state_change_expected,
    ofono_sim_lock_unlock_cb_t cb,
    void* data)
{
    BinderSimPinCbData* cbd = g_slice_new0(BinderSimPinCbData);

    cbd->self = self;
    cbd->cb = cb;
    cbd->data = data;
    cbd->passwd_type = passwd_type;
    cbd->card = binder_sim_card_ref(self->card);
    if (state_change_expected) {
        cbd->card_status_id =
            binder_sim_card_add_status_received_handler(cbd->card,
                binder_sim_pin_cbd_state_event_count_cb, cbd);
    }
    return cbd;
}

static
void
binder_sim_pin_cbd_free(
    BinderSimPinCbData* cbd)
{
    gutil_source_remove(cbd->timeout_id);
    binder_sim_card_remove_handler(cbd->card, cbd->card_status_id);
    binder_sim_card_unref(cbd->card);
    gutil_slice_free(cbd);
}

static
void
binder_sim_pin_req_done(
    gpointer ptr)
{
    BinderSimPinCbData* cbd = ptr;

    /* Only free if callback isn't waiting for something else to happen */
    if (!cbd->timeout_id) {
        GASSERT(!cbd->card_status_id);
        binder_sim_pin_cbd_free(cbd);
    }
}

static
const char*
binder_sim_append_path(
    BinderSim* self,
    GBinderWriter* writer,
    int fileid,
    const guchar* path,
    guint path_len)
{
    const RADIO_APP_TYPE app_type = binder_sim_card_app_type(self->card);
    guchar db_path[OFONO_EF_PATH_BUFFER_SIZE] = { 0x00 };
    char* hex_path = NULL;
    int len;

    if (path_len > 0 && path_len < 7) {
        memcpy(db_path, path, path_len);
        len = path_len;
    } else if (app_type == RADIO_APP_TYPE_USIM) {
        len = ofono_get_ef_path_3g(fileid, db_path);
    } else if (app_type == RADIO_APP_TYPE_SIM) {
        len = ofono_get_ef_path_2g(fileid, db_path);
    } else {
        ofono_error("Unsupported app type %d", app_type);
        len = 0;
    }

    if (len > 0) {
        hex_path = binder_encode_hex(db_path, len);
        gbinder_writer_add_cleanup(writer, g_free, hex_path);
        DBG_(self, "%s", hex_path);
        return hex_path;
    } else {
        /*
         * Catch-all for EF_ICCID, EF_PL and other files absent
         * from ef_db table in src/simutil.c, hard-code ROOTMF.
         */
        DBG_(self, "%s (default)", ROOTMF);
        return ROOTMF;
    }
}

static
BinderSimIoResponse*
binder_sim_io_response_new(
    BinderSim* self,
    const GBinderReader* args)
{
    GBinderReader reader;

    gbinder_reader_copy(&reader, args);
    return self->api->read_icc_io_result(&reader);
}

static
void
binder_sim_io_response_free(
    BinderSimIoResponse* res)
{
    if (res) {
        g_free(res->data);
        g_slice_free(BinderSimIoResponse, res);
    }
}

static
gboolean
binder_sim_io_response_ok(
    const BinderSimIoResponse* res)
{
    if (res) {
        static const struct binder_sim_io_error {
            gint32 sw;
            const char* msg;
        } errmsg [] = {
            /* TS 102.221 */
            { 0x6a80, "Incorrect parameters in the data field" },
            { 0x6a81, "Function not supported" },
            { 0x6a82, "File not found" },
            { 0x6a83, "Record not found" },
            { 0x6a84, "Not enough memory space" },
            { 0x6a86, "Incorrect parameters P1 to P2" },
            { 0x6a87, "Lc inconsistent with P1 to P2" },
            { 0x6a88, "Referenced data not found" },
            /* TS 51.011 */
            { 0x9240, "Memory problem" },
            { 0x9400, "No EF selected" },
            { 0x9402, "Out of range (invalid address)" },
            { 0x9404, "File id/pattern not found" },
            { 0x9408, "File is inconsistent with the command" }
        };

        gint32 low, high, sw;

        switch (res->sw1) {
        case 0x90:
            /* '90 00' is the normal completion */
            if (res->sw2 != 0x00) {
                break;
            }
            /* fall through */
        case 0x91:
        case 0x9e:
        case 0x9f:
            return TRUE;
        case 0x92:
            if (res->sw2 != 0x40) {
                /* '92 40' is "memory problem" */
                return TRUE;
            }
            break;
        default:
            break;
        }

        /* Find the error message */
        low = 0;
        high = G_N_ELEMENTS(errmsg)-1;
        sw = (res->sw1 << 8) | res->sw2;

        while (low <= high) {
            const int mid = (low + high)/2;
            const int val = errmsg[mid].sw;

            if (val < sw) {
                low = mid + 1;
            } else if (val > sw) {
                high = mid - 1;
            } else {
                /* Message found */
                DBG("error: %s", errmsg[mid].msg);
                return FALSE;
            }
        }

        /* No message */
        DBG("error %02x %02x", res->sw1, res->sw2);
    }
    return FALSE;
}

static
void
binder_sim_file_info_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    BinderSim* self = cbd->self;
    ofono_sim_file_info_cb_t cb = cbd->cb.file_info;
    struct ofono_error err;

    DBG_(self, "");

    binder_error_init_failure(&err);
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "iccIOForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("SIM I/O error: %s", binder_radio_error_string(error));
    } else {
        BinderSimIoResponse* res = binder_sim_io_response_new(self, args);

        if (res) {
            if (binder_sim_io_response_ok(res)) {
                gboolean ok = FALSE;
                guchar faccess[3] = { 0x00, 0x00, 0x00 };
                guchar fstatus = EF_STATUS_VALID;
                unsigned int flen = 0, rlen = 0, str = 0;

                if (res->data_len) {
                    if (res->data[0] == 0x62) {
                        ok = ofono_parse_get_response_3g(res->data,
                            res->data_len, &flen, &rlen, &str, faccess,
                            NULL);
                    } else {
                        ok = ofono_parse_get_response_2g(res->data,
                            res->data_len, &flen, &rlen, &str, faccess,
                            &fstatus);
                    }
                }

                if (ok) {
                    /* Success */
                    cb(binder_error_ok(&err), flen, str, rlen, faccess,
                       fstatus, cbd->data);
                    binder_sim_io_response_free(res);
                    return;
                } else {
                    ofono_error("file info parse error");
                }
            } else {
                binder_error_init_sim_error(&err, res->sw1, res->sw2);
            }
            binder_sim_io_response_free(res);
        } else {
            ofono_error("Failed to parse iccIOForApp response");
        }
    }
    /* Error path */
    cb(&err, -1, -1, -1, NULL, EF_STATUS_INVALIDATED, cbd->data);
}

static
gboolean
binder_sim_request_io(
    BinderSim* self,
    guint cmd,
    int fid,
    guint p1,
    guint p2,
    guint p3,
    const char* hex_data,
    const guchar* path,
    guint path_len,
    RadioRequestCompleteFunc complete,
    BinderCallback cb,
    void* data)
{
    gboolean ok;
    GBinderWriter args;
    const BinderSimApi* api = self->api;
    BinderSimCbdIo* cbd = binder_sim_cbd_io_new(self, cb, data);
    RadioRequest* req = radio_request_new2(self->g,
        api->icc_io_for_app_req, &args, complete,
        binder_sim_cbd_io_free, cbd);

    DBG_(self, "cmd=0x%.2X,fid=0x%.4X,%d,%d,%d,%s,pin2=(null),aid=%s",
        cmd, fid, p1, p2, p3, hex_data, binder_sim_card_app_aid(self->card));
    api->write_icc_io_for_app_args(&args, self, cmd, fid, p1, p2, p3,
        hex_data, path, path_len);
    radio_request_set_blocking(req, TRUE);
    radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);
    ok = binder_sim_cbd_io_start(cbd, req);
    radio_request_unref(req);
    return ok;
}

static
void
binder_sim_ofono_read_file_info(
    struct ofono_sim* sim,
    int fileid,
    const unsigned char* path,
    unsigned int len,
    ofono_sim_file_info_cb_t cb,
    void* data)
{
    if (!binder_sim_request_io(binder_sim_get_data(sim), CMD_GET_RESPONSE,
        fileid, 0, 0, 15, NULL, path, len, binder_sim_file_info_cb,
        BINDER_CB(cb), data)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), -1, -1, -1, NULL,
            EF_STATUS_INVALIDATED, data);
    }
}

static
void
binder_sim_read_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    BinderSim* self = cbd->self;
    ofono_sim_read_cb_t cb = cbd->cb.read;
    struct ofono_error err;

    binder_error_init_failure(&err);
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "iccIOForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("SIM read error: %s", binder_radio_error_string(error));
    } else {
        BinderSimIoResponse* res = binder_sim_io_response_new(self, args);

        if (res) {
            if (binder_sim_io_response_ok(res)) {
                /* Success */
                cb(binder_error_ok(&err), res->data, res->data_len, cbd->data);
            } else {
                cb(binder_error_sim(&err, res->sw1, res->sw2), NULL, 0,
                    cbd->data);
            }
            binder_sim_io_response_free(res);
            return;
        } else {
            ofono_error("Failed to parse iccIOForApp response");
        }
    }
    /* Error */
    cb(&err, NULL, 0, cbd->data);
}

static
void
binder_sim_read(
    struct ofono_sim* sim,
    guint cmd,
    int fileid,
    guint p1,
    guint p2,
    guint p3,
    const guchar* path,
    guint path_len,
    ofono_sim_read_cb_t cb,
    void* data)
{
    if (!binder_sim_request_io(binder_sim_get_data(sim), cmd, fileid, p1, p2,
        p3, NULL, path, path_len, binder_sim_read_cb, BINDER_CB(cb), data)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), NULL, 0, data);
    }
}

static
void
binder_sim_ofono_read_file_transparent(
    struct ofono_sim* sim,
    int fileid,
    int start,
    int length,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_read_cb_t cb,
    void* data)
{
    binder_sim_read(sim, CMD_READ_BINARY, fileid, (start >> 8), (start & 0xff),
        length, path, path_len, cb, data);
}

static
void
binder_sim_ofono_read_file_linear(
    struct ofono_sim* sim,
    int fileid,
    int record,
    int length,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_read_cb_t cb,
    void *data)
{
    binder_sim_read(sim, CMD_READ_RECORD, fileid, record, MODE_ABSOLUTE,
        length, path, path_len, cb, data);
}

static
void
binder_sim_ofono_read_file_cyclic(
    struct ofono_sim* sim,
    int fileid,
    int record,
    int length,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_read_cb_t cb,
    void* data)
{
    binder_sim_read(sim, CMD_READ_RECORD, fileid, record, MODE_ABSOLUTE,
        length, path, path_len, cb, data);
}

static
void
binder_sim_write_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    BinderSim* self = cbd->self;
    ofono_sim_write_cb_t cb = cbd->cb.write;
    struct ofono_error err;

    binder_error_init_failure(&err);
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "iccIOForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("SIM write error: %s", binder_radio_error_string(error));
    } else {
        BinderSimIoResponse* res = binder_sim_io_response_new(self, args);

        if (res) {
            if (binder_sim_io_response_ok(res)) {
                /* Success */
                cb(binder_error_ok(&err), cbd->data);
            } else {
                cb(binder_error_sim(&err, res->sw1, res->sw2), cbd->data);
            }
            binder_sim_io_response_free(res);
            return;
        } else {
            ofono_error("Failed to parse iccIOForApp response");
        }
    }
    /* Error */
    cb(&err, cbd->data);
}

static
void
binder_sim_write(
    struct ofono_sim* sim,
    guint cmd,
    int fileid,
    guint p1,
    guint p2,
    guint length,
    const void* value,
    const guchar* path,
    guint path_len,
    ofono_sim_write_cb_t cb,
    void* data)
{
    char* hex_data = binder_encode_hex(value, length);

    if (!binder_sim_request_io(binder_sim_get_data(sim), cmd, fileid, p1, p2,
        length, hex_data, path, path_len, binder_sim_write_cb,
        BINDER_CB(cb), data)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), data);
    }
    g_free(hex_data);
}

static
void
binder_sim_write_file_transparent(
    struct ofono_sim* sim,
    int fileid,
    int start,
    int length,
    const unsigned char* value,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_write_cb_t cb,
    void* data)
{
    binder_sim_write(sim, CMD_UPDATE_BINARY, fileid, (start >> 8),
        (start & 0xff), length, value, path, path_len, cb, data);
}

static
void
binder_sim_write_file_linear(
    struct ofono_sim* sim,
    int fileid,
    int record,
    int length,
    const unsigned char* value,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_write_cb_t cb,
    void* data)
{
    binder_sim_write(sim, CMD_UPDATE_RECORD, fileid, record, MODE_ABSOLUTE,
        length, value, path, path_len, cb, data);
}

static
void
binder_sim_write_file_cyclic(
    struct ofono_sim* sim,
    int fileid,
    int length,
    const unsigned char* value,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_write_cb_t cb,
    void* data)
{
    binder_sim_write(sim, CMD_UPDATE_RECORD, fileid, 0, MODE_PREVIOUS,
        length, value, path, path_len, cb, data);
}

static
void
binder_sim_get_imsi_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    ofono_sim_imsi_cb_t cb = cbd->cb.imsi;
    BinderSim* self = cbd->self;
    struct ofono_error err;

    binder_error_init_failure(&err);
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "getIMSIForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_warn("Failed to query IMSI, error %s",
            binder_radio_error_string(error));
    } else {
        const char* imsi;
        char* arg = NULL;
        GBinderReader reader;

        /*
         * IRadioResponse.hal:
         * oneway getIMSIForAppResponse(RadioResponseInfo info,
         *     string imsi);
         *
         * IRadioSimResponse.aidl:
         * void getImsiForAppResponse(in RadioResponseInfo info,
         *     in String imsi);
         */
        gbinder_reader_copy(&reader, args);
        imsi = self->api->read_string_arg(&reader, &arg);
        DBG_(self, "%s", imsi);
        if (imsi) {
            /* Success */
            GASSERT(strlen(imsi) == 15);
            cb(binder_error_ok(&err), imsi, cbd->data);
            g_free(arg);
            return;
        }
    }
    /* Error */
    cb(binder_error_failure(&err), NULL, cbd->data);
}

static
void
binder_sim_read_imsi(
    struct ofono_sim* sim,
    ofono_sim_imsi_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    BinderSimCbdIo* cbd = binder_sim_cbd_io_new(self, BINDER_CB(cb), data);
    GBinderWriter args;
    const BinderSimApi* api = self->api;
    const char* aid = binder_sim_card_app_aid(self->card);
    RadioRequest* req = radio_request_new2(self->g, api->get_imsi_for_app_req,
        &args, binder_sim_get_imsi_cb, binder_sim_cbd_io_free, cbd);

    /*
     * IRadio.hal:
     * oneway getImsiForApp(int32_t serial, string aid);
     *
     * IRadioSim.aidl:
     * void getImsiForApp(in int serial, in String aid);
     */
    DBG_(self, "%s", aid);
    api->write_string_arg(&args, aid);

    /*
     * If we fail the .read_imsi call, ofono gets into "Unable to
     * read IMSI, emergency calls only" state. Retry the request
     * on failure.
     */
    radio_request_set_retry(req, BINDER_RETRY_MS, -1);
    radio_request_set_blocking(req, TRUE);
    if (!binder_sim_cbd_io_start(cbd, req)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), NULL, cbd->data);
    }
    radio_request_unref(req);
}

static
enum ofono_sim_password_type
binder_sim_passwd_state(
    BinderSim* self)
{
    const BinderSimCardApp *app = self->card->app;

    if (app) {
        switch (app->app_state) {
        case RADIO_APP_STATE_PIN:
            return OFONO_SIM_PASSWORD_SIM_PIN;
        case RADIO_APP_STATE_PUK:
            return OFONO_SIM_PASSWORD_SIM_PUK;
        case RADIO_APP_STATE_READY:
            return OFONO_SIM_PASSWORD_NONE;
        case RADIO_APP_STATE_SUBSCRIPTION_PERSO:
            switch (app->perso_substate) {
            case RADIO_PERSO_SUBSTATE_READY:
                return OFONO_SIM_PASSWORD_NONE;
            case RADIO_PERSO_SUBSTATE_SIM_NETWORK:
                return OFONO_SIM_PASSWORD_PHNET_PIN;
            case RADIO_PERSO_SUBSTATE_SIM_NETWORK_SUBSET:
                return OFONO_SIM_PASSWORD_PHNETSUB_PIN;
            case RADIO_PERSO_SUBSTATE_SIM_CORPORATE:
                return OFONO_SIM_PASSWORD_PHCORP_PIN;
            case RADIO_PERSO_SUBSTATE_SIM_SERVICE_PROVIDER:
                return OFONO_SIM_PASSWORD_PHSP_PIN;
            case RADIO_PERSO_SUBSTATE_SIM_SIM:
                return OFONO_SIM_PASSWORD_PHSIM_PIN;
            case RADIO_PERSO_SUBSTATE_SIM_NETWORK_PUK:
                return OFONO_SIM_PASSWORD_PHNET_PUK;
            case RADIO_PERSO_SUBSTATE_SIM_NETWORK_SUBSET_PUK:
                return OFONO_SIM_PASSWORD_PHNETSUB_PUK;
            case RADIO_PERSO_SUBSTATE_SIM_CORPORATE_PUK:
                return OFONO_SIM_PASSWORD_PHCORP_PUK;
            case RADIO_PERSO_SUBSTATE_SIM_SERVICE_PROVIDER_PUK:
                return OFONO_SIM_PASSWORD_PHSP_PUK;
            case RADIO_PERSO_SUBSTATE_SIM_SIM_PUK:
                return OFONO_SIM_PASSWORD_PHFSIM_PUK;
            default:
                break;
            }
        default:
            break;
        }
    }
    return OFONO_SIM_PASSWORD_INVALID;
}

static
gboolean
binder_sim_app_in_transient_state(
    BinderSim* self)
{
    const BinderSimCardApp* app = self->card->app;

    if (app) {
        switch (app->app_state) {
        case RADIO_APP_STATE_DETECTED:
            return TRUE;
        case RADIO_APP_STATE_SUBSCRIPTION_PERSO:
            switch (app->perso_substate) {
            case RADIO_PERSO_SUBSTATE_UNKNOWN:
            case RADIO_PERSO_SUBSTATE_IN_PROGRESS:
                return TRUE;
            default:
                break;
            }
        default:
            break;
        }
    }
    return FALSE;
}

static
void
binder_sim_finish_passwd_state_query(
    BinderSim* self,
    enum ofono_sim_password_type state)
{
    gutil_source_clear(&self->query_passwd_state_timeout_id);
    binder_sim_card_clear_handler(self->card,
        &self->query_passwd_state_sim_status_refresh_id);

    if (self->query_passwd_state_cb) {
        ofono_sim_passwd_cb_t cb = self->query_passwd_state_cb;
        void* data = self->query_passwd_state_cb_data;
        struct ofono_error err;

        self->query_passwd_state_cb = NULL;
        self->query_passwd_state_cb_data = NULL;
        self->ofono_passwd_state = state;

        if (state == OFONO_SIM_PASSWORD_INVALID) {
            cb(binder_error_failure(&err), state, data);
        } else {
            cb(binder_error_ok(&err), state, data);
        }
    }
}

static
void
binder_sim_check_perm_lock(
    BinderSim* self)
{
    BinderSimCard* sim = self->card;

    /*
     * Zero number of retries in the PUK state indicates to the ofono
     * client that the card is permanently locked. This is different
     * from the case when the number of retries is negative (which
     * means that PUK is required but the number of remaining attempts
     * is not available).
     */
    if (sim->app &&
        sim->app->app_state == RADIO_APP_STATE_PUK &&
        sim->app->pin1_state == RADIO_PIN_STATE_ENABLED_PERM_BLOCKED) {

        /*
         * It makes no sense to return non-zero number of remaining
         * attempts in PERM_LOCKED state. So when we get here, the
         * number of retries has to be negative (unknown) or zero.
         * Otherwise, something must be broken.
         */
        GASSERT(self->retries[OFONO_SIM_PASSWORD_SIM_PUK] <= 0);
        if (self->retries[OFONO_SIM_PASSWORD_SIM_PUK] < 0) {
            self->retries[OFONO_SIM_PASSWORD_SIM_PUK] = 0;
            DBG_(self, "SIM card is locked");
        }
    }
}

static
void
binder_sim_invalidate_passwd_state(
    BinderSim* self)
{
    guint i;

    self->ofono_passwd_state = OFONO_SIM_PASSWORD_INVALID;
    for (i = 0; i < OFONO_SIM_PASSWORD_INVALID; i++) {
        self->retries[i] = -1;
    }

    binder_sim_check_perm_lock(self);
    binder_sim_finish_passwd_state_query(self, OFONO_SIM_PASSWORD_INVALID);
}

static
void
binder_sim_app_changed_cb(
    BinderSimCard* sim,
    void *user_data)
{
    binder_sim_check_perm_lock((BinderSim*)user_data);
}

static
void
binder_sim_status_changed_cb(
    BinderSimCard* sim,
    void* user_data)
{
    BinderSim* self = user_data;

    GASSERT(self->card == sim);
    if (sim->status && sim->status->card_state == RADIO_CARD_STATE_PRESENT) {
        enum ofono_sim_password_type ps;

        if (sim->app) {
            binder_sim_check_perm_lock(self);
        } else {
            binder_sim_invalidate_passwd_state(self);
        }

        if (!self->inserted) {
            self->inserted = TRUE;
            ofono_info("SIM card OK");
            ofono_sim_inserted_notify(self->sim, TRUE);
        }

        ps = binder_sim_passwd_state(self);
        if (ps != OFONO_SIM_PASSWORD_INVALID) {
            binder_sim_finish_passwd_state_query(self, ps);
        }
    } else {
        binder_sim_invalidate_passwd_state(self);
        if (self->inserted) {
            self->inserted = FALSE;
            ofono_info("No SIM card");
            ofono_sim_inserted_notify(self->sim, FALSE);
        }
    }
}

static
void
binder_sim_state_changed_cb(
    struct ofono_watch* watch,
    void* data)
{
    BinderSim* self = data;
    const enum ofono_sim_state state = ofono_sim_get_state(watch->sim);

    DBG_(self, "%d %d", state, self->inserted);
    if (state == OFONO_SIM_STATE_RESETTING && self->inserted) {
        /* That will simulate SIM card removal: */
        binder_sim_card_reset(self->card);
    }
}

static
RadioRequest*
binder_sim_enter_sim_pin_req(
    BinderSim* self,
    RADIO_REQ code,
    const char* pin,
    RadioRequestCompleteFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    const BinderSimApi* api = self->api;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g, code, &writer,
        complete, destroy, user_data);

    /*
     * IRadio.hal:
     * oneway supplyIccPinForApp(int32_t serial, string pin, string aid);
     * oneway supplyIccPin2ForApp(int32_t serial, string pin2, string aid);
     *
     * IRadioSim.aidl:
     * void supplyIccPinForApp(in int serial, in String pin, in String aid);
     * void supplyIccPin2ForApp(in int serial, in String pin2, in String aid);
     */
    api->write_string_arg(&writer, pin);
    api->write_string_arg(&writer, binder_sim_card_app_aid(self->card));

    radio_request_set_blocking(req, TRUE);
    return req;
}

static
RadioRequest*
binder_sim_enter_sim_puk_req(
    BinderSim* self,
    RADIO_REQ code,
    const char* puk,
    const char* pin,
    RadioRequestCompleteFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    const BinderSimApi* api = self->api;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g, code, &writer,
        complete, destroy, user_data);

    /*
     * IRadio.hal:
     * oneway supplyIccPuk2ForApp(int32_t serial,
     *     string puk2, string pin2, string aid);
     * oneway supplyIccPukForApp(int32_t serial,
     *     string puk, string pin, string aid);
     *
     * IRadioSim.aidl:
     * void supplyIccPukForApp(in int serial,
     *     in String puk, in String pin, in String aid);
     * void supplyIccPuk2ForApp(in int serial,
     *     in String puk2, in String pin2, in String aid);
     */
    api->write_string_arg(&writer, puk);
    api->write_string_arg(&writer, pin);
    api->write_string_arg(&writer, binder_sim_card_app_aid(self->card));

    radio_request_set_blocking(req, TRUE);
    return req;
}

/*
 * Some IRadio implementations allow to query the retry count
 * by sending the empty pin in any state.
 */

static
RadioRequest*
binder_sim_empty_sim_pin_req(
    BinderSim* self,
    RADIO_REQ code,
    RadioRequestCompleteFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    return binder_sim_enter_sim_pin_req(self, code, "",
        complete, destroy, user_data);
}

static
RadioRequest*
binder_sim_empty_sim_puk_req(
    BinderSim* self,
    RADIO_REQ code,
    RadioRequestCompleteFunc complete,
    GDestroyNotify destroy,
    void* user_data)
{
    return binder_sim_enter_sim_puk_req(self, code, "", "",
        complete, destroy, user_data);
}

static const BinderSimRetryQuery binder_sim_retry_query_types[] = {
    {
        "pin",
        OFONO_SIM_PASSWORD_SIM_PIN,
        BINDER_SIM_API_OFFSET(supply_icc_pin_for_app_req),
        binder_sim_empty_sim_pin_req
    },{
        "pin2",
        OFONO_SIM_PASSWORD_SIM_PIN2,
        BINDER_SIM_API_OFFSET(supply_icc_pin2_for_app_req),
        binder_sim_empty_sim_pin_req
    },{
        "puk",
        OFONO_SIM_PASSWORD_SIM_PUK,
        BINDER_SIM_API_OFFSET(supply_icc_puk_for_app_req),
        binder_sim_empty_sim_puk_req
    },{
        "puk2",
        OFONO_SIM_PASSWORD_SIM_PUK2,
        BINDER_SIM_API_OFFSET(supply_icc_puk2_for_app_req),
        binder_sim_empty_sim_puk_req
    }
};

static
BinderSimRetryQueryCbData*
binder_sim_retry_query_cbd_new(
    BinderSim* self,
    guint query_index,
    ofono_sim_pin_retries_cb_t cb,
    void* data)
{
    BinderSimRetryQueryCbData* cbd = g_slice_new(BinderSimRetryQueryCbData);

    cbd->self = self;
    cbd->cb = cb;
    cbd->data = data;
    cbd->query_index = query_index;
    return cbd;
}

static
void
binder_sim_retry_query_cbd_free(
    gpointer cbd)
{
    g_slice_free(BinderSimRetryQueryCbData, cbd);
}

static
RadioRequest*
binder_sim_query_retry_count(
    BinderSim* self,
    guint start_index,
    ofono_sim_pin_retries_cb_t cb,
    void* data)
{
    if (self->empty_pin_query_allowed) {
        guint i = start_index;

        /* Find the first unknown retry count that we can query. */
        while (i < G_N_ELEMENTS(binder_sim_retry_query_types)) {
            const BinderSimRetryQuery* query =
                binder_sim_retry_query_types + i;

            if (self->retries[query->passwd_type] < 0) {
                RadioRequest* req = query->new_req(self, *(RADIO_REQ*)
                    (((const guint8*)self->api) + query->code_offset),
                    binder_sim_query_retry_count_cb,
                    binder_sim_retry_query_cbd_free,
                    binder_sim_retry_query_cbd_new(self, i, cb, data));

                DBG_(self, "querying %s retry count...", query->name);
                if (radio_request_submit(req)) {
                    return req;
                } else {
                    radio_request_unref(req);
                }
                break;
            }
            i++;
        }
    }
    return NULL;
}

static
void
binder_sim_query_retry_count_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimRetryQueryCbData* cbd = user_data;
    BinderSim* self = cbd->self;
    const BinderSimRetryQuery* query =
        binder_sim_retry_query_types + cbd->query_index;
    struct ofono_error err;

    GASSERT(self->query_pin_retries_req);
    radio_request_unref(self->query_pin_retries_req);
    self->query_pin_retries_req = NULL;

    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "%s retry query tx error", query->name);
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("%s retry query error %s", query->name,
            binder_radio_error_string(error));
    } else {
        gint32 retry_count;

        if (binder_read_int32(args, &retry_count)) {
            DBG_(self, "%s retry count=%d", query->name, retry_count);
            self->retries[query->passwd_type] = retry_count;

            /* Submit the next request */
            if ((self->query_pin_retries_req =
                 binder_sim_query_retry_count(self, cbd->query_index + 1,
                 cbd->cb, cbd->data)) != NULL) {
                /* The next request is pending */
                return;
            }
        }
    }

    /*
     * Disallow empty query on any error, just in case - to avoid
     * exhausting remaining retries with unsupported queries.
     */
    self->empty_pin_query_allowed = FALSE;
    cbd->cb(binder_error_ok(&err), self->retries, cbd->data);
}

static
void
binder_sim_query_pin_retries(
    struct ofono_sim* sim,
    ofono_sim_pin_retries_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);

    DBG_(self, "");
    radio_request_drop(self->query_pin_retries_req);
    if (!(self->query_pin_retries_req =
          binder_sim_query_retry_count(self, 0, cb, data))) {
        struct ofono_error err;

        /* Nothing to wait for */
        cb(binder_error_ok(&err), self->retries, data);
    }
}

static
void
binder_sim_query_passwd_state_complete_cb(
    BinderSimCard* sim,
    void* user_data)
{
    BinderSim* self = user_data;

    GASSERT(self->query_passwd_state_sim_status_refresh_id);
    binder_sim_finish_passwd_state_query(self, binder_sim_passwd_state(self));
}

static
gboolean
binder_sim_query_passwd_state_timeout_cb(
    gpointer user_data)
{
    BinderSim* self = user_data;

    GASSERT(self->query_passwd_state_cb);
    self->query_passwd_state_timeout_id = 0;
    binder_sim_finish_passwd_state_query(self, OFONO_SIM_PASSWORD_INVALID);

    return G_SOURCE_REMOVE;
}

static
void
binder_sim_query_passwd_state(
    struct ofono_sim* sim,
    ofono_sim_passwd_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);

    gutil_source_clear(&self->query_passwd_state_timeout_id);
    binder_sim_card_clear_handler(self->card,
        &self->query_passwd_state_sim_status_refresh_id);

    /* Always request fresh status, just in case. */
    binder_sim_card_request_status(self->card);
    self->query_passwd_state_cb = cb;
    self->query_passwd_state_cb_data = data;

    if (binder_sim_passwd_state(self) != OFONO_SIM_PASSWORD_INVALID) {
        /* Just wait for GET_SIM_STATUS completion */
        DBG_(self, "waiting for SIM status query to complete");
        self->query_passwd_state_sim_status_refresh_id =
            binder_sim_card_add_status_received_handler(self->card,
                binder_sim_query_passwd_state_complete_cb, self);
    } else {
        /* Wait for the state to change */
        DBG_(self, "waiting for the SIM state to change");
    }

    /*
     * We still need to complete the request somehow, even if
     * GET_STATUS never completes or SIM status never changes.
     */
    self->query_passwd_state_timeout_id =
        g_timeout_add_seconds(SIM_STATE_CHANGE_TIMEOUT_SECS,
            binder_sim_query_passwd_state_timeout_cb, self);
}

static
gboolean
binder_sim_pin_change_state_timeout_cb(
    gpointer user_data)
{
    BinderSimPinCbData* cbd = user_data;
    BinderSim* self = cbd->self;
    struct ofono_error err;

    DBG_(self, "oops...");
    cbd->timeout_id = 0;
    self->pin_cbd_list = g_list_remove(self->pin_cbd_list, cbd);
    cbd->cb(binder_error_failure(&err), cbd->data);
    binder_sim_pin_cbd_free(cbd);

    return G_SOURCE_REMOVE;
}

static
void
binder_sim_pin_change_state_status_cb(
    BinderSimCard* sim,
    void* user_data)
{
    BinderSimPinCbData* cbd = user_data;
    BinderSim* self = cbd->self;

    if (!binder_sim_app_in_transient_state(self)) {
        enum ofono_sim_password_type ps = binder_sim_passwd_state(self);
        struct ofono_error err;

        if (ps == OFONO_SIM_PASSWORD_INVALID ||
            cbd->status != RADIO_ERROR_NONE) {
            DBG_(self, "failure");
            cbd->cb(binder_error_failure(&err), cbd->data);
        } else {
            DBG_(self, "success, passwd_state=%d", ps);
            cbd->cb(binder_error_ok(&err), cbd->data);
        }

        ofono_sim_initialized_notify(self->sim);
        self->pin_cbd_list = g_list_remove(self->pin_cbd_list, cbd);
        binder_sim_pin_cbd_free(cbd);
    } else {
        DBG_(self, "will keep waiting");
    }
}

static
void
binder_sim_pin_change_state_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimPinCbData* cbd = user_data;
    BinderSim* self = cbd->self;
    enum ofono_sim_password_type type = cbd->passwd_type;
    gint32 retry_count = 0;

    if (status == RADIO_TX_STATUS_OK) {
        if (!binder_read_int32(args, &retry_count)) {
            ofono_error("Failed to parse PIN/PUK response %d", resp);
            error = RADIO_ERROR_GENERIC_FAILURE;
        }
    } else {
        error = RADIO_ERROR_GENERIC_FAILURE;
    }

    DBG_(self, "result=%d type=%d retry_count=%d", error, type, retry_count);
    if (error == RADIO_ERROR_NONE && retry_count == 0) {
        enum ofono_sim_password_type pin_type = ofono_sim_puk2pin(type);
        /*
         * If PIN/PUK request has succeeded, zero retry count
         * makes no sense, we have to assume that it's unknown.
         * If it can be queried, it will be queried later. If
         * it can't be queried it will remain unknown.
         */
        self->retries[type] = -1;
        if (pin_type != OFONO_SIM_PASSWORD_INVALID) {
            /* Successful PUK requests affect PIN retry count */
            self->retries[pin_type] = -1;
        }
    } else {
        self->retries[type] = retry_count;
    }

    binder_sim_check_perm_lock(self);
    cbd->status = error;

    /*
     * RADIO_ERROR_PASSWORD_INCORRECT is the final result,
     * no need to wait.
     */
    if (error != RADIO_ERROR_PASSWORD_INCORRECT && cbd->card_status_id &&
        (!cbd->state_event_count || binder_sim_app_in_transient_state(self))) {
        GASSERT(!g_list_find(self->pin_cbd_list, cbd));
        GASSERT(!cbd->timeout_id);

        /* Wait for the SIM to change state */
        DBG_(self, "waiting for SIM state change");
        self->pin_cbd_list = g_list_append(self->pin_cbd_list, cbd);
        cbd->timeout_id = g_timeout_add_seconds(SIM_STATE_CHANGE_TIMEOUT_SECS,
            binder_sim_pin_change_state_timeout_cb, cbd);

        /*
         * We no longer need to maintain state_event_count,
         * replace the SIM state event handler
         */
        binder_sim_card_remove_handler(cbd->card, cbd->card_status_id);
        cbd->card_status_id =
            binder_sim_card_add_status_received_handler(self->card,
                binder_sim_pin_change_state_status_cb, cbd);
    } else {
        struct ofono_error err;

        /* It's either already changed or not expected at all */
        if (error == RADIO_ERROR_NONE) {
            cbd->cb(binder_error_ok(&err), cbd->data);
        } else {
            cbd->cb(binder_error_failure(&err), cbd->data);
        }

        /* To avoid assert in binder_sim_pin_req_done: */
        binder_sim_card_clear_handler(cbd->card, &cbd->card_status_id);

        /* Tell the core that we are ready to accept more requests */
        ofono_sim_initialized_notify(self->sim);
    }
}

static
void
binder_sim_pin_send(
    struct ofono_sim* sim,
    const char* passwd,
    ofono_sim_lock_unlock_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    RadioRequest* req = binder_sim_enter_sim_pin_req(self,
        self->api->supply_icc_pin_for_app_req, passwd,
        binder_sim_pin_change_state_cb, binder_sim_pin_req_done,
        binder_sim_pin_cbd_new(self, OFONO_SIM_PASSWORD_SIM_PIN, TRUE,
        cb, data));

    if (radio_request_submit(req)) {
        DBG_(self, "aid=%s", binder_sim_card_app_aid(self->card));
    } else {
        struct ofono_error err;

        DBG_(self, "sorry");
        cb(binder_error_failure(&err), data);
    }
    radio_request_unref(req);
}

static
gboolean
binder_perso_change_state(
    struct ofono_sim* sim,
    enum ofono_sim_password_type passwd_type,
    int enable,
    const char* passwd,
    ofono_sim_lock_unlock_cb_t cb,
    void *data)
{
    BinderSim* self = binder_sim_get_data(sim);
    RadioRequest* req = NULL;

    switch (passwd_type) {
    case OFONO_SIM_PASSWORD_PHNET_PIN:
        if (!enable) {
            req = self->api->create_supply_network_depersonalization_req
                (binder_sim_pin_cbd_new(self, passwd_type, FALSE, cb, data),
                    passwd, binder_sim_pin_change_state_cb);
        } else {
            DBG_(self, "Not supported, enable=%d", enable);
        }
        break;
    default:
        DBG_(self, "Not supported, type=%d", passwd_type);
        break;
    }

    if (req) {
        gboolean ok = radio_request_submit(req);

        radio_request_unref(req);
        return ok;
    }

    return FALSE;
}

static
const char*
binder_sim_facility_code(
    enum ofono_sim_password_type type)
{
    switch (type) {
    case OFONO_SIM_PASSWORD_SIM_PIN:
        return "SC";
    case OFONO_SIM_PASSWORD_SIM_PIN2:
        return "P2";
    case OFONO_SIM_PASSWORD_PHSIM_PIN:
        return "PS";
    case OFONO_SIM_PASSWORD_PHFSIM_PIN:
        return "PF";
    case OFONO_SIM_PASSWORD_PHNET_PIN:
        return "PN";
    case OFONO_SIM_PASSWORD_PHNETSUB_PIN:
        return "PU";
    case OFONO_SIM_PASSWORD_PHSP_PIN:
        return "PP";
    case OFONO_SIM_PASSWORD_PHCORP_PIN:
        return "PC";
    default:
        return NULL;
    }
}

static
void
binder_sim_pin_change_state(
    struct ofono_sim* sim,
    enum ofono_sim_password_type pwtype,
    int enable,
    const char* passwd,
    ofono_sim_lock_unlock_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    const char* aid = binder_sim_card_app_aid(self->card);
    const char* fac = binder_sim_facility_code(pwtype);
    gboolean ok = FALSE;

    DBG_(self, "%d,%s,%d,0,aid=%s", pwtype, fac, enable, aid);

    if (pwtype == OFONO_SIM_PASSWORD_PHNET_PIN) {
        ok = binder_perso_change_state(sim, pwtype, enable, passwd, cb, data);
    } else if (fac) {
        const BinderSimApi* api = self->api;
        GBinderWriter writer;
        RadioRequest* req = radio_request_new2(self->g,
            api->set_facility_lock_for_app_req, &writer,
            binder_sim_pin_change_state_cb, binder_sim_pin_req_done,
            binder_sim_pin_cbd_new(self, pwtype, FALSE, cb, data));

        /*
         * IRadio.hal:
         * oneway setFacilityLockForApp(int32_t serial, string facility,
         *     bool lockState, string password, int32_t serviceClass,
         *     string appId);
         *
         * IRadioSim.aidl:
         * void setFacilityLockForApp(in int serial, in String facility,
         *     in boolean lockState, in String password, in int serviceClass,
         *     in String appId);
         */
        api->write_string_arg(&writer, fac);         /* facility */
        gbinder_writer_append_bool(&writer, enable); /* lockState */
        api->write_string_arg(&writer, passwd);      /* password */
        gbinder_writer_append_int32(&writer,         /* serviceClass */
                RADIO_SERVICE_CLASS_NONE);
        api->write_string_arg(&writer, aid);         /* appId */

        radio_request_set_blocking(req, TRUE);
        ok = radio_request_submit(req);
        radio_request_unref(req);
    }

    if (!ok) {
        struct ofono_error err;

        cb(binder_error_failure(&err), data);
    }
}

static
void
binder_sim_pin_send_puk(
    struct ofono_sim* sim,
    const char* puk,
    const char* pin,
    ofono_sim_lock_unlock_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    RadioRequest* req = binder_sim_enter_sim_puk_req(self,
        self->api->supply_icc_puk_for_app_req, puk, pin,
        binder_sim_pin_change_state_cb, binder_sim_pin_req_done,
        binder_sim_pin_cbd_new(self, OFONO_SIM_PASSWORD_SIM_PUK, TRUE,
        cb, data));

    if (radio_request_submit(req)) {
        DBG_(self, "aid=%s", binder_sim_card_app_aid(self->card));
    } else {
        struct ofono_error err;

        DBG_(self, "sorry");
        cb(binder_error_failure(&err), data);
    }
    radio_request_unref(req);
}

static
void
binder_sim_change_passwd(
    struct ofono_sim* sim,
    enum ofono_sim_password_type passwd_type,
    const char* old_passwd,
    const char* new_passwd,
    ofono_sim_lock_unlock_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    const BinderSimApi* api = self->api;
    RADIO_REQ code = RADIO_REQ_NONE;
    gboolean ok = FALSE;

    switch (passwd_type) {
    case OFONO_SIM_PASSWORD_SIM_PIN:
        code = api->change_icc_pin_for_app_req;
        break;
    case OFONO_SIM_PASSWORD_SIM_PIN2:
        code = api->change_icc_pin2_for_app_req;
        break;
    default:
        break;
    }

    if (code) {
        GBinderWriter writer;
        RadioRequest* req = radio_request_new2(self->g, code, &writer,
            binder_sim_pin_change_state_cb, binder_sim_pin_req_done,
            binder_sim_pin_cbd_new(self, passwd_type, FALSE, cb, data));
        const char* aid = binder_sim_card_app_aid(self->card);

        /*
         * IRadio.hal:
         * oneway changeIccPinForApp(int32_t serial,
         *     string oldPin, string newPin, string aid);
         * oneway changeIccPin2ForApp(int32_t serial,
         * string oldPin2, string newPin2, string aid);
         *
         * IRadioSim.aidl:
         * void changeIccPin2ForApp(in int serial,
         *     in String oldPin2, in String newPin2, in String aid);
         * void changeIccPinForApp(in int serial,
         * in String oldPin, in String newPin, in String aid);
         */
        DBG_(self, "aid=%s", aid);
        api->write_string_arg(&writer, old_passwd);
        api->write_string_arg(&writer, new_passwd);
        api->write_string_arg(&writer, aid);

        radio_request_set_blocking(req, TRUE);
        ok = radio_request_submit(req);
        radio_request_unref(req);
    }

    if (!ok) {
        struct ofono_error err;

        cb(binder_error_failure(&err), data);
    }
}

static
void
binder_sim_query_facility_lock_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    ofono_query_facility_lock_cb_t cb = cbd->cb.query_facility_lock;
    BinderSim* self = cbd->self;
    struct ofono_error err;

    /*
     * IRadioResponse.hal:
     * oneway getFacilityLockForAppResponse(RadioResponseInfo info,
     *     int32_t response);
     *
     * IRadioSimResponse.aidl:
     * void getFacilityLockForAppResponse(in RadioResponseInfo info,
     *     in int response);
     */
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "getFacilityLockForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("Facility lock query error: %s",
            binder_radio_error_string(error));
    } else {
        gint32 locked;

        if (binder_read_int32(args, &locked)) {
            DBG_(self, "%d", locked);
            cb(binder_error_ok(&err), locked != 0, cbd->data);
            return;
        } else {
            ofono_error("Broken getFacilityLockForApp response?");
        }
    }
    /* Error */
    cb(binder_error_failure(&err), FALSE, cbd->data);
}

static
gboolean
binder_sim_query_facility_lock_retry(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    void* user_data)
{
    return (status == RADIO_TX_STATUS_TIMEOUT);
}

static
void
binder_sim_query_facility_lock(
    struct ofono_sim* sim,
    enum ofono_sim_password_type type,
    ofono_query_facility_lock_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    const char* fac = binder_sim_facility_code(type);
    BinderSimCbdIo* cbd = binder_sim_cbd_io_new(self, BINDER_CB(cb), data);
    const BinderSimApi* api = self->api;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g,
        api->get_facility_lock_for_app_req, &writer,
        binder_sim_query_facility_lock_cb, binder_sim_cbd_io_free, cbd);

    /*
     * IRadio.hal
     * oneway getFacilityLockForApp(int32_t serial, string facility,
     *     string password, int32_t serviceClass, string appId);
     *
     * IRadioSim.aidl:
     * void getFacilityLockForApp(in int serial, in String facility,
     *     in String password, in int serviceClass, in String appId);
     */
    api->write_string_arg(&writer, fac); /* facility */
    api->write_string_arg(&writer, "");  /* password */
    gbinder_writer_append_int32(&writer, RADIO_SERVICE_CLASS_NONE);
    api->write_string_arg(&writer, binder_sim_card_app_aid(self->card));

    /* Make sure that this request gets completed sooner or later */
    radio_request_set_timeout(req, FAC_LOCK_QUERY_TIMEOUT_SECS * 1000);
    radio_request_set_retry(req, BINDER_RETRY_MS, FAC_LOCK_QUERY_RETRIES);
    radio_request_set_retry_func(req, binder_sim_query_facility_lock_retry);

    DBG_(self, "%s", fac);
    if (!binder_sim_cbd_io_start(cbd, req)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), FALSE, data);
    }
    radio_request_unref(req);
}

static
gboolean
binder_sim_list_apps_cb(
    gpointer data)
{
    BinderSimListApps* cbd = data;
    BinderSim* self = cbd->self;
    const BinderSimCardStatus* status = self->card->status;
    struct ofono_error err;

    GASSERT(self->list_apps_id);
    self->list_apps_id = 0;

    if (status) {
        int i, n = status->num_apps;
        GByteArray* tlv = g_byte_array_sized_new(n * 20);

        /* Reconstruct EFdir contents */
        for (i = 0; i < n; i++) {
            const char* hex = status->apps[i].aid;
            gsize hex_len = hex ? strlen(hex) : 0;
            guint8 aid[16];

            if (hex_len >= 2 && hex_len <= 2 * sizeof(aid) &&
                gutil_hex2bin(hex, hex_len, aid)) {
                const guint8 aid_size = (guint8)hex_len/2;
                guint8 buf[4];

                /*
                 * TS 102.221
                 * 13 Application independent files
                 * 13.1 EFdir
                 *
                 * Application template TLV object.
                 */
                buf[0] = APP_TEMPLATE_TAG;
                buf[1] = aid_size + 2;
                buf[2] = APP_ID_TAG;
                buf[3] = aid_size;
                g_byte_array_append(tlv, buf, sizeof(buf));
                g_byte_array_append(tlv, aid, aid_size);
            }
        }
        DBG_(self, "reporting %u apps %u bytes", n, tlv->len);
        cbd->cb(binder_error_ok(&err), tlv->data, tlv->len, cbd->data);
        g_byte_array_unref(tlv);
    } else {
        DBG_(self, "no SIM card, no apps");
        cbd->cb(binder_error_failure(&err), NULL, 0, cbd->data);
    }

    return G_SOURCE_REMOVE;
}

static
void
binder_sim_list_apps(
    struct ofono_sim* sim,
    ofono_sim_list_apps_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    BinderSimListApps* cbd = g_new(BinderSimListApps, 1);

    cbd->self = self;
    cbd->cb = cb;
    cbd->data = data;
    gutil_source_remove(self->list_apps_id);
    self->list_apps_id = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,
        binder_sim_list_apps_cb, cbd, g_free);
}

static
void
binder_sim_open_channel_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    BinderSim* self = cbd->self;
    ofono_sim_open_channel_cb_t cb = cbd->cb.open_channel;
    struct ofono_error err;

    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "iccOpenLogicalChannel tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("Open logical channel failure: %s",
            binder_radio_error_string(error));
    } else {
        gint32 channel;

        /*
         * IRadioResponse.hal:
         * oneway iccOpenLogicalChannelResponse(RadioResponseInfo info,
         *     int32_t channelId, vec<int8_t> selectResponse);
         *
         * IRadioSimResponse.aidl:
         * void iccOpenLogicalChannelResponse(in RadioResponseInfo info,
         *     in int channelId, in byte[] selectResponse);
         */

        /* Ignore selectResponse */
        if (binder_read_int32(args, &channel)) {
            /* Success */
            DBG_(self, "%u", channel);
            cb(binder_error_ok(&err), channel, cbd->data);
            return;
        } else {
            ofono_error("Broken iccOpenLogicalChannel response?");
        }
    }

    /* Error */
    cb(binder_error_failure(&err), 0, cbd->data);
}

static
void
binder_sim_open_channel(
    struct ofono_sim* sim,
    const unsigned char* aid,
    unsigned int len,
    ofono_sim_open_channel_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    BinderSimCbdIo* cbd = binder_sim_cbd_io_new(self, BINDER_CB(cb), data);
    const BinderSimApi* api = self->api;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g,
        api->icc_open_logical_channel_req, &writer,
        binder_sim_open_channel_cb, binder_sim_cbd_io_free, cbd);
    char* aid_hex = binder_encode_hex(aid, len);

    /*
     * IRadio.hal:
     * oneway iccOpenLogicalChannel(int32_t serial, string aid, int32_t p2);
     *
     * IRadioSim.aidl:
     * void iccOpenLogicalChannel(in int serial, in String aid, in int p2);
     */
    DBG_(self, "%s", aid_hex);
    api->take_string_arg(&writer, aid_hex); /* aid */
    gbinder_writer_append_int32(&writer, 0);  /* p2 */

    radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);
    if (!binder_sim_cbd_io_start(cbd, req)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), 0, data);
    }
    radio_request_unref(req);
}

static
void
binder_sim_close_channel_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimCbdIo* cbd = user_data;
    struct ofono_error err;

    binder_error_init_failure(&err);
    if (status != RADIO_TX_STATUS_OK) {
        DBG_(cbd->self, "iccIOForApp tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("Close logical channel failure: %s",
            binder_radio_error_string(error));
    } else {
        binder_error_init_ok(&err);
    }
    cbd->cb.close_channel(&err, cbd->data);
}

static
void
binder_sim_close_channel(
    struct ofono_sim* sim,
    int channel,
    ofono_sim_close_channel_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    BinderSimCbdIo* cbd = binder_sim_cbd_io_new(self, BINDER_CB(cb), data);
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g,
        self->api->icc_close_logical_channel_req, &writer,
        binder_sim_close_channel_cb, binder_sim_cbd_io_free, cbd);

    /*
     * IRadio.hal:
     * oneway iccCloseLogicalChannel(int32_t serial, int32_t channelId);
     *
     * IRadioSim.aidl:
     * void iccCloseLogicalChannel(in int serial, in int channelId);
     */
    DBG_(self, "%u", channel);
    gbinder_writer_append_int32(&writer, channel);  /* channelId */

    radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);
    if (!binder_sim_cbd_io_start(cbd, req)) {
        struct ofono_error err;

        cb(binder_error_failure(&err), data);
    }
    radio_request_unref(req);
}

/*
 * The most a chain of GET RESPONSEs may bring back. An eUICC's longest
 * answer (AuthenticateServer, with two certificates) is a few kilobytes;
 * this only stops a card that keeps answering 61 xx for ever.
 */
#define LOGICAL_ACCESS_MAX_RESPONSE (64 * 1024)

static
void
binder_sim_logical_access_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data);

static
void
binder_sim_logical_access_transmit(
    BinderSimSessionCbData* cbd,
    int ins,
    int p1,
    int p2,
    int p3,
    const char* hex_data)
{
    BinderSim* self = cbd->self;
    const BinderSimApi* api = self->api;
    GBinderWriter args;
    RadioRequest* req = radio_request_new2(self->g,
        api->icc_transmit_apdu_logical_channel_req, &args,
        binder_sim_logical_access_cb, binder_sim_session_cbd_unref, cbd);

    DBG_(self, "session=%u,cmd=%02X,%02X,%02X,%02X,%02X,%s", cbd->channel,
        cbd->cla, ins, p1, p2, p3, hex_data);
    api->write_icc_transmit_apdu_logical_channel_args(&args, cbd,
        ins, p1, p2, p3, hex_data);
    radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);
    binder_sim_session_cbd_start(cbd, req);
    radio_request_unref(req);
}

/*
 * One answer from the card, to the command or to a GET RESPONSE.
 *
 * TS 102 221
 * 7.3.1.1.5.2 Case 4 commands
 *
 * If the UICC receives a case 4 command, after processing
 * the data sent with the C-APDU, it shall return:
 *
 * a) procedure bytes '61 xx' instructing the transport
 * layer of the terminal to issue a GET RESPONSE command
 * with a maximum length of 'xx'; or
 * b) status indicating a warning or error condition (but
 * not SW1 SW2 = '90 00').
 *
 * The GET RESPONSE command so issued is then treated as
 * described for case 2 commands.
 *
 * A GET RESPONSE can itself end in 61 xx with data before it: there is
 * more to come. Every piece is kept and the GET RESPONSEs go on until the
 * card says something else, so oFono gets the whole response once, with
 * the card's last status word, as the AT driver gives it. A modem may
 * also hand back data with the first 61 xx; that is kept too.
 */
static
void
binder_sim_logical_access_response(
    BinderSimSessionCbData* cbd,
    const BinderSimIoResponse* res)
{
    if (res->data_len) {
        if (!cbd->resp) {
            cbd->resp = g_byte_array_sized_new(res->data_len + 2);
        }
        g_byte_array_append(cbd->resp, res->data, res->data_len);
    }

    if (res->sw1 == 0x61) {
        if (cbd->resp && cbd->resp->len > LOGICAL_ACCESS_MAX_RESPONSE) {
            struct ofono_error err;

            ofono_error("APDU response too long");
            cbd->cb(binder_error_failure(&err), NULL, 0, cbd->data);
        } else {
            binder_sim_logical_access_transmit(cbd, CMD_GET_RESPONSE,
                0, 0, res->sw2, NULL);
        }
    } else {
        struct ofono_error err;
        const guint8 sw[2] = { (guint8) res->sw1, (guint8) res->sw2 };

        if (!cbd->resp) {
            cbd->resp = g_byte_array_sized_new(2);
        }
        g_byte_array_append(cbd->resp, sw, 2);
        cbd->cb(binder_error_ok(&err), cbd->resp->data, cbd->resp->len,
            cbd->data);
    }
}

static
void
binder_sim_logical_access_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSimSessionCbData* cbd = user_data;
    BinderSim* self = cbd->self;
    struct ofono_error err;

    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "iccTransmitApduLogicalChannel tx failed");
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("APDU transmit error %s", binder_radio_error_string(error));
    } else {
        BinderSimIoResponse* res = binder_sim_io_response_new(self, args);

        if (res) {
            binder_sim_logical_access_response(cbd, res);
            binder_sim_io_response_free(res);
            return;
        } else {
            ofono_error("Failed to parse APDU response");
        }
    }

    /* Error */
    cbd->cb(binder_error_failure(&err), NULL, 0, cbd->data);
}

static
void
binder_sim_logical_access(
    struct ofono_sim* sim,
    int channel,
    const unsigned char* pdu,
    unsigned int len,
    ofono_sim_logical_access_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    const char* hex_data;
    char* tmp;
    /* SIM Command APDU: CLA INS P1 P2 P3 Data */
    BinderSimSessionCbData* cbd = binder_sim_session_cbd_new(self, channel,
        pdu[0], cb, data);

    GASSERT(len >= 5);
    if (len > 5) {
        hex_data = tmp = binder_encode_hex(pdu + 5, len - 5);
    } else {
        tmp = NULL;
        hex_data = "";
    }

    binder_sim_logical_access_transmit(cbd, pdu[1], pdu[2], pdu[3], pdu[4],
        hex_data);
    binder_sim_session_cbd_unref(cbd);
    g_free(tmp);
}

static
void
binder_sim_session_read_binary(
    struct ofono_sim* sim,
    int session,
    int fileid,
    int start,
    int length,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_read_cb_t cb,
    void* data)
{
    struct ofono_error error;

    ofono_error("session_read_binary not implemented");
    cb(binder_error_failure(&error), NULL, 0, data);
}

static
void
binder_sim_session_read_record(
    struct ofono_sim* sim,
    int channel,
    int fileid,
    int record,
    int length,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_read_cb_t cb,
    void* data)
{
    struct ofono_error error;

    ofono_error("session_read_record not implemented");
    cb(binder_error_failure(&error), NULL, 0, data);
}

static
void
binder_sim_session_read_info(
    struct ofono_sim* sim,
    int channel,
    int fileid,
    const unsigned char* path,
    unsigned int path_len,
    ofono_sim_file_info_cb_t cb,
    void* data)
{
    struct ofono_error error;

    ofono_error("session_read_info not implemented");
    cb(binder_error_failure(&error), -1, -1, -1, NULL, 0, data);
}

static
void
binder_sim_refresh_cb(
    RadioClient* client,
    RADIO_IND code,
    const GBinderReader* reader,
    gpointer user_data)
{
    BinderSim* self = user_data;

    /*
     * BINDER_UNSOL_SIM_REFRESH may contain the EFID of the updated file,
     * so we could be more descrete here. However I have't actually
     * seen that in real life, let's just refresh everything for now.
     */
    ofono_sim_refresh_full(self->sim);
}

/*==========================================================================*
 * Card slot mapping (HIDL RadioConfig only)
 *==========================================================================*/

#define BINDER_SIM_MAX_LOGICAL_SLOTS 8

typedef struct binder_sim_slot_set {
    guint index;
    ofono_sim_set_active_card_slot_cb_t cb;
    void* data;
} BinderSimSlotSet;

static
void
binder_sim_slot_set_finish(
    BinderSim* self,
    gboolean ok)
{
    BinderSimSlotSet* set = self->slot_set;

    if (set) {
        struct ofono_error err;

        self->slot_set = NULL;
        if (ok) {
            set->cb(binder_error_ok(&err), set->data);
        } else {
            set->cb(binder_error_failure(&err), set->data);
        }
        g_slice_free(BinderSimSlotSet, set);
    }
}

static
gboolean
binder_sim_parse_slots_status(
    BinderSim* self,
    RADIO_CONFIG_RESP resp,
    const GBinderReader* args)
{
    GBinderReader reader;
    const guint8* vec;
    gsize count = 0, elemsize = 0, i;
    guint nlogical = 0;
    guint32* map;

    /* The 1.2 SimSlotStatus starts with the 1.0 one */
    if (resp != RADIO_CONFIG_RESP_GET_SIM_SLOTS_STATUS &&
        resp != RADIO_CONFIG_RESP_GET_SIM_SLOTS_STATUS_1_2) {
        DBG_(self, "unexpected slot status response %d", resp);
        return FALSE;
    }

    gbinder_reader_copy(&reader, args);
    vec = gbinder_reader_read_hidl_vec(&reader, &count, &elemsize);
    if (!vec || !count || elemsize < sizeof(RadioSimSlotStatus)) {
        DBG_(self, "could not parse slot status");
        return FALSE;
    }

    /* Each active physical slot is mapped to exactly one logical slot */
    for (i = 0; i < count; i++) {
        RadioSimSlotStatus slot;

        memcpy(&slot, vec + i * elemsize, sizeof(slot));
        if (slot.slotState == RADIO_SLOT_STATE_ACTIVE) {
            if (slot.logicalSlotId >= BINDER_SIM_MAX_LOGICAL_SLOTS) {
                ofono_warn("Invalid logical slot %u", slot.logicalSlotId);
                return FALSE;
            }
            nlogical = MAX(nlogical, slot.logicalSlotId + 1);
        }
    }

    map = nlogical ? g_new0(guint32, nlogical) : NULL;
    for (i = 0; i < count; i++) {
        RadioSimSlotStatus slot;

        memcpy(&slot, vec + i * elemsize, sizeof(slot));
        if (slot.slotState == RADIO_SLOT_STATE_ACTIVE &&
            slot.logicalSlotId < nlogical) {
            map[slot.logicalSlotId] = (guint32) i;
            if (slot.logicalSlotId == self->card->slot) {
                DBG_(self, "logical slot %u <- physical slot %u",
                    self->card->slot, (guint) i);
                /* ofono numbers card slots from 1 */
                ofono_sim_set_active_card_slot(self->sim, (guint) i + 1);
            }
        }
    }

    g_free(self->slot_map);
    self->slot_map = map;
    self->slot_map_len = nlogical;

    DBG_(self, "%u physical slot(s), %u logical", (guint) count, nlogical);
    ofono_sim_set_card_slot_count(self->sim, (guint) count);
    return self->card->slot < self->slot_map_len;
}

static
void
binder_sim_slot_mapping_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_CONFIG_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data);

static
gboolean
binder_sim_send_slot_mapping(
    BinderSim* self)
{
    const guint len = self->slot_map_len;
    guint32* map = g_memdup(self->slot_map, len * sizeof(guint32));
    GBinderWriter writer;
    RadioRequest* req;
    guint i;

    map[self->card->slot] = self->slot_set->index;
    for (i = 0; i < len; i++) {
        DBG_(self, "logical slot %u -> physical slot %u", i, map[i]);
    }

    req = radio_config_request_new(self->radio_config,
        RADIO_CONFIG_REQ_SET_SIM_SLOTS_MAPPING, &writer,
        binder_sim_slot_mapping_cb, NULL, self);
    gbinder_writer_add_cleanup(&writer, g_free, map);
    gbinder_writer_append_hidl_vec(&writer, map, len, sizeof(guint32));
    radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);

    /* The first attempt tends to fail while the card is still settling */
    radio_request_set_retry(req, 3000, 2);

    radio_request_drop(self->slot_mapping_req);
    self->slot_mapping_req = radio_request_try_submit(req);
    return self->slot_mapping_req != NULL;
}

static
void
binder_sim_slots_status_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_CONFIG_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSim* self = user_data;
    gboolean ok = FALSE;

    GASSERT(self->slots_status_req == req);
    radio_request_unref(self->slots_status_req);
    self->slots_status_req = NULL;

    if (status != RADIO_TX_STATUS_OK || error != RADIO_ERROR_NONE) {
        DBG_(self, "no slot status (status %d, error %s)", status,
            binder_radio_error_string(error));
    } else {
        ok = binder_sim_parse_slots_status(self, resp, args);
    }

    /* A switch may have been waiting for the map */
    if (self->slot_set && !self->slot_mapping_req) {
        if (!ok || !binder_sim_send_slot_mapping(self)) {
            ofono_error("No slot mapping available");
            binder_sim_slot_set_finish(self, FALSE);
        }
    }
}

static
gboolean
binder_sim_query_slots_status(
    BinderSim* self)
{
    if (!self->radio_config ||
        radio_config_interface_type(self->radio_config) !=
            RADIO_INTERFACE_TYPE_HIDL) {
        return FALSE;
    }
    if (!self->slots_status_req) {
        RadioRequest* req = radio_config_request_new(self->radio_config,
            RADIO_CONFIG_REQ_GET_SIM_SLOTS_STATUS, NULL,
            binder_sim_slots_status_cb, NULL, self);

        radio_request_set_timeout(req, SIM_IO_TIMEOUT_SECS * 1000);
        self->slots_status_req = radio_request_try_submit(req);
    }
    return self->slots_status_req != NULL;
}

static
void
binder_sim_slot_mapping_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_CONFIG_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSim* self = user_data;
    const gboolean ok = status == RADIO_TX_STATUS_OK &&
        error == RADIO_ERROR_NONE;

    GASSERT(self->slot_mapping_req == req);
    radio_request_unref(self->slot_mapping_req);
    self->slot_mapping_req = NULL;

    DBG_(self, "status %d error %s", status, binder_radio_error_string(error));
    if (ok) {
        /* Pick up the new mapping */
        binder_sim_query_slots_status(self);
    }
    binder_sim_slot_set_finish(self, ok);
}

static
void
binder_sim_set_active_card_slot(
    struct ofono_sim* sim,
    unsigned int index,
    ofono_sim_set_active_card_slot_cb_t cb,
    void* data)
{
    BinderSim* self = binder_sim_get_data(sim);
    BinderSimSlotSet* set;

    if (self->slot_set) {
        struct ofono_error err;

        ofono_error("Slot switch already in progress");
        cb(binder_error_failure(&err), data);
        return;
    }

    set = g_slice_new0(BinderSimSlotSet);
    set->index = index;
    set->cb = cb;
    set->data = data;
    self->slot_set = set;

    if (self->card->slot < self->slot_map_len && !self->slots_status_req) {
        if (!binder_sim_send_slot_mapping(self)) {
            binder_sim_slot_set_finish(self, FALSE);
        }
    } else if (!binder_sim_query_slots_status(self)) {
        ofono_error("No slot mapping available");
        binder_sim_slot_set_finish(self, FALSE);
    }
}

static
gboolean
binder_sim_register(
    gpointer user)
{
    BinderSim* self = user;
    RadioClient* client = self->g->client;

    DBG_(self, "");
    GASSERT(self->idle_id);
    self->idle_id = 0;

    ofono_sim_register(self->sim);
    binder_sim_query_slots_status(self);

    /* Register for change notifications */
    self->card_event_id[SIM_CARD_STATUS_EVENT] =
        binder_sim_card_add_status_changed_handler(self->card,
            binder_sim_status_changed_cb, self);
    self->card_event_id[SIM_CARD_APP_EVENT] =
        binder_sim_card_add_app_changed_handler(self->card,
            binder_sim_app_changed_cb, self);
    self->sim_state_watch_id =
        ofono_watch_add_sim_state_changed_handler(self->watch,
            binder_sim_state_changed_cb, self);

    /* And IRadio events */
    self->io_event_id[IO_EVENT_SIM_REFRESH] =
        radio_client_add_indication_handler(client,
            self->api->sim_refresh_ind,
            binder_sim_refresh_cb, self);

    /* Check the current state */
    binder_sim_status_changed_cb(self->card, self);
    return G_SOURCE_REMOVE;
}

static
int
binder_sim_probe(
    struct ofono_sim* sim,
    unsigned int vendor,
    void* data)
{
    BinderModem* modem = binder_modem_get_data(data);
    BinderSim* self = g_new0(BinderSim, 1);
    RadioClient* sim_client = modem->clients.sim_client;
    const BinderSimApi* api = radio_client_aidl_interface(sim_client) ==
        RADIO_SIM_INTERFACE ? &binder_sim_api_aidl : &binder_sim_api_hidl;

    self->log_prefix = binder_dup_prefix(modem->log_prefix);
    self->empty_pin_query_allowed = modem->config.empty_pin_query;
    self->card = binder_sim_card_ref(modem->sim_card);
    self->g = radio_request_group_new(sim_client);
    self->network_g = radio_request_group_new(modem->clients.network_client);
    self->radio_config = radio_config_new();
    self->watch = ofono_watch_new(binder_modem_get_path(modem));
    self->sim = sim;
    self->api = api;

    DBG_(self, "%s api", api->name);
    binder_sim_invalidate_passwd_state(self);
    self->idle_id = g_idle_add(binder_sim_register, self);
    ofono_sim_set_data(sim, self);
    return 0;
}

static void binder_sim_remove(struct ofono_sim *sim)
{
    BinderSim* self = binder_sim_get_data(sim);

    DBG_(self, "");

    g_list_free_full(self->pin_cbd_list, (GDestroyNotify)
        binder_sim_pin_cbd_free);

    radio_client_remove_all_handlers(self->g->client, self->io_event_id);
    radio_request_drop(self->query_pin_retries_req);
    radio_request_group_cancel(self->g);
    radio_request_group_unref(self->g);
    radio_request_group_cancel(self->network_g);
    radio_request_group_unref(self->network_g);
    radio_request_drop(self->slots_status_req);
    radio_request_drop(self->slot_mapping_req);
    radio_config_unref(self->radio_config);
    if (self->slot_set) {
        g_slice_free(BinderSimSlotSet, self->slot_set);
    }
    g_free(self->slot_map);

    gutil_source_remove(self->list_apps_id);
    gutil_source_remove(self->idle_id);
    gutil_source_remove(self->query_passwd_state_timeout_id);

    binder_sim_card_remove_handler(self->card,
        self->query_passwd_state_sim_status_refresh_id);

    ofono_watch_remove_handler(self->watch, self->sim_state_watch_id);
    ofono_watch_unref(self->watch);

    binder_sim_card_remove_all_handlers(self->card, self->card_event_id);
    binder_sim_card_unref(self->card);

    g_free(self->log_prefix);
    g_free(self);

    ofono_sim_set_data(sim, NULL);
}

/*==========================================================================*
 * HIDL API Flavor
 *==========================================================================*/

static
void
binder_sim_api_write_icc_io_for_app_args_hidl(
    GBinderWriter* args,
    BinderSim* self,
    guint cmd,
    int fid,
    guint p1,
    guint p2,
    guint p3,
    const char* hex_data,
    const guchar* path,
    guint path_len)
{
    static const char empty[] = "";
    RadioIccIo* io = gbinder_writer_new0(args, RadioIccIo);
    guint parent;

    io->command = cmd;
    io->fileId = fid;
    io->path.data.str = binder_sim_append_path(self, args, fid, path,
        path_len);
    io->path.len = strlen(io->path.data.str);
    io->p1 = p1;
    io->p2 = p2;
    io->p3 = p3;
    binder_copy_hidl_string(args, &io->data, hex_data);
    io->pin2.data.str = empty;
    binder_copy_hidl_string(args, &io->aid,
        binder_sim_card_app_aid(self->card));

    /* Write the parent structure */
    parent = gbinder_writer_append_buffer_object(args, io, sizeof(*io));

    /* Write the string data in the right order */
    binder_append_hidl_string_data(args, io, path, parent);
    binder_append_hidl_string_data(args, io, data, parent);
    binder_append_hidl_string_data(args, io, pin2, parent);
    binder_append_hidl_string_data(args, io, aid, parent);
}

static
BinderSimIoResponse*
binder_sim_api_read_icc_io_result_hidl(
    GBinderReader* reader)
{
    BinderSimIoResponse* resp = NULL;
    const RadioIccIoResult* result =
        gbinder_reader_read_hidl_struct(reader, RadioIccIoResult);

    if (result) {
        const char* hex = result->response.data.str;

        DBG("sw1=0x%02X,sw2=0x%02X,%s", result->sw1, result->sw2, hex);
        resp = g_slice_new0(BinderSimIoResponse);
        resp->sw1 = result->sw1;
        resp->sw2 = result->sw2;
        resp->data = binder_decode_hex(hex, -1, &resp->data_len);
    }
    return resp;
}

static
void
binder_sim_api_write_icc_transmit_apdu_logical_channel_args_hidl(
    GBinderWriter* args,
    BinderSimSessionCbData* cbd,
    int ins,
    int p1,
    int p2,
    int p3,
    const char* hex_data)
{
    RadioSimApdu* apdu = gbinder_writer_new0(args, RadioSimApdu);
    guint parent;

    apdu->sessionId = cbd->channel;
    apdu->cla = cbd->cla;
    apdu->instruction = ins;
    apdu->p1 = p1;
    apdu->p2 = p2;
    apdu->p3 = p3;

    binder_copy_hidl_string(args, &apdu->data, hex_data);
    parent = gbinder_writer_append_buffer_object(args, apdu, sizeof(*apdu));
    binder_append_hidl_string_data(args, apdu, data, parent);
}

static
RadioRequest*
binder_sim_create_supply_network_depersonalization_req_hidl(
    BinderSimPinCbData* cbd,
    const char* passwd,
    RadioRequestCompleteFunc cb)
{
    BinderSim* self = cbd->self;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->g,
        RADIO_REQ_SUPPLY_NETWORK_DEPERSONALIZATION, &writer,
        cb, binder_sim_pin_req_done, cbd);

    gbinder_writer_append_hidl_string_copy(&writer, passwd);
    return req;
}

static const BinderSimApi binder_sim_api_hidl = {
    "hidl",
    binder_write_string_arg_hidl,
    binder_take_string_arg_hidl,
    binder_read_string_arg_hidl,
    RADIO_REQ_GET_IMSI_FOR_APP,
    RADIO_REQ_SUPPLY_ICC_PIN_FOR_APP,
    RADIO_REQ_SUPPLY_ICC_PIN2_FOR_APP,
    RADIO_REQ_SUPPLY_ICC_PUK_FOR_APP,
    RADIO_REQ_SUPPLY_ICC_PUK2_FOR_APP,
    RADIO_REQ_CHANGE_ICC_PIN_FOR_APP,
    RADIO_REQ_CHANGE_ICC_PIN2_FOR_APP,
    RADIO_REQ_ICC_OPEN_LOGICAL_CHANNEL,
    RADIO_REQ_ICC_CLOSE_LOGICAL_CHANNEL,
    RADIO_REQ_GET_FACILITY_LOCK_FOR_APP,
    RADIO_REQ_SET_FACILITY_LOCK_FOR_APP,
    RADIO_REQ_ICC_IO_FOR_APP,
    binder_sim_api_write_icc_io_for_app_args_hidl,
    binder_sim_api_read_icc_io_result_hidl,
    RADIO_REQ_ICC_TRANSMIT_APDU_LOGICAL_CHANNEL,
    binder_sim_api_write_icc_transmit_apdu_logical_channel_args_hidl,
    binder_sim_create_supply_network_depersonalization_req_hidl,
    RADIO_IND_SIM_REFRESH
};

/*==========================================================================*
 * AIDL API Flavor
 *==========================================================================*/

static
void
binder_sim_api_write_icc_io_for_app_args_aidl(
    GBinderWriter* args,
    BinderSim* self,
    guint cmd,
    int fid,
    guint p1,
    guint p2,
    guint p3,
    const char* hex_data,
    const guchar* path,
    guint path_len)
{
    GBinderWriter parcel;

    /*
     * package android.hardware.radio.sim;
     * parcelable IccIo {
     *   int command;
     *   int fileId;
     *   String path;
     *   int p1;
     *   int p2;
     *   int p3;
     *   String data;
     *   String pin2;
     *   String aid;
     * }
     *
     * IRadioSim.aidl:
     * void iccIoForApp(in int serial, in IccIo iccIo);
     */
    gbinder_writer_start_parcelable(args, &parcel);
    gbinder_writer_append_int32(&parcel, cmd); /* command */
    gbinder_writer_append_int32(&parcel, fid); /* fileId */
    gbinder_writer_append_string16(&parcel, /* path */
        binder_sim_append_path(self, &parcel, fid, path, path_len));
    gbinder_writer_append_int32(&parcel, p1);
    gbinder_writer_append_int32(&parcel, p2);
    gbinder_writer_append_int32(&parcel, p3);
    gbinder_writer_append_string16(&parcel, hex_data ? hex_data : "");
    gbinder_writer_append_string16(&parcel, ""); /* pin2 */
    gbinder_writer_append_string16(&parcel, /* aid */
        binder_sim_card_app_aid(self->card));
    gbinder_writer_finish_parcelable(&parcel);
}

static
BinderSimIoResponse*
binder_sim_api_read_icc_io_result_aidl(
    GBinderReader* reader)
{
    BinderSimIoResponse* resp = NULL;
    GBinderReader parcel;

    /*
     * package android.hardware.radio.sim;
     * parcelable IccIoResult {
     *   int sw1;
     *   int sw2;
     *   String simResponse;
     * }
     */
    if (gbinder_reader_start_parcelable(reader, &parcel, NULL)) {
        gint32 sw1, sw2;
        gchar* hex;

        if (gbinder_reader_read_int32(&parcel, &sw1) &&
            gbinder_reader_read_int32(&parcel, &sw2) &&
            gbinder_reader_read_nullable_string16(&parcel, &hex)) {
            DBG("sw1=0x%02X,sw2=0x%02X,%s", sw1, sw2, hex);
            resp = g_slice_new0(BinderSimIoResponse);
            resp->sw1 = sw1;
            resp->sw2 = sw2;
            resp->data = binder_decode_hex(hex, -1, &resp->data_len);
            g_free(hex);
        }
        gbinder_reader_finish_parcelable(&parcel);
    }
    return resp;
}

static
void
binder_sim_api_write_icc_transmit_apdu_logical_channel_args_aidl(
    GBinderWriter* args,
    BinderSimSessionCbData* cbd,
    int ins,
    int p1,
    int p2,
    int p3,
    const char* hex_data)
{
    GBinderWriter parcel;

    /*
     * package android.hardware.radio.sim;
     * parcelable SimApdu {
     *   int sessionId;
     *   int cla;
     *   int instruction;
     *   int p1;
     *   int p2;
     *   int p3;
     *   String data;
     *   boolean isEs10; // Since v2
     * }
     */
    gbinder_writer_start_parcelable(args, &parcel);
    gbinder_writer_append_int32(&parcel, cbd->channel);
    gbinder_writer_append_int32(&parcel, cbd->cla);
    gbinder_writer_append_int32(&parcel, ins);
    gbinder_writer_append_int32(&parcel, p1);
    gbinder_writer_append_int32(&parcel, p2);
    gbinder_writer_append_int32(&parcel, p3);
    gbinder_writer_append_string16(&parcel, hex_data);
    gbinder_writer_append_bool(&parcel, FALSE);
    gbinder_writer_finish_parcelable(&parcel);
}

static
RadioRequest*
binder_sim_create_supply_network_depersonalization_req_aidl(
    BinderSimPinCbData* cbd,
    const char* passwd,
    RadioRequestCompleteFunc cb)
{
    BinderSim* self = cbd->self;
    GBinderWriter writer;
    RadioRequest* req = radio_request_new2(self->network_g,
        RADIO_NETWORK_REQ_SUPPLY_NETWORK_DEPERSONALIZATION, &writer,
        cb, binder_sim_pin_req_done, cbd);

    gbinder_writer_append_string16(&writer, passwd);
    return req;
}

static const BinderSimApi binder_sim_api_aidl = {
    "aidl",
    binder_write_string_arg_aidl,
    binder_take_string_arg_aidl,
    binder_read_string_arg_aidl,
    RADIO_SIM_REQ_GET_IMSI_FOR_APP,
    RADIO_SIM_REQ_SUPPLY_ICC_PIN_FOR_APP,
    RADIO_SIM_REQ_SUPPLY_ICC_PIN2_FOR_APP,
    RADIO_SIM_REQ_SUPPLY_ICC_PUK_FOR_APP,
    RADIO_SIM_REQ_SUPPLY_ICC_PUK2_FOR_APP,
    RADIO_SIM_REQ_CHANGE_ICC_PIN_FOR_APP,
    RADIO_SIM_REQ_CHANGE_ICC_PIN2_FOR_APP,
    RADIO_SIM_REQ_ICC_OPEN_LOGICAL_CHANNEL,
    RADIO_SIM_REQ_ICC_CLOSE_LOGICAL_CHANNEL,
    RADIO_SIM_REQ_GET_FACILITY_LOCK_FOR_APP,
    RADIO_SIM_REQ_SET_FACILITY_LOCK_FOR_APP,
    RADIO_SIM_REQ_ICC_IO_FOR_APP,
    binder_sim_api_write_icc_io_for_app_args_aidl,
    binder_sim_api_read_icc_io_result_aidl,
    RADIO_SIM_REQ_ICC_TRANSMIT_APDU_LOGICAL_CHANNEL,
    binder_sim_api_write_icc_transmit_apdu_logical_channel_args_aidl,
    binder_sim_create_supply_network_depersonalization_req_aidl,
    RADIO_SIM_IND_SIM_REFRESH
};

/*==========================================================================*
 * API
 *==========================================================================*/

static const struct ofono_sim_driver binder_sim_driver = {
    .name                   = BINDER_DRIVER,
    .probe                  = binder_sim_probe,
    .remove                 = binder_sim_remove,
    .read_file_info         = binder_sim_ofono_read_file_info,
    .read_file_transparent  = binder_sim_ofono_read_file_transparent,
    .read_file_linear       = binder_sim_ofono_read_file_linear,
    .read_file_cyclic       = binder_sim_ofono_read_file_cyclic,
    .write_file_transparent = binder_sim_write_file_transparent,
    .write_file_linear      = binder_sim_write_file_linear,
    .write_file_cyclic      = binder_sim_write_file_cyclic,
    .read_imsi              = binder_sim_read_imsi,
    .query_passwd_state     = binder_sim_query_passwd_state,
    .send_passwd            = binder_sim_pin_send,
    .lock                   = binder_sim_pin_change_state,
    .reset_passwd           = binder_sim_pin_send_puk,
    .change_passwd          = binder_sim_change_passwd,
    .query_pin_retries      = binder_sim_query_pin_retries,
    .query_facility_lock    = binder_sim_query_facility_lock,
    .list_apps              = binder_sim_list_apps,
    .open_channel2          = binder_sim_open_channel,
    .close_channel          = binder_sim_close_channel,
    .session_read_binary    = binder_sim_session_read_binary,
    .session_read_record    = binder_sim_session_read_record,
    .session_read_info      = binder_sim_session_read_info,
    .logical_access         = binder_sim_logical_access,
    .set_active_card_slot   = binder_sim_set_active_card_slot
};

void
binder_sim_init()
{
    ofono_sim_driver_register(&binder_sim_driver);
}

void
binder_sim_cleanup()
{
    ofono_sim_driver_unregister(&binder_sim_driver);
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
