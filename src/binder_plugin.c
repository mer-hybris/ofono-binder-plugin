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

#include "binder_call_barring.h"
#include "binder_call_forwarding.h"
#include "binder_call_settings.h"
#include "binder_call_volume.h"
#include "binder_cbs.h"
#include "binder_cell_info.h"
#include "binder_data.h"
#include "binder_devinfo.h"
#include "binder_devmon.h"
#include "binder_felix_ims.h"
#include "binder_gprs.h"
#include "binder_gprs_context.h"
#include "binder_ims.h"
#include "binder_log.h"
#include "binder_logger.h"
#include "binder_modem.h"
#include "binder_netreg.h"
#include "binder_network.h"
#include "binder_radio.h"
#include "binder_radio_caps.h"
#include "binder_radio_settings.h"
#include "binder_sim.h"
#include "binder_sim_card.h"
#include "binder_sim_settings.h"
#include "binder_sms.h"
#include "binder_stk.h"
#include "binder_ussd.h"
#include "binder_util.h"
#include "binder_voicecall.h"

#include "binder_ext_plugin.h"
#include "binder_ext_plugin_impl.h"
#include "binder_ext_slot.h"

#include <ofono/conf.h>
#include <ofono/log.h>
#include <ofono/plugin.h>
#include <ofono/storage.h>
#include <ofono/slot.h>
#include <ofono/watch.h>

#include <radio_client.h>
#include <radio_config.h>
#include <radio_instance.h>

#include <radio_data_types.h>
#include <radio_modem_types.h>
#include <radio_voice_types.h>

#include <gbinder_servicemanager.h>
#include <gbinder_reader.h>

#include <gutil_intarray.h>
#include <gutil_ints.h>
#include <gutil_misc.h>
#include <gutil_strv.h>

#include <gio/gio.h>

#include <linux/capability.h>
#include <sys/types.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#include <grp.h>

/*
 * Object hierarhy:
 *
 * BinderPlugin
 * ============
 *       |
 *       +--> BinderSlot ---> BinderSlotIo
 *       |    ==========
 *       |          |
 *       |          +--> BinderService
 *       |          |
 *       |         ...
 *       |          |
 *       |          +--> BinderService
 *       |
 *       +--- BinderSlot ---> BinderSlotIo
 *       |    ==========
 *       |          |
 *      ...        ...
 *
 * With HIDL backend there's only one BinderService per slot and
 * all services in BinderServices structure actually point to the
 * same IRadio service.
 *
 * When AIDL backend is in use, there are multiple BinderServices
 * per slot, and the services in BinderServices actually point to
 * different remote objects implemented different AIDL interfaces
 * e.g. IRadioSim, IRadioVoice and so on.
 *
 * BinderSlotIo gets created for each slot after all required
 * services have been connected.
 */
#define BINDER_SLOT_NUMBER_AUTOMATIC (0xffffffff)
#define BINDER_GET_DEVICE_IDENTITY_RETRIES_LAST 2

#define BINDER_CONF_FILE                "binder.conf"
#define BINDER_CONF_LIST_DELIMITER      ','
#define BINDER_SLOT_RADIO_INTERFACE_1_0 "1.0"
#define BINDER_SLOT_RADIO_INTERFACE_1_1 "1.1"
#define BINDER_SLOT_RADIO_INTERFACE_1_2 "1.2"
#define BINDER_SLOT_RADIO_INTERFACE_1_3 "1.3"
#define BINDER_SLOT_RADIO_INTERFACE_1_4 "1.4"
#define BINDER_SLOT_RADIO_INTERFACE_1_5 "1.5"

/* v(version) */
#define BINDER_FOREACH_HIDL_INTERFACE(v) \
    v(1_0) v(1_1) v(1_2) v(1_3) v(1_4) v(1_5)

/*
 * The convention is that the keys which can only appear in the [Settings]
 * section start with the upper case, those which may appear in the [slotX]
 * i.e. slot specific section start with lower case.
 *
 * Slot specific settings may also appear in the [Settings] section in which
 * case they apply to all modems. The exceptions are "path" and "slot" values
 * which must be unique and therefore must appear in the section(s) for the
 * respective slot(s).
 */
#define BINDER_CONF_PLUGIN_DEVICE             "Device"
#define BINDER_CONF_PLUGIN_IDENTITY           "Identity"
#define BINDER_CONF_PLUGIN_3GLTE_HANDOVER     "3GLTEHandover"
#define BINDER_CONF_PLUGIN_MAX_NON_DATA_MODE  "MaxNonDataMode"
#define BINDER_CONF_PLUGIN_SET_RADIO_CAP      "SetRadioCapability"
#define BINDER_CONF_PLUGIN_EXPECT_SLOTS       "ExpectSlots"
#define BINDER_CONF_PLUGIN_IGNORE_SLOTS       "IgnoreSlots"
#define BINDER_CONF_PLUGIN_INTERFACE_TYPE     "InterfaceType"

/* Slot specific */
#define BINDER_CONF_SLOT_PATH                 "path"
#define BINDER_CONF_SLOT_NUMBER               "slot"
#define BINDER_CONF_SLOT_EXT_PLUGIN           "extPlugin"
#define BINDER_CONF_SLOT_RADIO_INTERFACE      "radioInterface"
#define BINDER_CONF_SLOT_START_TIMEOUT_MS     "startTimeout"
#define BINDER_CONF_SLOT_REQUEST_TIMEOUT_MS   "timeout"
#define BINDER_CONF_SLOT_DISABLE_FEATURES     "disableFeatures"
#define BINDER_CONF_SLOT_EMPTY_PIN_QUERY      "emptyPinQuery"
#define BINDER_CONF_SLOT_DEVMON               "deviceStateTracking"
#define BINDER_CONF_SLOT_USE_DATA_PROFILES    "useDataProfiles"
#define BINDER_CONF_SLOT_DEFAULT_DATA_PROFILE_ID "defaultDataProfileId"
#define BINDER_CONF_SLOT_MMS_DATA_PROFILE_ID  "mmsDataProfileId"
#define BINDER_CONF_SLOT_ALLOW_DATA_REQ       "allowDataReq"
#define BINDER_CONF_SLOT_USE_NETWORK_SCAN     "useNetworkScan"
#define BINDER_CONF_SLOT_REPLACE_STRANGE_OPER "replaceStrangeOperatorNames"
#define BINDER_CONF_SLOT_USE_START_STOP_DTMF  "useStartStopDtmf"
#define BINDER_CONF_SLOT_PREFER_LTE_SIGNAL_STRENGTH "preferLteSignalStrength"
#define BINDER_CONF_SLOT_LTE_MODE             "lteNetworkMode"
#define BINDER_CONF_SLOT_UMTS_MODE            "umtsNetworkMode"
#define BINDER_CONF_SLOT_TECHNOLOGIES         "technologies"

/* Defaults */
#define BINDER_DEFAULT_RADIO_INTERFACE        RADIO_INTERFACE_1_2
#define BINDER_DEFAULT_INTERFACE_TYPE         RADIO_INTERFACE_TYPE_HIDL
#define BINDER_DEFAULT_PLUGIN_DEVICE          GBINDER_DEFAULT_HWBINDER
#define BINDER_DEFAULT_PLUGIN_IDENTITY        "radio:radio"
#define BINDER_DEFAULT_PLUGIN_DM_FLAGS        BINDER_DATA_MANAGER_3GLTE_HANDOVER
#define BINDER_DEFAULT_MAX_NON_DATA_MODE      OFONO_RADIO_ACCESS_MODE_UMTS
#define BINDER_DEFAULT_SLOT_PATH_PREFIX       "ril"
#define BINDER_DEFAULT_SLOT_TECHS             OFONO_RADIO_ACCESS_MODE_ALL
#define BINDER_DEFAULT_SLOT_LTE_MODE          RADIO_PREF_NET_LTE_GSM_WCDMA
#define BINDER_DEFAULT_SLOT_UMTS_MODE         RADIO_PREF_NET_GSM_WCDMA_AUTO
#define BINDER_DEFAULT_SLOT_NETWORK_MODE_TIMEOUT_MS (20*1000) /* ms */
#define BINDER_DEFAULT_SLOT_NETWORK_SELECTION_TIMEOUT_MS (100*1000) /* ms */
#define BINDER_DEFAULT_SLOT_FEATURES          BINDER_FEATURE_ALL
#define BINDER_DEFAULT_SLOT_EMPTY_PIN_QUERY   TRUE
#define BINDER_DEFAULT_SLOT_RADIO_POWER_CYCLE FALSE
#define BINDER_DEFAULT_SLOT_CONFIRM_RADIO_POWER_ON FALSE
#define BINDER_DEFAULT_SLOT_QUERY_AVAILABLE_BAND_MODE TRUE
#define BINDER_DEFAULT_SLOT_REPLACE_STRANGE_OPER FALSE
#define BINDER_DEFAULT_SLOT_USE_START_STOP_DTMF FALSE
#define BINDER_DEFAULT_SLOT_FORCE_GSM_WHEN_RADIO_OFF FALSE
#define BINDER_DEFAULT_SLOT_USE_DATA_PROFILES TRUE
#define BINDER_DEFAULT_SLOT_MMS_DATA_PROFILE_ID RADIO_DATA_PROFILE_DEFAULT
#define BINDER_DEFAULT_SLOT_DATA_PROFILE_ID   RADIO_DATA_PROFILE_DEFAULT
#define BINDER_DEFAULT_SLOT_FLAGS             OFONO_SLOT_NO_FLAGS
#define BINDER_DEFAULT_SLOT_CELL_INFO_INTERVAL_SHORT_MS (2000) /* 2 sec */
#define BINDER_DEFAULT_SLOT_CELL_INFO_INTERVAL_LONG_MS  (30000) /* 30 sec */
#define BINDER_DEFAULT_SLOT_REQ_TIMEOUT_MS    0 /* Use library default */
#define BINDER_DEFAULT_SLOT_START_TIMEOUT_MS  (30*1000) /* 30 sec */
#define BINDER_DEFAULT_SLOT_DEVMON            BINDER_DEVMON_ALL
#define BINDER_DEFAULT_SLOT_ALLOW_DATA        BINDER_ALLOW_DATA_ENABLED
#define BINDER_DEFAULT_SLOT_DATA_CALL_RETRY_LIMIT 4
#define BINDER_DEFAULT_SLOT_DATA_CALL_RETRY_DELAY_MS 200 /* ms */
#define BINDER_DEFAULT_SLOT_PREFER_LTE_SIGNAL_STRENGTH TRUE

/* The overall start timeout is the longest slot timeout plus this */
#define BINDER_SLOT_REGISTRATION_TIMEOUT_MS         (10*1000) /* 10 sec */

/* Modem error ids */
#define BINDER_ERROR_ID_DEATH                 "binder-death"
#define BINDER_ERROR_ID_CAPS_SWITCH_ABORTED   "binder-caps-switch-aborted"

enum binder_plugin_client_events {
    CLIENT_EVENT_CONNECTED,
    CLIENT_EVENT_DEATH,
    CLIENT_EVENT_COUNT
};

enum binder_plugin_watch_events {
    WATCH_EVENT_MODEM,
    WATCH_EVENT_COUNT
};

enum binder_slot_events {
    SLOT_EVENT_ENABLED,
    SLOT_EVENT_DATA_ROLE,
    SLOT_EVENT_COUNT
};

typedef enum binder_set_radio_cap_opt {
    BINDER_SET_RADIO_CAP_AUTO,
    BINDER_SET_RADIO_CAP_ENABLED,
    BINDER_SET_RADIO_CAP_DISABLED
} BINDER_SET_RADIO_CAP_OPT;

typedef enum binder_devmon_opt {
    BINDER_DEVMON_NONE = 0x01,
    BINDER_DEVMON_DS = 0x02,
    BINDER_DEVMON_IF = 0x04,
    BINDER_DEVMON_ALL = BINDER_DEVMON_DS | BINDER_DEVMON_IF
} BINDER_DEVMON_OPT;

