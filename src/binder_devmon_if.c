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

#include "binder_devmon.h"
#include "binder_log.h"
#include "binder_system.h"
#include "binder_util.h"

#include <radio_client.h>
#include <radio_request.h>
#include <radio_network_types.h>

#include <gbinder_writer.h>

#include <gutil_macros.h>

enum binder_devmon_if_system_event {
    SYSTEM_EVENT_BATTERY,
    SYSTEM_EVENT_CHARGER,
    SYSTEM_EVENT_DISPLAY,
    SYSTEM_EVENT_COUNT
};

typedef struct binder_devmon_if_api {
    const char* name;
    RADIO_REQ set_indication_filter_req;
    RADIO_IND_FILTER ind_filter_all;
    RADIO_IND_FILTER ind_filter_off;
} DevMonApi;

typedef struct binder_devmon_if {
    BinderDevmon pub;
    BinderSystem* system;
    int cell_info_interval_short_ms;
    int cell_info_interval_long_ms;
} DevMon;

typedef struct binder_devmon_if_io {
    BinderDevmonIo pub;
    struct ofono_slot* slot;
    const DevMonApi* api;
    BinderSystem* system;
    RadioClient* network_client;
    RadioRequest* req;
    gboolean ind_filter_supported;
    gulong system_event_id[SYSTEM_EVENT_COUNT];
    int cell_info_interval_short_ms;
    int cell_info_interval_long_ms;
} DevMonIo;

/* Binder API flavors */
static const DevMonApi binder_devmon_if_api_hidl = {
    "hidl",
    RADIO_REQ_SET_INDICATION_FILTER,
    RADIO_IND_FILTER_ALL,
    RADIO_IND_FILTER_DATA_CALL_DORMANCY
};

static const DevMonApi binder_devmon_if_api_hidl_1_2 = {
    "hidl_1_2",
    RADIO_REQ_SET_INDICATION_FILTER_1_2,
    RADIO_IND_FILTER_ALL_1_2,
    RADIO_IND_FILTER_DATA_CALL_DORMANCY
};

static const DevMonApi binder_devmon_if_api_hidl_1_5 = {
    "hidl_1_5",
    RADIO_REQ_SET_INDICATION_FILTER_1_5,
    RADIO_IND_FILTER_ALL_1_5,
    RADIO_IND_FILTER_DATA_CALL_DORMANCY
};

static const DevMonApi binder_devmon_if_api_aidl = {
    "aidl",
    RADIO_NETWORK_REQ_SET_INDICATION_FILTER,
    /* Some devices don't like setting all filters */
    RADIO_IND_FILTER_SIGNAL_STRENGTH |
    RADIO_IND_FILTER_FULL_NETWORK_STATE |
    RADIO_IND_FILTER_DATA_CALL_DORMANCY |
    RADIO_IND_FILTER_LINK_CAPACITY_ESTIMATE |
    RADIO_IND_FILTER_PHYSICAL_CHANNEL_CONFIG |
    RADIO_IND_FILTER_REGISTRATION_FAILURE |
    RADIO_IND_FILTER_BARRING_INFO,
    RADIO_IND_FILTER_DATA_CALL_DORMANCY
};

