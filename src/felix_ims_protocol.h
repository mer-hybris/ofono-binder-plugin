#ifndef FELIX_IMS_PROTOCOL_H
#define FELIX_IMS_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FELIX_IMS_DIAL_LEN 679
#define FELIX_IMS_ANSWER_LEN 6
#define FELIX_IMS_HANGUP_LEN 3
#define FELIX_IMS_DEREG_LEN 4
#define FELIX_IMS_DEL_PDN_LEN 3
#define FELIX_IMS_REG_FEEDBACK_LEN 8

typedef struct felix_ims_reg_ind {
    uint8_t state;
    uint8_t feature;
    uint16_t reason;
} FelixImsRegInd;

typedef struct felix_ims_call_ind {
    uint16_t type;
    uint8_t id;
    uint8_t state;
    uint8_t state_reason;
    uint8_t end_cause;
    uint16_t sip_error_code;
    bool has_sip_error_code;
} FelixImsCallInd;

typedef struct felix_ims_ring_ind {
    uint16_t type;
    uint8_t id;
    const uint8_t *number;
    size_t number_len;
    uint8_t release_cause;
    bool has_release_cause;
} FelixImsRingInd;

#define FELIX_IMS_INIT_STEPS 7

typedef enum felix_offline_phase {
    FELIX_OFFLINE_IDLE = 0,
    FELIX_OFFLINE_WAIT_PENDING,
    FELIX_OFFLINE_DEREG,
    FELIX_OFFLINE_WAIT_3012,
    FELIX_OFFLINE_DEL_PDN,
    FELIX_OFFLINE_STACK_STOP,
    FELIX_OFFLINE_CLEAR_REG
} FelixOfflinePhase;

typedef struct felix_ims_lifecycle {
    unsigned init_step;
    unsigned pending_msg;
    bool initialized;
    bool pdn_acked;
    bool cp_registered;
    bool reg_feedback_sent;
    bool registration_seen;
    bool reinit_pending;
    bool radio_off;
    bool bearer_dropped;
    bool fault;
    FelixOfflinePhase offline_phase;
} FelixImsLifecycle;

bool felix_ims_is_init_or_pdn_msg(unsigned message);
bool felix_ims_is_offline_msg(unsigned message);
bool felix_ims_lifecycle_is_registered(const FelixImsLifecycle *st);
void felix_ims_lifecycle_invalidate(FelixImsLifecycle *st);
void felix_ims_lifecycle_on_radio_off(FelixImsLifecycle *st);
void felix_ims_lifecycle_on_radio_on(FelixImsLifecycle *st);
void felix_ims_lifecycle_on_bearer_lost(FelixImsLifecycle *st);
/* Returns true if initialization/PDN refresh is allowed given current radio
 * and bearer state (clears radio_off once a new bearer arrives after drop). */
bool felix_ims_lifecycle_can_init(FelixImsLifecycle *st, bool has_pdn);
/* Graceful pre-radio-off shutdown state machine (103 -> [3012] -> 136 -> 138 -> 48(0)). */
FelixOfflinePhase felix_ims_offline_begin(FelixImsLifecycle *st);
FelixOfflinePhase felix_ims_offline_on_response(FelixImsLifecycle *st,
    unsigned message, unsigned error);
FelixOfflinePhase felix_ims_offline_on_3012(FelixImsLifecycle *st,
    uint8_t reg_state);
FelixOfflinePhase felix_ims_offline_on_dereg_timeout(FelixImsLifecycle *st);
void felix_ims_offline_cancel(FelixImsLifecycle *st);
/* Returns true if an ordinary non-emergency CS RIL dial should be rejected
 * because felix-ims is actively initializing, awaiting 3012 or 48(1,1)
 * registration feedback, busy with an in-flight transport request, or already
 * IMS-registered (preventing CS RIL / CSFB fallback from poisoning IMS with
 * TERMINATED_CSFB_REQ). Always returns false for emergency numbers, shortcodes,
 * or when IMS is faulted, offline, or genuinely unavailable. */
bool felix_ims_should_block_cs_dial(const FelixImsLifecycle *st,
    bool context_or_pdn_pending, bool reg_pending, const char *number);

/* Returns true if the caller should proceed to felix_start_next(). */
bool felix_ims_lifecycle_on_init_response(FelixImsLifecycle *st,
    unsigned message, unsigned error);
/* Returns true if the timeout was absorbed by a pending reinit (not a fatal fault). */
bool felix_ims_lifecycle_on_timeout(FelixImsLifecycle *st);

/* Encodes only ordinary NANP voice calls. Emergency classification and the
 * native cellular emergency path remain with oFono. */
bool felix_ims_encode_dial(const char *number, uint8_t out[FELIX_IMS_DIAL_LEN]);
bool felix_ims_encode_answer(uint8_t out[FELIX_IMS_ANSWER_LEN]);
bool felix_ims_encode_hangup(uint8_t call_id, uint8_t out[FELIX_IMS_HANGUP_LEN]);
bool felix_ims_encode_dereg(uint8_t out[FELIX_IMS_DEREG_LEN]);
bool felix_ims_encode_del_pdn(uint8_t out[FELIX_IMS_DEL_PDN_LEN]);
bool felix_ims_encode_reg_feedback(bool registered,
    uint8_t out[FELIX_IMS_REG_FEEDBACK_LEN]);

/* Builds request 105 from the active IMS bearer. Lists may contain IPv4,
 * IPv6, or both; output length varies with the P-CSCF list (up to 8 per IP
 * family) and never includes host-specific subscriber identifiers. */
bool felix_ims_encode_pdn(const char *const *addresses, size_t address_count,
    const char *const *pcscf, size_t pcscf_count,
    const char *const *dns, size_t dns_count,
    uint8_t *out, size_t capacity, size_t *written);

bool felix_ims_decode_registration(const uint8_t *data, size_t len,
    FelixImsRegInd *out);
bool felix_ims_decode_call_status(const uint8_t *data, size_t len,
    FelixImsCallInd *out);
bool felix_ims_decode_call_ring(const uint8_t *data, size_t len,
    FelixImsRingInd *out);

#endif