typedef enum binder_plugin_flags {
    BINDER_PLUGIN_NO_FLAGS = 0x00,
    BINDER_PLUGIN_SEEN_CONFIG_SERVICE = 0x01,
    BINDER_PLUGIN_NEED_CONFIG_SERVICE = 0x02
} BINDER_PLUGIN_FLAGS;

typedef enum binder_slot_flags {
    BINDER_SLOT_NO_FLAGS = 0x00,
} BINDER_SLOT_FLAGS;

typedef struct binder_plugin_identity {
    uid_t uid;
    gid_t gid;
} BinderPluginIdentity;

typedef struct binder_plugin_settings {
    BINDER_DATA_MANAGER_FLAGS dm_flags;
    BINDER_SET_RADIO_CAP_OPT set_radio_cap;
    BinderPluginIdentity identity;
    enum ofono_radio_access_mode non_data_mode;
    RADIO_INTERFACE_TYPE interface_type;
} BinderPluginSettings;

typedef struct binder_api BinderApi;
typedef struct binder_slot_io BinderSlotIo;
typedef struct binder_service BinderService;

typedef struct ofono_slot_driver_data {
    struct ofono_slot_manager* slot_manager;
    const BinderApi* api;
    BINDER_PLUGIN_FLAGS flags;
    GBinderServiceManager* svcmgr;
    GDBusConnection* system_bus;
    RadioConfig* radio_config;
    BinderLogger* radio_config_trace;
    BinderLogger* radio_config_dump;
    BinderDataManager* data_manager;
    BinderRadioCapsManager* caps_manager;
    BinderPluginSettings settings;
    gulong caps_manager_event_id;
    gulong radio_config_watch_id;
    gulong radio_config_death_id;
    guint start_timeout_id;
    char* dev;
    GSList* slots;
} BinderPlugin;

typedef struct binder_slot {
    BINDER_SLOT_FLAGS flags;
    RADIO_INTERFACE version;
    BinderClients clients;
    BinderService* services;
    guint n_services;
    BinderSlotIo* io;
    GHashTable* ext_params;
    BinderExtPlugin* ext_plugin;
    BinderExtSlot* ext_slot;
    BinderPlugin* plugin;
    BinderDevmon* devmon;
    BinderModem* modem;
    BinderSimSettings* sim_settings;
    BinderSlotConfig config;
    BinderDataOptions data_opt;
    struct ofono_slot* handle;
    struct ofono_watch* watch;
    enum ofono_slot_flags slot_flags;
    gulong watch_event_id[WATCH_EVENT_COUNT];
    gulong slot_event_id[SLOT_EVENT_COUNT];
    char* name;
    char* path;
    char* imei;
    char* imeisv;
    int req_timeout_ms; /* Request timeout, in milliseconds */
    guint start_timeout_ms;
    guint start_timeout_id;
    RadioRequest* imei_req;
} BinderSlot;

struct binder_slot_io {
    struct ofono_cell_info* cell_info;
    BinderDevmonIo* devmon_io;
    BinderData* data;
    BinderNetwork* network;
    BinderRadio* radio;
    BinderRadioCaps* caps;
    BinderRadioCapsRequest* caps_req;
    BinderSimCard* sim_card;
    RadioRequest* caps_check_req;
    gulong modem_radio_state_changed_id;
    gulong sim_card_state_changed_id;
    gboolean received_sim_status;
};

typedef struct binder_service_type {
    const char* name;
    const char* iface;
    RADIO_AIDL_INTERFACE aidl_interface;
    gboolean required;
} BinderServiceType;

struct binder_service {
    const BinderServiceType* type;
    BinderSlot* slot;
    RadioInstance* instance;
    RadioClient* client;
    BinderLogger* log_trace;
    BinderLogger* log_dump;
    gulong client_event_id[CLIENT_EVENT_COUNT];
    gulong watch_id;
    char* watch_name;
    char* fqname;
};

struct binder_api {
    const char* name;
    BinderReadStringArg read_string_arg;
    RADIO_REQ modem_get_device_identity_req;
    RADIO_IND modem_radio_state_changed_ind;
    const char* radio_config_watch_name;
    RADIO_CONFIG_INTERFACE radio_config_interface;
};

typedef struct binder_plugin_module {
    void (*init)(void);
    void (*cleanup)(void);
} BinderPluginModule;

static const BinderPluginModule binder_plugin_modules[] = {
    { binder_call_barring_init, binder_call_barring_cleanup },
    { binder_call_forwarding_init, binder_call_forwarding_cleanup },
    { binder_call_settings_init, binder_call_settings_cleanup },
    { binder_call_volume_init, binder_call_volume_cleanup },
    { binder_cbs_init, binder_cbs_cleanup },
    { binder_devinfo_init, binder_devinfo_cleanup },
    { binder_gprs_context_init, binder_gprs_context_cleanup },
    { binder_gprs_init, binder_gprs_cleanup },
    { binder_ims_init, binder_ims_cleanup },
    { binder_modem_init, binder_modem_cleanup },
    { binder_netreg_init, binder_netreg_cleanup },
    { binder_radio_settings_init, binder_radio_settings_cleanup },
    { binder_sim_init, binder_sim_cleanup },
    { binder_sms_init, binder_sms_cleanup },
    { binder_stk_init, binder_stk_cleanup },
    { binder_ussd_init, binder_ussd_cleanup },
    { binder_voicecall_init, binder_voicecall_cleanup }
};

GLOG_MODULE_DEFINE("binderplugin");

static const BinderApi binder_api_hidl = {
    "hidl",
    binder_read_string_arg_hidl,
    RADIO_REQ_GET_DEVICE_IDENTITY,
    RADIO_IND_RADIO_STATE_CHANGED,
    RADIO_CONFIG_1_1,
    RADIO_CONFIG_INTERFACE_1_1
};

static const BinderApi binder_api_aidl = {
    "aidl",
    binder_read_string_arg_aidl,
    RADIO_MODEM_REQ_GET_DEVICE_IDENTITY,
    RADIO_MODEM_IND_RADIO_STATE_CHANGED,
    RADIO_CONFIG_AIDL_FQNAME,
    RADIO_CONFIG_INTERFACE_NONE
};

typedef
void
(*BinderPluginSlotFunc)(
    BinderSlot* slot);

typedef
void
(*BinderSlotParamFunc)(
    BinderSlot* slot,
    void* param);

typedef
void
(*BinderServiceFunc)(
    BinderService* service);

static
void
binder_service_connect(
    BinderService* service);

static
void
binder_service_disconnect(
    BinderService* service);

static
void
binder_slot_check(
    BinderSlot* slot);

static
void
binder_slot_free(
    BinderSlot* slot);

/* Call an optional data-aware extension constructor without adding an
 * exported symbol to libofonobinderpluginext.so. Its first reserved class
 * slot is used for this callback; older extensions leave it NULL. */
static BinderExtSlot*
binder_plugin_new_ext_slot_with_data(
    BinderExtPlugin* plugin,
    RadioInstance* radio,
    GHashTable* params,
    gpointer data)
{
    if (G_LIKELY(plugin)) {
        BinderExtPluginClass* klass = G_TYPE_INSTANCE_GET_CLASS(plugin,
            BINDER_EXT_TYPE_PLUGIN, BinderExtPluginClass);

        if (klass->new_slot_with_data) {
            return klass->new_slot_with_data(plugin, radio, params, data);
        }
        return binder_ext_slot_new(plugin, radio, params);
    }
    return NULL;
}

static
void
binder_slot_shutdown(
    BinderSlot* slot,
    gboolean kill_io);

static
void
binder_plugin_manager_started(
    BinderPlugin* plugin);

static
void
binder_logger_trace_notify(
    struct ofono_debug_desc* desc);

static
void
binder_logger_dump_notify(
    struct ofono_debug_desc* desc);

static struct ofono_debug_desc binder_logger_trace OFONO_DEBUG_ATTR = {
    .name = "binder_trace",
    .flags = OFONO_DEBUG_FLAG_DEFAULT | OFONO_DEBUG_FLAG_HIDE_NAME,
    .notify = binder_logger_trace_notify
};

static struct ofono_debug_desc binder_logger_dump OFONO_DEBUG_ATTR = {
    .name = "binder_dump",
    .flags = OFONO_DEBUG_FLAG_DEFAULT | OFONO_DEBUG_FLAG_HIDE_NAME,
    .notify = binder_logger_dump_notify
};

static inline gboolean binder_plugin_multisim(BinderPlugin* plugin)
    { return plugin->slots && plugin->slots->next; }

static
void
binder_radio_config_trace_update(
    BinderPlugin* plugin)
{
    if (plugin) {
        if (plugin->radio_config &&
           (binder_logger_trace.flags & OFONO_DEBUG_FLAG_PRINT)) {
            if (!plugin->radio_config_trace) {
                plugin->radio_config_trace =
                    binder_logger_new_config_trace(plugin->radio_config);
            }
        } else if (plugin->radio_config_trace) {
            binder_logger_free(plugin->radio_config_trace);
            plugin->radio_config_trace = NULL;
        }
    }
}

static
void
binder_radio_config_dump_update(
    BinderPlugin* plugin)
{
    if (plugin) {
        if (plugin->radio_config &&
           (binder_logger_dump.flags & OFONO_DEBUG_FLAG_PRINT)) {
            if (!plugin->radio_config_dump) {
                plugin->radio_config_dump =
                    binder_logger_new_config_dump(plugin->radio_config);
            }
        } else if (plugin->radio_config_dump) {
            binder_logger_free(plugin->radio_config_dump);
            plugin->radio_config_dump = NULL;
        }
    }
}

static
void
binder_plugin_foreach_slot_param(
    BinderPlugin* plugin,
    BinderSlotParamFunc fn,
    void* param)
{
    if (plugin) {
        GSList* l = plugin->slots;

        while (l) {
            GSList* next = l->next;

            fn((BinderSlot*)l->data, param);
            l = next;
        }
    }
}

static
void
binder_plugin_foreach_slot(
    BinderPlugin* plugin,
    BinderPluginSlotFunc fn)
{
    if (plugin) {
        GSList* l = plugin->slots;

        while (l) {
            GSList* next = l->next;

            fn((BinderSlot*)l->data);
            l = next;
        }
    }
}

static
void
binder_slot_foreach_service(
    BinderSlot* slot,
    BinderServiceFunc fn)
{
    guint i;

    for (i = 0; i < slot->n_services; i++) {
        fn(slot->services + i);
    }
}

static
void
binder_plugin_foreach_service(
    BinderPlugin* plugin,
    BinderServiceFunc fn)
{
    binder_plugin_foreach_slot_param(plugin, (BinderSlotParamFunc)
        binder_slot_foreach_service, fn);
}

static
void
binder_service_update_dump_logger(
    BinderService* service)
{
    if (service->instance &&
       (binder_logger_dump.flags & OFONO_DEBUG_FLAG_PRINT)) {
        if (!service->log_dump) {
            service->log_dump =
                binder_logger_new_radio_dump(service->instance,
                    service->slot->name);
        }
    } else if (service->log_dump) {
        binder_logger_free(service->log_dump);
        service->log_dump = NULL;
    }
}

static
void
binder_service_update_trace_logger(
    BinderService* service)
{
    if (service->instance &&
       (binder_logger_trace.flags & OFONO_DEBUG_FLAG_PRINT)) {
        if (!service->log_trace) {
            service->log_trace =
                binder_logger_new_radio_trace(service->instance,
                    service->slot->name);
        }
    } else if (service->log_trace) {
        binder_logger_free(service->log_trace);
        service->log_trace = NULL;
    }
}

static
void
binder_service_update_logger(
    BinderService* service)
{
    binder_service_update_dump_logger(service);
    binder_service_update_trace_logger(service);
}