#define DBG_(self,fmt,args...) \
    DBG("%s: " fmt, radio_client_slot((self)->network_client), ##args)

inline static DevMon* binder_devmon_if_cast(BinderDevmon* pub)
    { return G_CAST(pub, DevMon, pub); }

inline static DevMonIo* binder_devmon_if_io_cast(BinderDevmonIo* pub)
    { return G_CAST(pub, DevMonIo, pub); }

static
void
binder_devmon_if_io_indication_filter_sent(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    DevMonIo* self = user_data;

    GASSERT(self->req == req);
    radio_request_unref(self->req);
    self->req = NULL;

    if (status != RADIO_TX_STATUS_OK) {
        DBG_(self, "setIndicationFilter tx failed");
    } else if (error == RADIO_ERROR_REQUEST_NOT_SUPPORTED) {
        /* This is a permanent failure */
        DBG_(self, "Indication response filter is not supported");
        self->ind_filter_supported = FALSE;
    } else if (error != RADIO_ERROR_NONE) {
        DBG_(self, "setIndicationFilter error %s",
             binder_radio_error_string(error));
    }
}

static
void
binder_devmon_if_io_set_indication_filter(
    DevMonIo* self)
{
    if (self->ind_filter_supported) {
        GBinderWriter args;
        const DevMonApi* api = self->api;
        const RADIO_IND_FILTER filter =
            binder_system_display_off(self->system) ?
            api->ind_filter_off : api->ind_filter_all;
        RadioRequest* req = radio_request_new(self->network_client,
            api->set_indication_filter_req, &args,
            binder_devmon_if_io_indication_filter_sent, NULL, self);

        /*
         * 1.0/IRadio.hal:
         * oneway setIndicationFilter(int32_t serial,
         *     bitfield<IndicationFilter> indicationFilter);
         *
         * 1.2/IRadio.hal:
         * oneway setIndicationFilter_1_2(int32_t serial,
         *     bitfield<IndicationFilter> indicationFilter);
         *
         * 1.5/IRadio.hal:
         * oneway setIndicationFilter_1_5(int32_t serial,
         *     bitfield<IndicationFilter> indicationFilter);
         *
         * IRadioNetwork.aidl:
         * void setIndicationFilter(in int serial, in int indicationFilter);
         */
        DBG_(self, "Setting indication filter: 0x%02x", filter);
        gbinder_writer_append_int32(&args, filter);
        radio_request_drop(self->req);
        self->req = radio_request_try_submit(req);
    }
}

static
void
binder_devmon_if_io_set_cell_info_update_interval(
    DevMonIo* self)
{
    ofono_slot_set_cell_info_update_interval(self->slot, self,
        (!binder_system_display_off(self->system) &&
            (binder_system_charging(self->system) ||
             binder_system_battery_ok(self->system))) ?
                self->cell_info_interval_short_ms :
                self->cell_info_interval_long_ms);
}

static
void
binder_devmon_if_io_battery_cb(
    BinderSystem* system,
    void* user_data)
{
    binder_devmon_if_io_set_cell_info_update_interval((DevMonIo*)user_data);
}

static
void binder_devmon_if_io_charger_cb(
    BinderSystem* system,
    void* user_data)
{
    binder_devmon_if_io_set_cell_info_update_interval((DevMonIo*)user_data);
}

static
void
binder_devmon_if_io_display_cb(
    BinderSystem* system,
    void* user_data)
{
    DevMonIo* self = user_data;

    binder_devmon_if_io_set_indication_filter(self);
    binder_devmon_if_io_set_cell_info_update_interval(self);
}

static
void
binder_devmon_if_io_free(
    BinderDevmonIo* io)
{
    DevMonIo* self = binder_devmon_if_io_cast(io);

    binder_system_remove_all_handlers(self->system, self->system_event_id);
    binder_system_unref(self->system);

    radio_request_drop(self->req);
    radio_client_unref(self->network_client);

    ofono_slot_drop_cell_info_requests(self->slot, self);
    ofono_slot_unref(self->slot);
    g_free(self);
}

static
BinderDevmonIo*
binder_devmon_if_start_io(
    BinderDevmon* devmon,
    BinderClients* clients,
    struct ofono_slot* slot)
{
    DevMon* impl = binder_devmon_if_cast(devmon);
    DevMonIo* self = g_new0(DevMonIo, 1);
    RadioClient* network_client = clients->network_client;
    RADIO_AIDL_INTERFACE aidl = radio_client_aidl_interface(network_client);
    RADIO_INTERFACE hidl = radio_client_interface(network_client);
    const DevMonApi* api =
        (aidl == RADIO_NETWORK_INTERFACE) ? &binder_devmon_if_api_aidl :
        (hidl >= RADIO_INTERFACE_1_5) ? &binder_devmon_if_api_hidl_1_5 :
        (hidl >= RADIO_INTERFACE_1_2) ? &binder_devmon_if_api_hidl_1_2 :
        &binder_devmon_if_api_hidl;

    self->pub.free = binder_devmon_if_io_free;
    self->ind_filter_supported = TRUE;
    self->slot = ofono_slot_ref(slot);
    self->network_client = radio_client_ref(network_client);
    self->api = api;

    self->system = binder_system_ref(impl->system);
    self->system_event_id[SYSTEM_EVENT_BATTERY] =
        binder_system_add_battery_state_handler(self->system,
            binder_devmon_if_io_battery_cb, self);
    self->system_event_id[SYSTEM_EVENT_CHARGER] =
        binder_system_add_charger_state_handler(self->system,
            binder_devmon_if_io_charger_cb, self);
    self->system_event_id[SYSTEM_EVENT_DISPLAY] =
        binder_system_add_display_state_handler(self->system,
            binder_devmon_if_io_display_cb, self);

    self->cell_info_interval_short_ms = impl->cell_info_interval_short_ms;
    self->cell_info_interval_long_ms = impl->cell_info_interval_long_ms;

    binder_devmon_if_io_set_indication_filter(self);
    binder_devmon_if_io_set_cell_info_update_interval(self);
    return &self->pub;
}

static
void
binder_devmon_if_free(
    BinderDevmon* devmon)
{
    DevMon* self = binder_devmon_if_cast(devmon);

    binder_system_unref(self->system);
    g_free(self);
}

/*==========================================================================*
 * API
 *==========================================================================*/

BinderDevmon*
binder_devmon_if_new(
    const BinderSlotConfig* config)
{
    DevMon* self = g_new0(DevMon, 1);

    self->pub.free = binder_devmon_if_free;
    self->pub.start_io = binder_devmon_if_start_io;
    self->system = binder_system_new();
    self->cell_info_interval_short_ms = config->cell_info_interval_short_ms;
    self->cell_info_interval_long_ms = config->cell_info_interval_long_ms;
    return &self->pub;
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