static
void
binder_plugin_check(
    BinderPlugin* plugin)
{
    if (plugin->start_timeout_id) {
        GSList* l;

        for (l = plugin->slots; l; l = l->next) {
            BinderSlot* slot = l->data;

            if (!slot->handle) {
                break;
            }
        }

        if (!l) {
            DBG("Startup done!");
            g_source_remove(plugin->start_timeout_id);
            /* id is zeroed by binder_plugin_manager_start_done */
            GASSERT(!plugin->start_timeout_id);
            binder_plugin_manager_started(plugin);
        }
    }
}

/*
 * It seems to be necessary to kick (with RADIO_REQ_SET_RADIO_POWER)
 * the modems with power on after one of the modems has been powered
 * off. Which (depending on the device) may actually turn on the modems
 * which are supposed to be powered off but it's better than powering
 * off the modems which are supposed to be on.
 */
static
void
binder_slot_power_check(
    BinderSlot* slot)
{
    if (slot->io) {
        binder_radio_confirm_power_on(slot->io->radio);
    }
}

static
void
binder_plugin_radio_state_changed(
    RadioClient* client,
    RADIO_IND code,
    const GBinderReader* args,
    gpointer user_data)
{
    gint32 rs;

    /*
     * IRadioIndication.hal:
     * oneway radioStateChanged(RadioIndicationType type,
     *     RadioState radioState);
     *
     * IRadioModemIndication.aidl:
     * void radioStateChanged(in RadioIndicationType type,
     *     in RadioState radioState);
     */
    if (binder_read_int32(args, &rs) && rs == RADIO_STATE_OFF) {
        BinderSlot* slot = user_data;

        DBG("power off for slot %u", slot->config.slot);
        binder_plugin_foreach_slot(slot->plugin, binder_slot_power_check);
    }
}

static
void
binder_slot_handle_error(
    BinderSlot* slot,
    const char* message)
{
    ofono_error("%s %s", slot->name, message);
    ofono_slot_error(slot->handle, BINDER_ERROR_ID_DEATH, message);
    binder_slot_shutdown(slot, TRUE);

    DBG("%s retrying", slot->name);
    binder_slot_check(slot);
}

static
void
binder_plugin_caps_switch_aborted(
    BinderRadioCapsManager* mgr,
    void* user_data)
{
    BinderPlugin* plugin = user_data;

    DBG("radio caps switch aborted");
    ofono_slot_manager_error(plugin->slot_manager,
        BINDER_ERROR_ID_CAPS_SWITCH_ABORTED,
        "Capability switch transaction aborted");
}

static
void
binder_plugin_drop_radio_config(
    BinderPlugin* plugin)
{
    binder_data_manager_set_radio_config(plugin->data_manager, NULL);
    binder_logger_free(plugin->radio_config_trace);
    binder_logger_free(plugin->radio_config_dump);
    radio_config_remove_handler(plugin->radio_config,
        plugin->radio_config_death_id);
    radio_config_unref(plugin->radio_config);
    plugin->radio_config_death_id = 0;
    plugin->radio_config_trace = NULL;
    plugin->radio_config_dump = NULL;
    plugin->radio_config = NULL;
}

static
void
binder_plugin_config_client_died(
    RadioConfig* config,
    gpointer user_data)
{
    DBG("");
    binder_plugin_drop_radio_config((BinderPlugin*)user_data);
}

static
void
binder_plugin_check_config_client(
    BinderPlugin* plugin)
{
    if (!plugin->radio_config) {
        plugin->radio_config =
            radio_config_new_with_version_and_interface_type
                (plugin->api->radio_config_interface,
                 plugin->settings.interface_type);

        if (plugin->radio_config) {
            /* Once we have seen it, we need it */
            plugin->flags |= (BINDER_PLUGIN_SEEN_CONFIG_SERVICE |
                              BINDER_PLUGIN_NEED_CONFIG_SERVICE);
            binder_radio_config_trace_update(plugin);
            binder_radio_config_dump_update(plugin);
            plugin->radio_config_death_id =
                radio_config_add_death_handler(plugin->radio_config,
                    binder_plugin_config_client_died, plugin);
            if (plugin->data_manager) {
                /* Pass new RadioConfig to BinderDataManager */
                binder_data_manager_set_radio_config(plugin->data_manager,
                    plugin->radio_config);
            } else {
                const BinderPluginSettings* ps = &plugin->settings;

                plugin->data_manager = binder_data_manager_new(plugin->
                    radio_config, ps->dm_flags, ps->non_data_mode);
            }

            binder_plugin_foreach_slot(plugin, binder_slot_check);
        }
    }
}

static
void
binder_plugin_config_registration_proc(
    GBinderServiceManager* sm,
    const char* name,
    void* plugin)
{
    DBG("%s is there", name);
    binder_plugin_check_config_client((BinderPlugin*)plugin);
}

/*==========================================================================*
 * BinderService
 *==========================================================================*/

static
void
binder_service_connected_cb(
    RadioClient* client,
    void* user_data)
{
    BinderService* service = user_data;

    radio_client_remove_handlers(client, service->client_event_id +
        CLIENT_EVENT_CONNECTED, 1); /* Zeros the id */
    binder_slot_check(service->slot);
}

static
void
binder_service_died_cb(
    RadioClient* client,
    void* user_data)
{
    BinderService* service = user_data;

    binder_service_disconnect(service);
    binder_slot_handle_error(service->slot, "binder service died");
}

static
void
binder_service_init(
    BinderService* service,
    BinderSlot* slot,
    const BinderServiceType* type)
{
    service->slot = slot;
    service->type = type;

    if (type->aidl_interface == RADIO_AIDL_INTERFACE_NONE) {
        /* HIDL */
        service->fqname = g_strconcat(service->watch_name =
            g_strdup(type->iface), "/", slot->name, NULL);
    } else {
        /* AIDL */
        service->fqname = g_strdup(service->watch_name =
            g_strconcat(type->iface, "/", slot->name, NULL));
    }
}

static
void
binder_service_update_enabled(
    BinderService* service)
{
    struct ofono_slot* ofono_slot = service->slot->handle;

    binder_slot_check(service->slot);
    radio_instance_set_enabled(service->instance,
        ofono_slot && ofono_slot->enabled);
}

static
void
binder_service_registration_cb(
    GBinderServiceManager* sm,
    const char* name,
    void* user_data)
{
    BinderService* service = user_data;

    DBG("%s is there", name);
    binder_service_connect(service);
    binder_slot_check(service->slot);
}

static
void
binder_service_start(
    BinderService* service)
{
    BinderSlot* slot = service->slot;
    GBinderServiceManager* sm = slot->plugin->svcmgr;

    GASSERT(!service->watch_id);
    service->watch_id = gbinder_servicemanager_add_registration_handler(sm,
        service->watch_name, binder_service_registration_cb, service);
}

static
void
binder_service_connect(
    BinderService* service)
{
    BinderSlot* slot = service->slot;

    if (!service->instance) {
        GBinderServiceManager* sm = slot->plugin->svcmgr;
        const char* dev = gbinder_servicemanager_device(sm);

        service->instance =
            radio_instance_new_with_modem_slot_version_and_interface(dev,
                slot->name, slot->path, slot->config.slot, slot->version,
                service->type->aidl_interface);
        binder_service_update_logger(service);
    }

    if (!service->client) {
        DBG("Bringing up %s %s", slot->name, service->type->name);
        service->client = radio_client_new(service->instance);
        if (service->client) {
            radio_client_set_default_timeout(service->client,
                slot->req_timeout_ms);

            if (!radio_client_connected(service->client)) {
                service->client_event_id[CLIENT_EVENT_CONNECTED] =
                    radio_client_add_connected_handler(service->client,
                        binder_service_connected_cb, service);
            }

            service->client_event_id[CLIENT_EVENT_DEATH] =
                radio_client_add_death_handler(service->client,
                    binder_service_died_cb, service);
        }
    }
}

static
void
binder_service_disconnect(
    BinderService* service)
{
    if (service->client) {
        if (radio_client_dead(service->client)) {
            DBG("%s %s is has died", service->slot->name,
                service->type->name);
        } else {
            DBG("Shutting down %s %s", service->slot->name,
                service->type->name);
        }
        radio_client_remove_all_handlers(service->client,
            service->client_event_id);
        radio_client_unref(service->client);
        service->client = NULL;
    }
    if (service->instance) {
        radio_instance_unref(service->instance);
        service->instance = NULL;
    }
    binder_service_update_logger(service);
}

static
void
binder_service_destroy(
    BinderService* service,
    GBinderServiceManager* sm)
{
    binder_service_disconnect(service);
    gbinder_servicemanager_remove_handler(sm, service->watch_id);
    g_free(service->watch_name);
    g_free(service->fqname);
}

/*==========================================================================*
 * BinderSlot
 *==========================================================================*/

static
BinderService*
binder_slot_find_service(
    BinderSlot* slot,
    RADIO_AIDL_INTERFACE aidl_interface)
{
    guint i;

    for (i = 0; i < slot->n_services; i++) {
        BinderService* service = slot->services + i;
        const RADIO_AIDL_INTERFACE ai = service->type->aidl_interface;

        /* RADIO_AIDL_INTERFACE_NONE is HIDL and matches anything */
        if (ai == RADIO_AIDL_INTERFACE_NONE || ai == aidl_interface) {
            return service;
        }
    }
    return NULL;
}

static
RadioClient*
binder_slot_find_connected_client(
    BinderSlot* slot,
    RADIO_AIDL_INTERFACE aidl_interface)
{
    BinderService* service = binder_slot_find_service(slot, aidl_interface);

    return (service && radio_client_connected(service->client)) ?
        service->client : NULL;
}

static
void
binder_slot_publish_clients(
    BinderSlot* slot)
{
    /* Fill in BinderServices */
    #define BINDER_CLIENT(TYPE,type,required) \
    slot->clients.type##_client = \
    binder_slot_find_connected_client(slot, RADIO_##TYPE##_INTERFACE);
    BINDER_FOREACH_CLIENT(BINDER_CLIENT)
    #undef BINDER_CLIENT
}

static
gboolean
binder_slot_all_clients_connected(
    BinderSlot* slot)
{
    if (slot->n_services > 0) {
        uint i;

        for (i = 0; i < slot->n_services; i++) {
            const BinderService* service = slot->services + i;

            if (!radio_client_connected(service->client) &&
                service->type->required) {
                return FALSE;
            }
        }
    }
    return TRUE;
}

static
void
binder_slot_device_identity_cb(
    RadioRequest* req,
    RADIO_TX_STATUS status,
    RADIO_RESP resp,
    RADIO_ERROR error,
    const GBinderReader* args,
    gpointer user_data)
{
    BinderSlot* slot = user_data;

    GASSERT(slot->imei_req == req);
    radio_request_unref(slot->imei_req);
    slot->imei_req = NULL;

    if (status != RADIO_TX_STATUS_OK) {
        DBG("%s getDeviceIdentity tx failed", slot->name);
    } else if (error != RADIO_ERROR_NONE) {
        ofono_error("getDeviceIdentity error %s",
            binder_radio_error_string(error));
    } else {
        const BinderApi* api = slot->plugin->api;
        GBinderReader reader;
        char* tmp_imei;
        char* tmp_imeisv;
        const char* imei;
        const char* imeisv;

        /*
         * IRadioResponse.hal:
         * oneway getDeviceIdentityResponse(RadioResponseInfo info,
         *     string imei, string imeisv, string esn, string meid);
         *
         * IRadioModemResponse.aidl:
         * void getDeviceIdentityResponse(in RadioResponseInfo info,
         *     in String imei, in String imeisv, in String esn, in String meid);
         */
        gbinder_reader_copy(&reader, args);
        imei = api->read_string_arg(&reader, &tmp_imei);
        imeisv = api->read_string_arg(&reader, &tmp_imeisv);

        /*
         * slot->imei should be either NULL (when we get connected
         * to the radio service the very first time) or match the
         * already known IMEI (if radio service has crashed and we
         * have reconnected)
         */
        DBG("%s %s %s", slot->name, imei, imeisv);
        if (slot->imei && imei && strcmp(slot->imei, imei)) {
            ofono_warn("IMEI has changed \"%s\" -> \"%s\"", slot->imei, imei);
        }

        /* We assume that IMEI never changes */
        if (!slot->imei) {
            slot->imei = imei ? g_strdup(imei) :
                g_strdup_printf("%d", slot->config.slot);
        }

        if (!slot->imeisv) {
            slot->imeisv = g_strdup(imeisv ? imeisv : "");
        }

        g_free(tmp_imei);
        g_free(tmp_imeisv);
    }

    binder_slot_check(slot);
}

static
void
binder_slot_get_device_identity(
    BinderSlot* slot,
    gboolean blocking,
    int retries)
{
    /*
     * IRadio.hal:
     * oneway getDeviceIdentity(int32_t serial);
     *
     * IRadioModem.aidl:
     * void getDeviceIdentity(in int serial);
     */
    RadioRequest* req = radio_request_new(slot->clients.modem_client,
        slot->plugin->api->modem_get_device_identity_req, NULL,
        binder_slot_device_identity_cb, NULL, slot);

    radio_request_set_blocking(req, TRUE);
    radio_request_set_retry(req, BINDER_RETRY_MS, retries);

    DBG("%s requesting IMEI", slot->name);
    radio_request_drop(slot->imei_req);
    if (!(slot->imei_req = radio_request_try_submit(req))) {
        ofono_error("Failed to submit getDeviceIdentity for %s", slot->name);
    }
}

static
enum ofono_slot_sim_presence
binder_slot_sim_presence(
    BinderSlot* slot)
{
    BinderSlotIo* io = slot->io;

    if (io) {
        const BinderSimCardStatus* status = io->sim_card->status;

        if (status) {
            switch (status->card_state) {
            case RADIO_CARD_STATE_ABSENT:
                return OFONO_SLOT_SIM_ABSENT;
            case RADIO_CARD_STATE_PRESENT:
                return OFONO_SLOT_SIM_PRESENT;
            case RADIO_CARD_STATE_ERROR:
            case RADIO_CARD_STATE_RESTRICTED:
                break;
            }
        }
    }

    return OFONO_SLOT_SIM_UNKNOWN;
}

static
void
binder_slot_sim_state_changed(
    BinderSimCard* card,
    void* data)
{
    BinderSlot* slot = data;
    BinderSlotIo* io = slot->io;
    enum ofono_slot_sim_presence presence = binder_slot_sim_presence(slot);

    if (card->status) {
        switch (presence) {
        case OFONO_SLOT_SIM_PRESENT:
            DBG("SIM found in slot %u", slot->config.slot);
            break;
        case OFONO_SLOT_SIM_ABSENT:
            DBG("No SIM in slot %u", slot->config.slot);
            break;
        default:
            break;
        }

        if (!io->received_sim_status && !slot->imei) {
            /*
             * We have received the SIM status but haven't yet got IMEI
             * from the modem. Some modems behave this way if they don't
             * have their IMEI initialized yet. Cancel the current request
             * (which probably had unlimited number of retries) and give a
             * few more tries (this time, limited number).
             *
             * Some adaptations fail RADIO_REQ_GET_DEVICE_IDENTITY until
             * the modem has been properly initialized.
             */
            DBG("giving slot %u last chance", slot->config.slot);
            binder_slot_get_device_identity(slot, FALSE,
                BINDER_GET_DEVICE_IDENTITY_RETRIES_LAST);
        }
        io->received_sim_status = TRUE;
    }

    ofono_slot_set_sim_presence(slot->handle, presence);
}

static
void
binder_slot_io_set_data_role(
    BinderSlotIo* io,
    enum ofono_slot_data_role role,
    enum ofono_radio_access_mode techs)
{
    binder_data_allow(io->data, role);
    binder_radio_caps_request_free(io->caps_req);
    if (role == OFONO_SLOT_DATA_NONE) {
        io->caps_req = NULL;
    } else {
        /* Full speed connectivity isn't required for MMS. */
        io->caps_req = binder_radio_caps_request_new(io->caps,
            (role == OFONO_SLOT_DATA_MMS) ? OFONO_RADIO_ACCESS_MODE_GSM :
            techs, role);
    }
}

static
void
binder_slot_radio_caps_cb(
    const RadioCapability* cap,
    void *user_data)
{
    BinderSlot* slot = user_data;
    BinderSlotIo* io = slot->io;

    DBG("radio caps %s", cap ? "ok" : "NOT supported");
    radio_request_drop(io->caps_check_req);
    io->caps_check_req = NULL;

    if (cap) {
        BinderPlugin* plugin = slot->plugin;

        if (!plugin->caps_manager) {
            plugin->caps_manager =
                binder_radio_caps_manager_new(plugin->data_manager);
            plugin->caps_manager_event_id =
                binder_radio_caps_manager_add_tx_aborted_handler
                    (plugin->caps_manager, binder_plugin_caps_switch_aborted,
                        plugin);
        }

        io->caps = binder_radio_caps_new(plugin->caps_manager, slot->name,
            slot->clients.modem_client, slot->watch, io->data, io->radio,
            io->sim_card, slot->sim_settings, &slot->config, cap);
        binder_network_set_radio_caps(io->network, io->caps);
        binder_slot_io_set_data_role(slot->io, slot->handle->data_role,
            slot->sim_settings->techs);
    }
}

static
void
binder_slot_data_role_changed(
    struct ofono_slot* ofono_slot,
    enum ofono_slot_property property,
    void* user_data)
{
    BinderSlot* slot = user_data;

    if (slot->io) {
        binder_slot_io_set_data_role(slot->io, ofono_slot->data_role,
            slot->sim_settings->techs);
    }
}

static
void
binder_slot_enabled_changed(
    struct ofono_slot* ofono_slot,
    enum ofono_slot_property property,
    void* slot)
{
    binder_slot_foreach_service((BinderSlot*)slot,
        binder_service_update_enabled);
}

static
struct ofono_slot*
binder_slot_register(
    BinderSlot* slot)
{
    /* Register this slot with the sailfish manager plugin */
    DBG("registering slot %s", slot->path);
    slot->handle = ofono_slot_add(slot->plugin->slot_manager,
        slot->path, slot->config.techs, slot->imei, slot->imeisv,
        OFONO_SLOT_SIM_UNKNOWN, slot->slot_flags);

    if (slot->handle) {
        /* We have made it before the slot timeout has expired */
        gutil_source_clear(&slot->start_timeout_id);

        slot->slot_event_id[SLOT_EVENT_DATA_ROLE] =
            ofono_slot_add_property_handler(slot->handle,
                OFONO_SLOT_PROPERTY_DATA_ROLE,
                binder_slot_data_role_changed, slot);
        slot->slot_event_id[SLOT_EVENT_ENABLED] =
            ofono_slot_add_property_handler(slot->handle,
                OFONO_SLOT_PROPERTY_ENABLED,
                binder_slot_enabled_changed, slot);

        /* Sync the current state */
        binder_slot_foreach_service(slot, binder_service_update_enabled);
    }
    return slot->handle;
}

static
BinderSlotIo*
binder_slot_create_io(
    BinderSlot* slot)
{
    BinderPlugin* plugin = slot->plugin;
    BinderClients* clients = &slot->clients;
    BinderSlotIo* io = g_new0(BinderSlotIo, 1);
    const BinderApi* api = plugin->api;

    io->radio = binder_radio_new(clients->modem_client, slot->name);

    /* Register RADIO_STATE_CHANGED handler only if we need one */
    if (slot->config.confirm_radio_power_on) {
        io->modem_radio_state_changed_id =
            radio_client_add_indication_handler(clients->modem_client,
                api->modem_radio_state_changed_ind,
                binder_plugin_radio_state_changed, slot);
    }

    /*
     * BinderSimCard is expected to perform getIccCardStatus()
     * asynchronously and report back when request has completed:
     */
    io->sim_card = binder_sim_card_new(clients->sim_client, slot->config.slot);
    io->sim_card_state_changed_id =
        binder_sim_card_add_state_changed_handler(io->sim_card,
            binder_slot_sim_state_changed, slot);

    io->network = binder_network_new(slot->path, clients, slot->name,
        io->radio, io->sim_card, slot->sim_settings, &slot->config);

    io->data = binder_data_new(plugin->data_manager, clients, slot->name,
        io->radio, io->network, &slot->data_opt, &slot->config, slot->handle);

    io->cell_info = binder_cell_info_new(clients->network_client,
        slot->name, io->radio, io->network, io->sim_card);
    ofono_slot_set_cell_info(slot->handle, io->cell_info);

    if (binder_plugin_multisim(plugin)) {
        const BinderPluginSettings* ps = &plugin->settings;

        if (ps->set_radio_cap == BINDER_SET_RADIO_CAP_ENABLED ||
            ps->set_radio_cap == BINDER_SET_RADIO_CAP_AUTO) {
            /* Check if the device really supports radio caps management */
            io->caps_check_req = binder_radio_caps_check(
                clients->modem_client, binder_slot_radio_caps_cb, slot);
        }
    }

    if (slot->devmon) {
        io->devmon_io = binder_devmon_start_io(slot->devmon, &slot->clients,
            slot->handle);
    }

    return slot->io = io;
}

static
void
binder_slot_check(
    BinderSlot* slot)
{
    BinderPlugin* plugin = slot->plugin;
    const gboolean connected = binder_slot_all_clients_connected(slot) &&
        (plugin->radio_config || !(plugin->flags &
            BINDER_PLUGIN_NEED_CONFIG_SERVICE));

    binder_slot_publish_clients(slot);

    /* IMEI related logic */
    if (slot->imei) {
        if (!slot->handle) {
            binder_slot_register(slot);
        }
    } else if (connected) {
        if (!slot->imei_req) {
            /*
             * Ofono modem gets registered after getDeviceIdentity()
             * call successfully completes. By the time ofono starts,
             * modem may not be completely functional. Waiting until
             * it responds to getDeviceIdentity() and retrying the
             * request on failure (hopefully) gives modem and/or
             * adaptation enough time to finish whatever is happening
             * during initialization.
             */
            binder_slot_get_device_identity(slot, TRUE, -1);
        }
    } else if (slot->imei_req) {
        radio_request_drop(slot->imei_req);
        slot->imei_req = NULL;
    }

    if (connected && slot->handle) {
        BinderSlotIo* io = slot->io;

        if (!plugin->data_manager) {
            const BinderPluginSettings* ps = &plugin->settings;

            /*
             * Create the fallback data manager (required by BinderData).
             * If we get here, plugin->radio_config would typically be
             * null, otherwise the data manager would've been created
             * by binder_plugin_check_config_client
             */
            plugin->data_manager = binder_data_manager_new(plugin->
                radio_config, ps->dm_flags, ps->non_data_mode);
        }

        if (!io) {
            io = binder_slot_create_io(slot);
            binder_data_manager_check_data(plugin->data_manager);
        }

        if (!slot->ext_slot) {
            /*
             * Unfortunately extension API requires passing RadioInstance to
             * the extension. It was done before the single IRadio interface
             * was split into multiple AIDL interfaces. And now it's unclear
             * which instance to pass to the extension... Hopefully, the
             * extention wouldn't need anything from the RadioInstance
             * other than the binder device and the slot number.
             */
            slot->ext_slot = binder_plugin_new_ext_slot_with_data(slot->ext_plugin,
                binder_slot_find_service(slot, RADIO_MODEM_INTERFACE)->
                instance, slot->ext_params, io->data);
        }

        if (!slot->handle->enabled) {
            binder_slot_shutdown(slot, FALSE);
        } else if (!slot->modem) {
            BinderModem* modem;

            DBG("%s registering modem", slot->name);
            modem = binder_modem_create(&slot->clients, slot->name,
                slot->path, slot->imei, slot->imeisv, &slot->config,
                slot->ext_slot, io->radio, io->network, io->sim_card,
                io->data, slot->sim_settings, io->cell_info);

            if (modem) {
                slot->modem = modem;
            } else {
                binder_slot_shutdown(slot, TRUE);
            }
        }
    }

    binder_plugin_check(slot->plugin);
}

static
void
binder_slot_shutdown(
    BinderSlot* slot,
    gboolean kill_io)
{
    if (slot->modem) {
        DBG("%s unregistering modem", slot->name);
        ofono_modem_remove(slot->modem->ofono);

        /*
         * The above call is expected to result in
         * binder_plugin_slot_modem_changed getting
         * called which will set slot->modem to NULL.
         */
        GASSERT(!slot->modem);
    }

    if (kill_io) {
        /* Shut down extension slots before tearing down io->data and
         * disconnecting RadioClients, matching LIFO reverse of creation. */
        binder_ext_slot_drop(slot->ext_slot);
        slot->ext_slot = NULL;

        if (slot->io) {
            BinderSlotIo* io = slot->io;

            slot->io = NULL;

            ofono_slot_set_cell_info(slot->handle, NULL);
            binder_network_set_radio_caps(io->network, NULL);
            binder_data_allow(io->data, OFONO_SLOT_DATA_NONE);
            binder_sim_card_remove_handler(io->sim_card,
                io->sim_card_state_changed_id);
            radio_client_remove_handler(slot->clients.modem_client,
                io->modem_radio_state_changed_id);

            binder_devmon_io_free(io->devmon_io);
            ofono_cell_info_unref(io->cell_info);
            binder_radio_caps_request_free(io->caps_req);
            binder_radio_caps_drop(io->caps);
            binder_data_unref(io->data);
            binder_radio_unref(io->radio);
            binder_network_unref(io->network);
            binder_sim_card_unref(io->sim_card);
            radio_request_drop(io->caps_check_req);
            g_free(io);
        }

        if (slot->imei_req) {
            radio_request_drop(slot->imei_req);
            slot->imei_req = NULL;
        }

        binder_slot_foreach_service(slot, binder_service_disconnect);

        /* BinderClients contains pointers, not refs. Just zero it */
        memset(&slot->clients, 0, sizeof(slot->clients));
    }
}

static
gboolean
binder_slot_start_timeout(
    gpointer user_data)
{
    BinderSlot* slot = user_data;
    BinderPlugin* plugin = slot->plugin;

    DBG("%s", slot->name);
    slot->start_timeout_id = 0;

    /*
     * This timer gets cancelled as soon as all clients are connected.
     * If we are here then we have failed to connect. Remove ourselves
     * from slot list.
     */
    GASSERT(!slot->handle);
    plugin->slots = g_slist_remove(plugin->slots, slot);
    binder_slot_free(slot);
    binder_plugin_check(plugin);
    return G_SOURCE_REMOVE;
}

static
void
binder_slot_start(
    BinderSlot* slot)
{
    /* Start timeout for this slot */
    slot->start_timeout_id = g_timeout_add(slot->start_timeout_ms,
        binder_slot_start_timeout, slot);
    binder_slot_foreach_service(slot, binder_service_start);
    binder_slot_check(slot);
}

static
void
binder_slot_free(
    BinderSlot* slot)
{
    BinderPlugin* plugin = slot->plugin;
    GBinderServiceManager* sm = plugin->svcmgr;

    guint i;

    DBG("%s", slot->name);
    binder_slot_shutdown(slot, TRUE);
    binder_ext_plugin_unref(slot->ext_plugin);
    plugin->slots = g_slist_remove(plugin->slots, slot);
    ofono_watch_remove_all_handlers(slot->watch, slot->watch_event_id);
    ofono_watch_unref(slot->watch);
    ofono_slot_remove_all_handlers(slot->handle, slot->slot_event_id);
    ofono_slot_unref(slot->handle);
    for (i = 0; i < slot->n_services; i++) {
        binder_service_destroy(slot->services + i, sm);
    }
    g_free(slot->services);
    binder_devmon_free(slot->devmon);
    binder_sim_settings_unref(slot->sim_settings);
    gutil_ints_unref(slot->config.local_hangup_reasons);
    gutil_ints_unref(slot->config.remote_hangup_reasons);
    gutil_source_clear(&slot->start_timeout_id);
    if (slot->ext_params) {
        g_hash_table_unref(slot->ext_params);
    }
    g_free(slot->name);
    g_free(slot->path);
    g_free(slot->imei);
    g_free(slot->imeisv);
    g_free(slot);
}

/*==========================================================================*
 * BinderPlugin
 *==========================================================================*/

static
void
binder_plugin_drop_orphan_slots(
    BinderPlugin* plugin)
{
    GSList* l = plugin->slots;

    while (l) {
        GSList* next = l->next;
        BinderSlot* slot = l->data;

        if (!slot->handle) {
            plugin->slots = g_slist_delete_link(plugin->slots, l);
            binder_slot_free(slot);
        }
        l = next;
    }
}

static
void
binder_plugin_manager_start_done(
    gpointer user_data)
{
    BinderPlugin* plugin = user_data;

    DBG("");
    if (plugin->start_timeout_id) {
        /* Startup was cancelled */
        plugin->start_timeout_id = 0;
        binder_plugin_drop_orphan_slots(plugin);
    }
}

static
void
binder_plugin_slot_pick_shortest_timeout_cb(
    BinderSlot* slot,
    void* param)
{
    guint* timeout = param;

    if (!(*timeout) || (*timeout) < slot->start_timeout_ms) {
        (*timeout) = slot->start_timeout_ms;
    }
}

/*
 * Parse the spec according to the following grammar:
 *
 *   spec: name | name ':' parameters
 *   params: param | params ';' param
 *   param: key '=' value
 *   transport: STRING
 *   key: STRING
 *   value: STRING
 *
 * Returns the name, hashtable is filled with key-value pairs.
 */
static
char*
binder_plugin_parse_spec_params(
    const char* spec,
    GHashTable* params)
{
    char* name = NULL;
    char* sep = strchr(spec, ':');

    if (sep) {
        name = g_strstrip(g_strndup(spec, sep - spec));
        if (name[0]) {
            char** list = g_strsplit(sep + 1, ";", 0);
            char** ptr;

            for (ptr = list; *ptr; ptr++) {
                const char* p = *ptr;

                sep = strchr(p, '=');
                if (sep) {
                    char* key = g_strndup(p, sep - p);
                    char* value = g_strdup(sep + 1);

                    g_hash_table_insert(params, g_strstrip(key),
                        g_strstrip(value));
                }
            }
            g_strfreev(list);
            return name;
        }
    } else {
        /* Use default name attributes */
        name = g_strstrip(g_strdup(spec));
        if (name[0]) {
            return name;
        }
    }
    g_free(name);
    return NULL;
}

static
BinderSlot*
binder_plugin_create_slot(
    BinderPlugin* plugin,
    const char* name,
    GKeyFile* file)
{
    const BinderPluginSettings* ps = &plugin->settings;
    BinderSlot* slot;
    BinderSlotConfig* config;
    BinderDataOptions* data_opt;
    BinderDataProfileConfig* dpc;
    GError* error = NULL;
    const char* group = name;
    char** strv;
    char* sval;
    int ival;

    /* path */
    sval = g_key_file_get_string(file, group, BINDER_CONF_SLOT_PATH, NULL);
    if (sval) {
        slot = g_new0(BinderSlot, 1);
        slot->path = sval;
        DBG("%s: " BINDER_CONF_SLOT_PATH " %s", group, slot->path);
    } else {
        /* Path is really required */
        ofono_error("Missing path for slot %s", name);
        return NULL;
    }

    config = &slot->config;
    data_opt = &slot->data_opt;
    dpc = &config->data_profile_config;

    config->slot = BINDER_SLOT_NUMBER_AUTOMATIC;
    config->techs = BINDER_DEFAULT_SLOT_TECHS;
    config->lte_network_mode = BINDER_DEFAULT_SLOT_LTE_MODE;
    config->umts_network_mode = BINDER_DEFAULT_SLOT_UMTS_MODE;
    config->network_mode_timeout_ms =
        BINDER_DEFAULT_SLOT_NETWORK_MODE_TIMEOUT_MS;
    config->network_selection_timeout_ms =
        BINDER_DEFAULT_SLOT_NETWORK_SELECTION_TIMEOUT_MS;
    config->prefer_lte_signal_strength =
        BINDER_DEFAULT_SLOT_PREFER_LTE_SIGNAL_STRENGTH;
    config->empty_pin_query = BINDER_DEFAULT_SLOT_EMPTY_PIN_QUERY;
    config->radio_power_cycle = BINDER_DEFAULT_SLOT_RADIO_POWER_CYCLE;
    config->confirm_radio_power_on = BINDER_DEFAULT_SLOT_CONFIRM_RADIO_POWER_ON;
    config->features = BINDER_DEFAULT_SLOT_FEATURES;
    config->query_available_band_mode =
        BINDER_DEFAULT_SLOT_QUERY_AVAILABLE_BAND_MODE;
    config->replace_strange_oper = BINDER_DEFAULT_SLOT_REPLACE_STRANGE_OPER;
    config->use_start_stop_dtmf = BINDER_DEFAULT_SLOT_USE_START_STOP_DTMF;
    config->force_gsm_when_radio_off =
        BINDER_DEFAULT_SLOT_FORCE_GSM_WHEN_RADIO_OFF;
    config->cell_info_interval_short_ms =
        BINDER_DEFAULT_SLOT_CELL_INFO_INTERVAL_SHORT_MS;
    config->cell_info_interval_long_ms =
        BINDER_DEFAULT_SLOT_CELL_INFO_INTERVAL_LONG_MS;

    dpc->use_data_profiles = BINDER_DEFAULT_SLOT_USE_DATA_PROFILES;
    dpc->mms_profile_id = BINDER_DEFAULT_SLOT_MMS_DATA_PROFILE_ID;
    dpc->default_profile_id = BINDER_DEFAULT_SLOT_DATA_PROFILE_ID;

    slot->name = g_strdup(name);
    slot->plugin = plugin;
    slot->version = BINDER_DEFAULT_RADIO_INTERFACE;
    slot->req_timeout_ms = BINDER_DEFAULT_SLOT_REQ_TIMEOUT_MS;
    slot->slot_flags = BINDER_DEFAULT_SLOT_FLAGS;
    slot->start_timeout_ms = BINDER_DEFAULT_SLOT_START_TIMEOUT_MS;

    data_opt->allow_data = BINDER_DEFAULT_SLOT_ALLOW_DATA;
    data_opt->data_call_retry_limit =
        BINDER_DEFAULT_SLOT_DATA_CALL_RETRY_LIMIT;
    data_opt->data_call_retry_delay_ms =
        BINDER_DEFAULT_SLOT_DATA_CALL_RETRY_DELAY_MS;

    /* slot */
    ival = g_key_file_get_integer(file, group,
        BINDER_CONF_SLOT_NUMBER, &error);
    if (error) {
        g_clear_error(&error);
    } else if (ival >= 0) {
        config->slot = ival;
        DBG("%s: " BINDER_CONF_SLOT_NUMBER " %u", group, config->slot);
    }

    /* Everything else may be in the [Settings] section */

    /* extPlugin */
    sval = ofono_conf_get_string(file, group, BINDER_CONF_SLOT_EXT_PLUGIN);
    if (sval) {
        GHashTable* params = g_hash_table_new_full(g_str_hash, g_str_equal,
            g_free, g_free);
        char* ext_name = binder_plugin_parse_spec_params(sval, params);

        if (ext_name) {
            slot->ext_plugin = binder_ext_plugin_get(ext_name);
            if (slot->ext_plugin) {
                DBG("%s: " BINDER_CONF_SLOT_EXT_PLUGIN " %s", group, sval);
                slot->ext_params = g_hash_table_ref(params);
                binder_ext_plugin_ref(slot->ext_plugin);
            } else {
                ofono_warn("Unknown extension plugin '%s'", ext_name);
            }
            g_free(ext_name);
        } else {
            ofono_warn("Failed to parse extension spec '%s'", sval);
        }
        g_hash_table_unref(params);
        g_free(sval);
    }

    /* radioInterface */
    sval = ofono_conf_get_string(file, group, BINDER_CONF_SLOT_RADIO_INTERFACE);
    if (sval) {
        static const char* radio_interface_opts[] = {
            #define RADIO_INTERFACE_OPT(v) BINDER_SLOT_RADIO_INTERFACE_##v,
            BINDER_FOREACH_HIDL_INTERFACE(RADIO_INTERFACE_OPT)
            #undef RADIO_INTERFACE_OPT
        };
        guint i;

        /* Only accept valid values */
        for (i = 0; i < G_N_ELEMENTS(radio_interface_opts); i++ ) {
            if (!g_strcmp0(sval, radio_interface_opts[i])) {
                DBG("%s: " BINDER_CONF_SLOT_RADIO_INTERFACE " %s", group, sval);
                slot->version = i;
                break;
            }
        }
        if (i == G_N_ELEMENTS(radio_interface_opts)) {
            ofono_warn("Unknown radio interface '%s'", sval);
        }
        g_free(sval);
    }

    /* startTimeout */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_START_TIMEOUT_MS, &ival) && ival >= 0) {
        DBG("%s: " BINDER_CONF_SLOT_START_TIMEOUT_MS " %d ms", group, ival);
        slot->start_timeout_ms = ival;
    }

    /* timeout */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_REQUEST_TIMEOUT_MS, &ival) && ival >= 0) {
        DBG("%s: " BINDER_CONF_SLOT_REQUEST_TIMEOUT_MS " %d ms", group, ival);
        slot->req_timeout_ms = ival;
    }

    /* disableFeatures */
    if (ofono_conf_get_mask(file, group,
        BINDER_CONF_SLOT_DISABLE_FEATURES, &ival,
        "cbs", BINDER_FEATURE_CBS,
        "data", BINDER_FEATURE_DATA,
        "netreg", BINDER_FEATURE_NETREG,
        "pb", BINDER_FEATURE_PHONEBOOK,
        "rat", BINDER_FEATURE_RADIO_SETTINGS,
        "auth", BINDER_FEATURE_SIM_AUTH,
        "sms", BINDER_FEATURE_SMS,
        "stk", BINDER_FEATURE_STK,
        "ussd", BINDER_FEATURE_USSD,
        "voice", BINDER_FEATURE_VOICE,
        "ims", BINDER_FEATURE_IMS,
        "all", BINDER_FEATURE_ALL, NULL) && ival) {
        config->features &= ~ival;
        DBG("%s: " BINDER_CONF_SLOT_DISABLE_FEATURES " 0x%04x", group, ival);
    }

    /* deviceStateTracking */
    if (ofono_conf_get_mask(file, group,
        BINDER_CONF_SLOT_DEVMON, &ival,
        "none", BINDER_DEVMON_NONE,
        "all", BINDER_DEVMON_ALL,
        "ds", BINDER_DEVMON_DS,
        "if", BINDER_DEVMON_IF, NULL) && ival) {
        DBG("%s: " BINDER_CONF_SLOT_DEVMON " 0x%04x", group, ival);
    } else {
        ival = BINDER_DEFAULT_SLOT_DEVMON;
    }

    if (ival != BINDER_DEVMON_NONE) {
        BinderDevmon* devmon[3];
        int n = 0;

        if (ival & BINDER_DEVMON_DS) {
            devmon[n++] = binder_devmon_ds_new(config);
        }
        if (ival & BINDER_DEVMON_IF) {
            devmon[n++] = binder_devmon_if_new(config);
        }
        slot->devmon = binder_devmon_combine(devmon, n);
    }

    /* emptyPinQuery */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_EMPTY_PIN_QUERY, &config->empty_pin_query)) {
        DBG("%s: " BINDER_CONF_SLOT_EMPTY_PIN_QUERY " %s", group,
            config->empty_pin_query ? "yes" : "no");
    }

    /* useDataProfiles */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_USE_DATA_PROFILES, &dpc->use_data_profiles)) {
        DBG("%s: " BINDER_CONF_SLOT_USE_DATA_PROFILES " %s", group,
            dpc->use_data_profiles ? "yes" : "no");
    }

    /* defaultDataProfileId */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_DEFAULT_DATA_PROFILE_ID, &ival)) {
        dpc->default_profile_id = ival;
        DBG("%s: " BINDER_CONF_SLOT_DEFAULT_DATA_PROFILE_ID " %d", group, ival);
    }

    /* mmsDataProfileId */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_MMS_DATA_PROFILE_ID, &ival)) {
        dpc->mms_profile_id = ival;
        DBG("%s: " BINDER_CONF_SLOT_MMS_DATA_PROFILE_ID " %d", group, ival);
    }

    /* allowDataReq */
    if (ofono_conf_get_enum(file, group,
        BINDER_CONF_SLOT_ALLOW_DATA_REQ, &ival,
        "on", BINDER_ALLOW_DATA_ENABLED,
        "off", BINDER_ALLOW_DATA_DISABLED, NULL)) {
        DBG("%s: " BINDER_CONF_SLOT_ALLOW_DATA_REQ " %s", group,
            (ival == BINDER_ALLOW_DATA_ENABLED) ? "enabled": "disabled");
        slot->data_opt.allow_data = ival;
    }

    /* technologies */
    strv = ofono_conf_get_strings(file, group,
        BINDER_CONF_SLOT_TECHNOLOGIES, ',');
    if (strv) {
        char **p;

        config->techs = 0;
        for (p = strv; *p; p++) {
            const char *s = *p;
            enum ofono_radio_access_mode m;

            if (!s[0]) {
                continue;
            }

            if (!strcmp(s, "all")) {
                config->techs = OFONO_RADIO_ACCESS_MODE_ALL;
                break;
            }

            if (!ofono_radio_access_mode_from_string(s, &m)) {
                ofono_warn("Unknown technology %s in [%s] "
                    "section of %s", s, group,
                    BINDER_CONF_FILE);
                continue;
            }

            if (m == OFONO_RADIO_ACCESS_MODE_ANY) {
                config->techs = OFONO_RADIO_ACCESS_MODE_ALL;
                break;
            }

            config->techs |= m;
        }
        if (!config->techs) {
            config->techs = BINDER_DEFAULT_SLOT_TECHS;
        }
        g_strfreev(strv);
    }

    /* limit technologies based on radioInterface */
    if (ps->interface_type == RADIO_INTERFACE_TYPE_HIDL &&
        slot->version < RADIO_INTERFACE_1_4) {
        config->techs &= ~OFONO_RADIO_ACCESS_MODE_NR;
    }

    /* lteNetworkMode */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_LTE_MODE, &ival)) {
        DBG("%s: " BINDER_CONF_SLOT_LTE_MODE " %d", group, ival);
        config->lte_network_mode = ival;
    }

    /* umtsNetworkMode */
    if (ofono_conf_get_integer(file, group,
        BINDER_CONF_SLOT_UMTS_MODE, &ival)) {
        DBG("%s: " BINDER_CONF_SLOT_UMTS_MODE " %d", group, ival);
        config->umts_network_mode = ival;
    }

    /* useNetworkScan */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_USE_NETWORK_SCAN,
        &config->use_network_scan)) {
        DBG("%s: " BINDER_CONF_SLOT_USE_NETWORK_SCAN " %s", group,
            config->use_network_scan ? "yes" : "no");
    }

    /* replaceStrangeOperatorNames */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_REPLACE_STRANGE_OPER,
        &config->replace_strange_oper)) {
        DBG("%s: " BINDER_CONF_SLOT_REPLACE_STRANGE_OPER " %s", group,
            config->replace_strange_oper ? "yes" : "no");
    }

    /* useStartStopDtmf */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_USE_START_STOP_DTMF,
        &config->use_start_stop_dtmf)) {
        DBG("%s: " BINDER_CONF_SLOT_USE_START_STOP_DTMF " %s", group,
            config->use_start_stop_dtmf ? "yes" : "no");
    }

    /* preferLteSignalStrength */
    if (ofono_conf_get_boolean(file, group,
        BINDER_CONF_SLOT_PREFER_LTE_SIGNAL_STRENGTH,
        &config->prefer_lte_signal_strength)) {
        DBG("%s: " BINDER_CONF_SLOT_PREFER_LTE_SIGNAL_STRENGTH " %s", group,
            config->prefer_lte_signal_strength ? "yes" : "no");
    }

    if (ps->interface_type == RADIO_INTERFACE_TYPE_HIDL) {
        /* Multiple versions of the same interface */
        static const BinderServiceType hidl_types[] = {
            #define BINDER_HIDL_INTERFACE_TYPE(version) \
            { "radio", RADIO_##version, RADIO_AIDL_INTERFACE_NONE, TRUE },
            BINDER_FOREACH_HIDL_INTERFACE(BINDER_HIDL_INTERFACE_TYPE)
            #undef BINDER_HIDL_INTERFACE_TYPE
        };

        slot->n_services = 1;
        slot->services = g_new0(BinderService, slot->n_services);
        binder_service_init(slot->services, slot, hidl_types + slot->version);
    } else {
        /* Multiple interfaces, no versioning (yet) */
        static const BinderServiceType aidl_types[]= {
            #define BINDER_SERVICE_TYPE(TYPE,type,required) \
            { #type, RADIO_##TYPE, RADIO_##TYPE##_INTERFACE, required },
            BINDER_FOREACH_CLIENT(BINDER_SERVICE_TYPE)
            #undef BINDER_SERVICE_TYPE
        };
        guint i;

        slot->n_services = G_N_ELEMENTS(aidl_types);
        slot->services = g_new0(BinderService, slot->n_services);
        for (i = 0; i < slot->n_services; i++) {
            binder_service_init(slot->services + i, slot, aidl_types + i);
        }
    }

    return slot;
}

static
GSList*
binder_plugin_add_slot(
    GSList* slots,
    BinderSlot* new_slot)
{
    GSList* link = slots;

    /* Slot numbers and paths must be unique */
    while (link) {
        GSList* next = link->next;
        BinderSlot* slot = link->data;
        gboolean delete_this_slot = FALSE;

        if (slot->path && !strcmp(slot->path, new_slot->path)) {
            ofono_error("Duplicate modem path '%s'", slot->path);
            delete_this_slot = TRUE;
        } else if (slot->config.slot != BINDER_SLOT_NUMBER_AUTOMATIC &&
            slot->config.slot == new_slot->config.slot) {
            ofono_error("Duplicate slot %u", slot->config.slot);
            delete_this_slot = TRUE;
        }

        if (delete_this_slot) {
            slots = g_slist_delete_link(slots, link);
            binder_slot_free(slot);
        }

        link = next;
    }

    return g_slist_append(slots, new_slot);
}

static
GSList*
binder_plugin_try_add_slot(
    GSList* slots,
    BinderSlot* new_slot)
{
    return new_slot ? binder_plugin_add_slot(slots, new_slot) : slots;
}

static
void
binder_plugin_parse_identity(
    BinderPluginIdentity* id,
    const char* value)
{
    char* sep = strchr(value, ':');
    const char* user = value;
    const char* group = NULL;
    char* tmp_user = NULL;
    const struct passwd* pw = NULL;
    const struct group* gr = NULL;

    if (sep) {
        /* Group */
        group = sep + 1;
        gr = getgrnam(group);
        user = tmp_user = g_strndup(value, sep - value);

        if (!gr) {
            int n;

            /* Try numeric */
            if (gutil_parse_int(group, 0, &n)) {
                gr = getgrgid(n);
            }
        }
    }

    /* User */
    pw = getpwnam(user);
    if (!pw) {
        int n;

        /* Try numeric */
        if (gutil_parse_int(user, 0, &n)) {
            pw = getpwuid(n);
        }
    }

    if (pw) {
        DBG("user %s -> %d", user, pw->pw_uid);
        id->uid = pw->pw_uid;
    } else {
        ofono_warn("Invalid user '%s'", user);
    }

    if (gr) {
        DBG("group %s -> %d", group, gr->gr_gid);
        id->gid = gr->gr_gid;
    } else if (group) {
        ofono_warn("Invalid group '%s'", group);
    }

    g_free(tmp_user);
}

static
char**
binder_plugin_find_slots(
    GBinderServiceManager* sm)
{
    char** slots = NULL;
    char** services = gbinder_servicemanager_list_sync(sm);

    if (services) {
        char** ptr;
        static const char prefix[] = RADIO_IFACE_PREFIX;
        static const char suffix[] = "::" RADIO_IFACE "/";
        const gsize prefix_len = sizeof(prefix) - 1;
        const gsize suffix_len = sizeof(suffix) - 1;

        for (ptr = services; *ptr; ptr++) {
            const char* service = *ptr;

            if (!strncmp(service, prefix, prefix_len)) {
                /* Skip the interface version */
                const char* slot = strstr(service + prefix_len, suffix);

                if (slot) {
                    slot += suffix_len;
                    if (*slot && !gutil_strv_contains(slots, slot)) {
                        DBG("found %s", slot);
                        slots = gutil_strv_add(slots, slot);
                    }
                }
            }
        }
        gutil_strv_sort(slots, TRUE);
        g_strfreev(services);
    }

    return slots;
}

static
gboolean
binder_plugin_pattern_match(
    GPatternSpec** patterns,
    const char* str)
{
    const guint len = strlen(str);

    while (*patterns) {
        GPatternSpec* pspec = *patterns++;

        if (g_pattern_match(pspec, len, str, NULL)) {
            return TRUE;
        }
    }
    return FALSE;
}

static
void
binder_plugin_parse_config_file(
    BinderPlugin* plugin,
    GKeyFile* file)
{
    GBinderServiceManager* sm = plugin->svcmgr;
    BinderPluginSettings* ps = &plugin->settings;
    GSList* list = NULL;
    int ival;
    char* sval;
    char** expect_slots;
    char** ignore_slots;
    gboolean ignore_all;

    ival = ps->dm_flags;

    /* 3GLTEHandover */
    if (ofono_conf_get_flag(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_3GLTE_HANDOVER,
        BINDER_DATA_MANAGER_3GLTE_HANDOVER, &ival)) {
        DBG(BINDER_CONF_PLUGIN_3GLTE_HANDOVER " %s", (ival &
            BINDER_DATA_MANAGER_3GLTE_HANDOVER) ? "yes" : "no");
        ps->dm_flags = ival;
    }

    /* MaxNonDataMode */
    ival = ps->non_data_mode;
    if (ofono_conf_get_enum(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_MAX_NON_DATA_MODE, &ival, "none",
        OFONO_RADIO_ACCESS_MODE_NONE,
        ofono_radio_access_mode_to_string(OFONO_RADIO_ACCESS_MODE_GSM),
        OFONO_RADIO_ACCESS_MODE_GSM,
        ofono_radio_access_mode_to_string(OFONO_RADIO_ACCESS_MODE_UMTS),
        OFONO_RADIO_ACCESS_MODE_UMTS,
        ofono_radio_access_mode_to_string(OFONO_RADIO_ACCESS_MODE_LTE),
        OFONO_RADIO_ACCESS_MODE_LTE,
        ofono_radio_access_mode_to_string(OFONO_RADIO_ACCESS_MODE_NR),
        OFONO_RADIO_ACCESS_MODE_NR, NULL)) {
        DBG(BINDER_CONF_PLUGIN_MAX_NON_DATA_MODE " %s",
            ofono_radio_access_mode_to_string(ival));
        ps->non_data_mode = ival;
    }

    /* SetRadioCapability */
    if (ofono_conf_get_enum(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_SET_RADIO_CAP, &ival,
        "auto", BINDER_SET_RADIO_CAP_AUTO,
        "on", BINDER_SET_RADIO_CAP_ENABLED,
        "off", BINDER_SET_RADIO_CAP_DISABLED, NULL)) {
        DBG(BINDER_CONF_PLUGIN_SET_RADIO_CAP " %d", ival);
        ps->set_radio_cap = ival;
    }

    /* Identity */
    sval = g_key_file_get_string(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_IDENTITY, NULL);
    if (sval) {
        DBG(BINDER_CONF_PLUGIN_IDENTITY " %s", sval);
        binder_plugin_parse_identity(&ps->identity, sval);
        g_free(sval);
    }

    /* ExpectSlots */
    expect_slots = gutil_strv_remove_all(ofono_conf_get_strings(file,
        OFONO_COMMON_SETTINGS_GROUP, BINDER_CONF_PLUGIN_EXPECT_SLOTS,
        BINDER_CONF_LIST_DELIMITER), "");

    /* IgnoreSlots */
    ignore_slots = gutil_strv_remove_all(ofono_conf_get_strings(file,
        OFONO_COMMON_SETTINGS_GROUP, BINDER_CONF_PLUGIN_IGNORE_SLOTS,
        BINDER_CONF_LIST_DELIMITER), "");

    /* InterfaceType */
    if (ofono_conf_get_enum(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_INTERFACE_TYPE, &ival,
        "auto", RADIO_INTERFACE_TYPE_NONE,
        "hidl", RADIO_INTERFACE_TYPE_HIDL,
        "aidl", RADIO_INTERFACE_TYPE_AIDL, NULL)) {
        DBG(BINDER_CONF_PLUGIN_INTERFACE_TYPE " %d", ival);
        ps->interface_type = ival;
    }

    /* Choose the binder API flavor */
    plugin->api = (ps->interface_type == RADIO_INTERFACE_TYPE_AIDL) ?
        &binder_api_aidl : &binder_api_hidl;

    /*
     * The way to stop the plugin from even trying to find any slots is
     * the IgnoreSlots entry containining '*' pattern in combination with
     * an empty (or missing) ExpectSlots.
     */
    ignore_all = gutil_strv_contains(ignore_slots, "*");
    if (gutil_strv_length(expect_slots) || !ignore_all) {
        char** s;
        char** slots = ignore_all ? NULL : binder_plugin_find_slots(sm);

        /*
         * Create the expected slots and remove them from the list.
         * The ignore list doesn't apply to the expected slots.
         */
        if (expect_slots) {
            for (s = expect_slots; *s; s++) {
                const char* slot = *s;

                list = binder_plugin_try_add_slot(list,
                    binder_plugin_create_slot(plugin, slot, file));
                slots = gutil_strv_remove_all(slots, slot);
            }
        }

        /* Then check the remaining auto-discovered slots */
        if (!ignore_all) {
            const guint np = gutil_strv_length(ignore_slots);
            GPatternSpec** ignore = g_new(GPatternSpec*, np + 1);
            guint i;

            /* Compile ignore patterns */
            for (i = 0; i < np; i++) {
                ignore[i] = g_pattern_spec_new(ignore_slots[i]);
            }
            ignore[i] = NULL;

            /* Run the remaining slots through the ignore patterns */
            if (slots) {
                for (s = slots; *s; s++) {
                    const char* slot = *s;

                    if (binder_plugin_pattern_match(ignore, slot)) {
                        DBG("skipping %s", slot);
                    } else {
                        list = binder_plugin_try_add_slot(list,
                            binder_plugin_create_slot(plugin, slot, file));
                    }
                }
            }

            for (i = 0; i < np; i++) {
                g_pattern_spec_free(ignore[i]);
            }
            g_free(ignore);
            g_strfreev(slots);
        }
    }

    g_strfreev(expect_slots);
    g_strfreev(ignore_slots);
    plugin->slots = list;
}

static
void
binder_plugin_load_config(
    BinderPlugin* plugin,
    const char* path)
{
    const char* dev;
    char* cfg_dev;
    GKeyFile* file = g_key_file_new();

    g_key_file_set_list_separator(file, BINDER_CONF_LIST_DELIMITER);
    ofono_conf_merge_files(file, path);

    /* Device */
    cfg_dev = g_key_file_get_string(file, OFONO_COMMON_SETTINGS_GROUP,
        BINDER_CONF_PLUGIN_DEVICE, NULL);

    /* If device is not configured, then try the default one */
    dev = cfg_dev ? cfg_dev : BINDER_DEFAULT_PLUGIN_DEVICE;
    if ((plugin->svcmgr = gbinder_servicemanager_new(dev)) != NULL) {
        DBG("using %sbinder device %s", cfg_dev ? "" : "default ", dev);
        binder_plugin_parse_config_file(plugin, file);
    } else {
        ofono_warn("Can't open %sbinder device %s",
            cfg_dev ? "" : "default ", dev);
    }
    g_free(cfg_dev);
    g_key_file_free(file);
}

static
void
binder_plugin_set_perm(
    int fd,
    const char* path,
    mode_t mode,
    const BinderPluginIdentity* id)
{
    if (fchmod(fd, mode)) {
        ofono_error("chmod(%s,%o) failed: %s", path, mode, strerror(errno));
    }
    if (fchown(fd, id->uid, id->gid)) {
        ofono_error("chown(%s,%d,%d) failed: %s", path, id->uid, id->gid,
            strerror(errno));
    }
}

/*
 * Recursively updates file and directory ownership and permissions.
 *
 * This runs as root on a directory that the unprivileged identity owns,
 * so nothing in it is trusted: symbolic links are never followed, every
 * entry is re-checked through the descriptor it's changed through (so
 * it can't be swapped for something else in between), and anything
 * other than a directory or a regular file with a single link (a hard
 * link could point anywhere on the same file system) is left alone.
 */
static
void
binder_plugin_set_storage_perm_fd(
    int dfd,
    const char* path,
    const BinderPluginIdentity* id)
{
    const mode_t dir_mode = S_IRUSR | S_IWUSR | S_IXUSR;
    const mode_t file_mode = S_IRUSR | S_IWUSR;
    const int dup_fd = dup(dfd);
    DIR* d = (dup_fd >= 0) ? fdopendir(dup_fd) : NULL;

    binder_plugin_set_perm(dfd, path, dir_mode, id);
    if (d) {
        const struct dirent* p;

        while ((p = readdir(d)) != NULL) {
            const char* name = p->d_name;
            struct stat st;

            if (!strcmp(name, ".") || !strcmp(name, "..") ||
                fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW)) {
                continue;
            }

            if (S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)) {
                const int dir = S_ISDIR(st.st_mode);
                const int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW |
                    O_NONBLOCK | O_NOCTTY | O_CLOEXEC |
                    (dir ? O_DIRECTORY : 0));

                if (fd >= 0) {
                    char* buf = g_build_filename(path, name, NULL);

                    if (fstat(fd, &st)) {
                        ofono_error("stat(%s) failed: %s", buf,
                            strerror(errno));
                    } else if (dir && S_ISDIR(st.st_mode)) {
                        binder_plugin_set_storage_perm_fd(fd, buf, id);
                    } else if (!dir && S_ISREG(st.st_mode) &&
                        st.st_nlink == 1) {
                        binder_plugin_set_perm(fd, buf, file_mode, id);
                    } else {
                        ofono_warn("Not touching %s", buf);
                    }
                    g_free(buf);
                    close(fd);
                }
            } else {
                DBG("skipping %s/%s", path, name);
            }
        }
        closedir(d);
    } else if (dup_fd >= 0) {
        close(dup_fd);
    }
}

static
void
binder_plugin_set_storage_perm(
    const char* path,
    const BinderPluginIdentity* id)
{
    /* The storage directory itself is ours to configure, follow it */
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0) {
        binder_plugin_set_storage_perm_fd(fd, path, id);
        close(fd);
    } else {
        ofono_error("Can't open %s: %s", path, strerror(errno));
    }
}

static
int
binder_plugin_set_groups(
    const BinderPluginIdentity* id)
{
    const struct passwd* pw;

    /*
     * Only root can change the supplementary groups, and only root
     * has any to shed. Without this the daemon would keep the groups
     * of whoever started it as root after switching to the radio user.
     */
    if (geteuid()) {
        return 0;
    }

    /* The target user's own groups, or none if it has no passwd entry */
    pw = getpwuid(id->uid);
    return pw ? initgroups(pw->pw_name, id->gid) : setgroups(0, NULL);
}

static
void
binder_plugin_switch_identity(
    const BinderPluginIdentity* id)
{
    DBG("%d:%d", id->uid, id->gid);
    binder_plugin_set_storage_perm(ofono_storage_dir(), id);
    if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0) {
        ofono_error("prctl(PR_SET_KEEPCAPS) failed: %s", strerror(errno));
    } else if (binder_plugin_set_groups(id) < 0) {
        ofono_error("Failed to set supplementary groups: %s", strerror(errno));
    } else if (setgid(id->gid) < 0) {
        ofono_error("setgid(%d) failed: %s", id->gid, strerror(errno));
    } else if (setuid(id->uid) < 0) {
        ofono_error("setuid(%d) failed: %s", id->uid, strerror(errno));
    } else {
        struct __user_cap_header_struct header;
        struct __user_cap_data_struct cap;

        memset(&header, 0, sizeof(header));
        memset(&cap, 0, sizeof(cap));

        header.version = _LINUX_CAPABILITY_VERSION;
        cap.effective =
        cap.permitted = (1 << CAP_NET_ADMIN) | (1 << CAP_NET_RAW);

        if (syscall(SYS_capset, &header, &cap) < 0) {
            ofono_error("syscall(SYS_capset) failed: %s", strerror(errno));
        }
    }
}

static
void
binder_plugin_slot_modem_changed(
    struct ofono_watch* watch,
    void* user_data)
{
    BinderSlot * slot = user_data;

    DBG("%s", slot->path);
    if (!watch->modem) {
        BinderSlotIo* io = slot->io;

        GASSERT(slot->modem);
        slot->modem = NULL;
        if (io) {
            binder_data_allow(io->data, OFONO_SLOT_DATA_NONE);
            binder_radio_caps_request_free(io->caps_req);
            io->caps_req = NULL;
        }
    }
}

static
gboolean
binder_plugin_manager_start_timeout(
    gpointer user_data)
{
    BinderPlugin* plugin = user_data;

    DBG("");
    plugin->start_timeout_id = 0;
    binder_plugin_manager_started(plugin);
    return G_SOURCE_REMOVE;
}

static
BinderPlugin*
binder_plugin_slot_driver_init(
    struct ofono_slot_manager* sm)
{
    BinderPlugin* plugin = g_new0(BinderPlugin, 1);
    BinderPluginSettings* ps = &plugin->settings;
    char* config_file = g_build_filename(ofono_config_dir(),
        BINDER_CONF_FILE, NULL);
    GSList* l;
    GError* error = NULL;
    GHashTable* slot_paths;
    GHashTable* slot_numbers;
    guint i;

    DBG("");
    for (i = 0; i < G_N_ELEMENTS(binder_plugin_modules); i++) {
        binder_plugin_modules[i].init();
    }
    plugin->slot_manager = sm;
    binder_plugin_parse_identity(&ps->identity, BINDER_DEFAULT_PLUGIN_IDENTITY);
    ps->set_radio_cap = BINDER_SET_RADIO_CAP_AUTO;
    ps->dm_flags = BINDER_DEFAULT_PLUGIN_DM_FLAGS;
    ps->non_data_mode = BINDER_DEFAULT_MAX_NON_DATA_MODE;
    ps->interface_type = BINDER_DEFAULT_INTERFACE_TYPE;

    /* Connect to system bus before we switch the identity */
    plugin->system_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &error);
    if (!plugin->system_bus) {
        ofono_error("Failed to connect system bus: %s", error->message);
        g_error_free(error);
    }

    /* This populates plugin->slots */
    binder_plugin_load_config(plugin, config_file);

    /*
     * Finish slot initialization. Some of them may not have path and
     * slot index set up yet.
     */
    slot_paths = g_hash_table_new(g_str_hash, g_str_equal);
    slot_numbers = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (l = plugin->slots; l; l = l->next) {
        BinderSlot* slot = l->data;

        if (slot->path) {
            g_hash_table_add(slot_paths, (gpointer) slot->path);
        }
        if (slot->config.slot != BINDER_SLOT_NUMBER_AUTOMATIC) {
            g_hash_table_insert(slot_numbers,
                GUINT_TO_POINTER(slot->config.slot),
                GUINT_TO_POINTER(slot->config.slot));
        }
    }

    for (l = plugin->slots; l; l = l->next) {
        BinderSlot* slot = l->data;

        /* Auto-assign paths */
        if (!slot->path) {
            guint n = 0;

            do {
                g_free(slot->path);
                slot->path = g_strdup_printf("/%s_%u",
                    BINDER_DEFAULT_SLOT_PATH_PREFIX, n++);
            } while (g_hash_table_contains(slot_paths, slot->path));
            DBG("assigned %s => %s", slot->name, slot->path);
            g_hash_table_insert(slot_paths,
                (gpointer) slot->path,
                (gpointer) slot->path);
        }

        /* Auto-assign slot numbers */
        if (slot->config.slot == BINDER_SLOT_NUMBER_AUTOMATIC) {
            slot->config.slot = 0;
            while (g_hash_table_contains(slot_numbers,
                GUINT_TO_POINTER(slot->config.slot))) {
                slot->config.slot++;
            }
            DBG("assigned %s => %u", slot->name, slot->config.slot);
            g_hash_table_insert(slot_numbers,
                GUINT_TO_POINTER(slot->config.slot),
                GUINT_TO_POINTER(slot->config.slot));
        }

        slot->watch = ofono_watch_new(slot->path);
        slot->watch_event_id[WATCH_EVENT_MODEM] =
            ofono_watch_add_modem_changed_handler(slot->watch,
                binder_plugin_slot_modem_changed, slot);
        slot->sim_settings = binder_sim_settings_new(slot->path,
            slot->config.techs);
    }

    g_hash_table_unref(slot_paths);
    g_hash_table_unref(slot_numbers);
    g_free(config_file);
    return plugin;
}

static
void
binder_plugin_slot_check_plugin_flags_cb(
    BinderSlot* slot)
{
    /*
     * At startup, assume that we need IRadioConfig for IRadio 1.2
     * and higher.
     */
    if (slot->version >= RADIO_INTERFACE_1_2) {
        slot->plugin->flags |= BINDER_PLUGIN_NEED_CONFIG_SERVICE;
    }
}

static
guint
binder_plugin_slot_driver_start(
    BinderPlugin* plugin)
{
    BinderPluginSettings* ps = &plugin->settings;
    guint start_timeout, shortest_timeout = 0;

    DBG("");

    /* Switch the user to the one expected by the radio subsystem */
    binder_plugin_switch_identity(&ps->identity);

    /* Pick the shortest timeout */
    binder_plugin_foreach_slot_param(plugin,
        binder_plugin_slot_pick_shortest_timeout_cb, &shortest_timeout);

    /* Timeout remains zero if there are no slots */
    start_timeout = shortest_timeout ?
        (shortest_timeout + BINDER_SLOT_REGISTRATION_TIMEOUT_MS) : 0;
    GASSERT(!plugin->start_timeout_id);
    plugin->start_timeout_id = g_timeout_add_full(G_PRIORITY_DEFAULT,
        start_timeout, binder_plugin_manager_start_timeout,
        plugin, binder_plugin_manager_start_done);

    DBG("start timeout %u ms id %u", start_timeout, plugin->start_timeout_id);

    binder_plugin_foreach_slot(plugin,
        binder_plugin_slot_check_plugin_flags_cb);
    binder_plugin_foreach_slot(plugin, binder_slot_start);

    /* Try to connect IRadioClient and watch for it */
    plugin->radio_config_watch_id =
        gbinder_servicemanager_add_registration_handler(plugin->svcmgr,
            plugin->api->radio_config_watch_name,
            binder_plugin_config_registration_proc, plugin);
    binder_plugin_check_config_client(plugin);

    /* Return the timeout id that can be used for cancelling the startup */
    return plugin->start_timeout_id;
}

static
void
binder_plugin_slot_driver_cancel(
    BinderPlugin* plugin,
    guint id)
{
    DBG("%u", id);
    GASSERT(plugin->start_timeout_id == id);
    gutil_source_clear(&plugin->start_timeout_id);
}

static
void
binder_plugin_slot_driver_cleanup(
    BinderPlugin* plugin)
{
    if (plugin) {
        guint i;

        for (i = 0; i < G_N_ELEMENTS(binder_plugin_modules); i++) {
            binder_plugin_modules[i].cleanup();
        }
        GASSERT(!plugin->slots);
        gutil_object_unref(plugin->system_bus);
        binder_plugin_drop_radio_config(plugin);
        gbinder_servicemanager_remove_handler(plugin->svcmgr,
            plugin->radio_config_watch_id);
        gbinder_servicemanager_unref(plugin->svcmgr);
        binder_data_manager_unref(plugin->data_manager);
        binder_radio_caps_manager_remove_handler(plugin->caps_manager,
            plugin->caps_manager_event_id);
        binder_radio_caps_manager_unref(plugin->caps_manager);
        g_free(plugin);
    }
}

/* Global part (that requires access to these global variables) */

static struct ofono_slot_driver_reg* binder_driver_reg = NULL;

static
void
binder_logger_trace_notify(
    struct ofono_debug_desc* desc)
{
    BinderPlugin* plugin = ofono_slot_driver_get_data(binder_driver_reg);

    binder_logger_module.level = (desc->flags & OFONO_DEBUG_FLAG_PRINT) ?
        GLOG_LEVEL_VERBOSE : GLOG_LEVEL_INHERIT;
    binder_radio_config_trace_update(plugin);
    binder_plugin_foreach_service(plugin, binder_service_update_trace_logger);
}

static
void
binder_logger_dump_notify(
    struct ofono_debug_desc* desc)
{
    BinderPlugin* plugin = ofono_slot_driver_get_data(binder_driver_reg);

    binder_plugin_foreach_service(plugin, binder_service_update_dump_logger);
    binder_radio_config_dump_update(plugin);
}

static
void
binder_plugin_manager_started(
    BinderPlugin* plugin)
{
    /*
     * If we haven't seen IRadioConfig during startup then assume
     * that we don't need it.
     */
    if (!(plugin->flags & BINDER_PLUGIN_SEEN_CONFIG_SERVICE)) {
        plugin->flags &= ~BINDER_PLUGIN_NEED_CONFIG_SERVICE;

        /*
         * Turning off the BINDER_PLUGIN_NEED_CONFIG_SERVICE flag
         * may trigger creation of the slot I/O
         */
        binder_plugin_foreach_slot(plugin, binder_slot_check);
    }

    binder_plugin_drop_orphan_slots(plugin);
    ofono_slot_driver_started(binder_driver_reg);
}

static
int
binder_plugin_init(void)
{
    static const struct ofono_slot_driver binder_slot_driver = {
        .name = BINDER_DRIVER,
        .api_version = OFONO_SLOT_API_VERSION,
        .init = binder_plugin_slot_driver_init,
        .start = binder_plugin_slot_driver_start,
        .cancel = binder_plugin_slot_driver_cancel,
        .cleanup = binder_plugin_slot_driver_cleanup,
    };

    DBG("");

    /* Register built-in opt-in IMS extensions before slot configuration is parsed. */
    binder_felix_ims_register();

    /* Register the slot driver */
    binder_driver_reg = ofono_slot_driver_register(&binder_slot_driver);
    return 0;
}

static
void
binder_plugin_exit(void)
{
    DBG("");
    binder_plugin_foreach_slot(ofono_slot_driver_get_data(binder_driver_reg),
        binder_slot_free);
    ofono_slot_driver_unregister(binder_driver_reg);
    binder_driver_reg = NULL;
}

OFONO_PLUGIN_DEFINE(binder, "Binder adaptation plugin", OFONO_VERSION,
    OFONO_PLUGIN_PRIORITY_DEFAULT, binder_plugin_init, binder_plugin_exit)

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
