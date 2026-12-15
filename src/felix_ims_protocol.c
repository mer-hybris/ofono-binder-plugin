#include "felix_ims_protocol.h"

#include <arpa/inet.h>
#include <string.h>

#define PDN_FIXED_LEN 663
#define PDN_MAX_PCSCF 8

static void put16(uint8_t *p, unsigned value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static bool parse_address(const char *text, int *family, uint8_t *bytes)
{
    char host[INET6_ADDRSTRLEN + 1];
    const char *slash;
    size_t len;

    if (!text || !*text) return false;
    slash = strchr(text, '/');
    len = slash ? (size_t)(slash - text) : strlen(text);
    if (!len || len >= sizeof(host)) return false;
    memcpy(host, text, len);
    host[len] = '\0';
    if (inet_pton(AF_INET, host, bytes) == 1) {
        *family = AF_INET;
        return true;
    }
    if (inet_pton(AF_INET6, host, bytes) == 1) {
        *family = AF_INET6;
        return true;
    }
    return false;
}

bool felix_ims_encode_dial(const char *number, uint8_t out[FELIX_IMS_DIAL_LEN])
{
    const char *digits = number;
    size_t len;

    if (!number || !out) return false;
    if (*digits == '+') {
        if (digits[1] == '1') {
            digits += 2;
        } else {
            /* Non-US E.164 international number: '+' + 7..15 digits starting with 2..9 */
            len = strlen(digits);
            if (len < 8 || len > 16 || digits[1] < '2' || digits[1] > '9') return false;
            for (size_t i = 1; i < len; i++) {
                if (digits[i] < '0' || digits[i] > '9') return false;
            }
            memset(out, 0, FELIX_IMS_DIAL_LEN);
            put16(out, 1);             /* Samsung TYPE_VOICE */
            out[2] = 0;                /* ordinary, non-emergency category */
            put16(out + 3, (unsigned)len);
            memcpy(out + 5, digits, len);
            return true;
        }
    } else if (digits[0] == '1' && strlen(digits) == 11) {
        digits++;
    }
    len = strlen(digits);
    if (len != 10 || digits[0] < '2' || digits[0] > '9' ||
        digits[3] < '2' || digits[3] > '9') return false;
    for (size_t i = 0; i < len; i++) {
        if (digits[i] < '0' || digits[i] > '9') return false;
    }
    memset(out, 0, FELIX_IMS_DIAL_LEN);
    put16(out, 1);             /* Samsung TYPE_VOICE */
    out[2] = 0;                /* ordinary, non-emergency category */
    put16(out + 3, (unsigned)len);
    memcpy(out + 5, digits, len);
    return true;
}

bool felix_ims_encode_answer(uint8_t out[FELIX_IMS_ANSWER_LEN])
{
    if (!out) return false;
    /* Recovered RilReqAnswer: audio voice call type, send/receive audio,
     * and no video RTP port. */
    put16(out, 1);
    put16(out + 2, 1);
    put16(out + 4, 0);
    return true;
}

bool felix_ims_encode_hangup(uint8_t call_id, uint8_t out[FELIX_IMS_HANGUP_LEN])
{
    if (!out) return false;
    out[0] = call_id;           /* zero is a valid Samsung call ID */
    out[1] = 1;                 /* ordinary voice */
    out[2] = 0;                 /* normal hangup */
    return true;
}

bool felix_ims_encode_dereg(uint8_t out[FELIX_IMS_DEREG_LEN])
{
    if (!out) return false;
    /* RilReqDeregistration (103): apnType=2 (APN_IMS),
     * feature=126 (u16 LE, matching RegistrationAdaptor.sendDeregistration),
     * cause=0. */
    out[0] = 2;
    put16(out + 1, 126);
    out[3] = 0;
    return true;
}

bool felix_ims_encode_del_pdn(uint8_t out[FELIX_IMS_DEL_PDN_LEN])
{
    if (!out) return false;
    /* RilReqDelPdnInfo (136): imsNetType=1 (cellular/3GPP),
     * pdnType=2 (APN_IMS), reasonType=0 (normal). */
    out[0] = 1;
    out[1] = 2;
    out[2] = 0;
    return true;
}

bool felix_ims_encode_reg_feedback(bool registered,
    uint8_t out[FELIX_IMS_REG_FEEDBACK_LEN])
{
    if (!out) return false;
    /* RilReqSetImsRegistrationState (48): u32 state, u32 rat (1 = cellular). */
    memset(out, 0, FELIX_IMS_REG_FEEDBACK_LEN);
    if (registered) {
        out[0] = 1;
        out[4] = 1;
    }
    return true;
}

static bool push(uint8_t *out, size_t cap, size_t *at,
    const uint8_t *data, size_t len)
{
    if (*at > cap || len > cap - *at) return false;
    if (data) memcpy(out + *at, data, len);
    else memset(out + *at, 0, len);
    *at += len;
    return true;
}

bool felix_ims_encode_pdn(const char *const *addresses, size_t address_count,
    const char *const *pcscf, size_t pcscf_count,
    const char *const *dns, size_t dns_count,
    uint8_t *out, size_t capacity, size_t *written)
{
    uint8_t addr4[4] = {0}, addr6[16] = {0};
    uint8_t p4[PDN_MAX_PCSCF][4], p6[PDN_MAX_PCSCF][16];
    uint8_t d4[2][4] = {{0}}, d6[2][16] = {{0}};
    size_t n4 = 0, n6 = 0, d4n = 0, d6n = 0, at = 0;
    unsigned ip_type;
    int family;

    if (!addresses || !address_count || !out || !written || pcscf_count > 16 ||
        (pcscf_count && !pcscf) || (dns_count && !dns)) return false;
    for (size_t i = 0; i < address_count; i++) {
        uint8_t temp[16];
        if (!parse_address(addresses[i], &family, temp)) return false;
        if (family == AF_INET) memcpy(addr4, temp, 4);
        else memcpy(addr6, temp, 16);
    }
    for (size_t i = 0; i < pcscf_count; i++) {
        uint8_t temp[16];
        if (!parse_address(pcscf[i], &family, temp)) return false;
        if (family == AF_INET) {
            if (n4 == PDN_MAX_PCSCF) return false;
            memcpy(p4[n4++], temp, 4);
        } else {
            if (n6 == PDN_MAX_PCSCF) return false;
            memcpy(p6[n6++], temp, 16);
        }
    }
    if (!n4 && !n6) return false;
    for (size_t i = 0; i < dns_count && (d4n < 2 || d6n < 2); i++) {
        uint8_t temp[16];
        if (!parse_address(dns[i], &family, temp)) return false;
        if (family == AF_INET && d4n < 2) memcpy(d4[d4n++], temp, 4);
        else if (family == AF_INET6 && d6n < 2) memcpy(d6[d6n++], temp, 16);
    }

    /* Match the known-working T-Mobile IMS setup: prefer the IPv6 bearer
     * whenever it has an address and P-CSCF, even when the APN is dual-stack.
     * The standalone client builds exactly this IPv6-only request 105. */
    if (memcmp(addr6, (uint8_t[16]){0}, 16) && n6) {
        memset(addr4, 0, sizeof(addr4));
        n4 = 0;
        d4n = 0;
        memset(d4, 0, sizeof(d4));
        ip_type = 2;
    } else if (memcmp(addr4, (uint8_t[4]){0}, 4) && n4) {
        memset(addr6, 0, sizeof(addr6));
        n6 = 0;
        d6n = 0;
        memset(d6, 0, sizeof(d6));
        ip_type = 1;
    } else {
        return false;
    }
    if (capacity < PDN_FIXED_LEN + (n4 * 4) + (n6 * 16)) return false;

    if (!push(out, capacity, &at, (uint8_t[]){2, (uint8_t)ip_type}, 2) ||
        !push(out, capacity, &at, addr4, 4) ||
        !push(out, capacity, &at, addr6, 16) ||
        !push(out, capacity, &at, (uint8_t[]){17,0,0,1,0,0}, 6)) return false;
    put16(out + at, 35); at += 2; /* known-good standalone offering field */
    if (!push(out, capacity, &at, (uint8_t[]){0,0,1}, 3) ||
        !push(out, capacity, &at, NULL, 6) ||
        !push(out, capacity, &at, (uint8_t[]){(uint8_t)n4}, 1)) return false;
    for (size_t i = 0; i < n4; i++) if (!push(out, capacity, &at, p4[i], 4)) return false;
    if (!push(out, capacity, &at, (uint8_t[]){(uint8_t)n6}, 1)) return false;
    for (size_t i = 0; i < n6; i++) if (!push(out, capacity, &at, p6[i], 16)) return false;
    if (!push(out, capacity, &at, d4[0], 4) ||
        !push(out, capacity, &at, d6[0], 16) ||
        !push(out, capacity, &at, d4[1], 4) ||
        !push(out, capacity, &at, d6[1], 16) ||
        !push(out, capacity, &at, NULL, 23) ||
        !push(out, capacity, &at, NULL, 4) ||
        !push(out, capacity, &at, NULL, 10) ||
        !push(out, capacity, &at, NULL, 10) ||
        !push(out, capacity, &at, NULL, 33)) return false;
    put16(out + at, 12); at += 2;
    if (!push(out, capacity, &at, (uint8_t[]){1,0,8,0,0,0,0,0,0,0,0,0}, 12) ||
        !push(out, capacity, &at, NULL, 488)) return false;
    *written = at;
    return true;
}

bool felix_ims_decode_registration(const uint8_t *data, size_t len,
    FelixImsRegInd *out)
{
    if (!data || !out || len < 12) return false;
    if ((size_t)get16(data + 8) + (size_t)get16(data + 10) > len - 12) return false;
    out->state = data[0];
    out->feature = data[1];
    out->reason = get16(data + 6);
    return true;
}

static bool skip_bytes(size_t *at, size_t len, size_t n)
{
    if (n > len - *at) return false;
    *at += n;
    return true;
}

static bool read_u16_le(const uint8_t *data, size_t len, size_t *at, uint16_t *val)
{
    if (2 > len - *at) return false;
    *val = get16(data + *at);
    *at += 2;
    return true;
}

bool felix_ims_decode_call_status(const uint8_t *data, size_t len,
    FelixImsCallInd *out)
{
    size_t at = 6;
    uint16_t sdp_len, conn_len, called_len, sip_err;

    if (!data || !out || len < 9) return false;
    memset(out, 0, sizeof(*out));
    out->type = get16(data);
    out->id = data[2];
    out->state = data[3];

    if (data[4] == 1) {
        /* Multi-party: user_count entries of (u8 + u8 + u16 num_len + num) */
        const uint8_t user_count = data[5];
        for (uint8_t i = 0; i < user_count; i++) {
            uint16_t member_len;
            if (!skip_bytes(&at, len, 2) ||
                !read_u16_le(data, len, &at, &member_len)) return false;
            if (member_len > 513) member_len = 513;
            if (!skip_bytes(&at, len, member_len)) return false;
        }
    }

    if (3 > len - at) return false;
    out->state_reason = data[at];
    out->end_cause = data[at + 1];
    at += 3; /* state_reason + end_cause + ecc_category */

    /* Optional tail through mSipErrorCode (RilIndCallStatus layout). */
    if (!read_u16_le(data, len, &at, &sdp_len)) return true;
    if (sdp_len > 1750) sdp_len = 1750;
    if (!skip_bytes(&at, len, sdp_len)) return true;
    if (!skip_bytes(&at, len, 2)) return true; /* mMediaDirection */
    if (!read_u16_le(data, len, &at, &conn_len)) return true;
    if (conn_len > 513) conn_len = 513;
    if (!skip_bytes(&at, len, conn_len)) return true;
    if (!skip_bytes(&at, len, 3)) return true; /* mRemoteSupportedMedia(2) + mEcbm(1) */
    if (!read_u16_le(data, len, &at, &called_len)) return true;
    if (called_len > 513) called_len = 513;
    if (!skip_bytes(&at, len, called_len)) return true;
    if (!skip_bytes(&at, len, 5)) return true; /* mAudioQuality(4) + reserved(1) */
    if (!read_u16_le(data, len, &at, &sip_err)) return true;

    out->sip_error_code = sip_err;
    out->has_sip_error_code = true;
    return true;
}

static bool read_u32_le(const uint8_t *data, size_t len, size_t *at, uint32_t *val)
{
    if (4 > len - *at) return false;
    *val = (uint32_t)data[*at] |
        ((uint32_t)data[*at + 1] << 8) |
        ((uint32_t)data[*at + 2] << 16) |
        ((uint32_t)data[*at + 3] << 24);
    *at += 4;
    return true;
}

bool felix_ims_decode_call_ring(const uint8_t *data, size_t len,
    FelixImsRingInd *out)
{
    size_t at = 5;
    uint16_t num_len, sdp_len;
    uint32_t sip_dump_len;

    if (!data || !out || len < 5) return false;
    memset(out, 0, sizeof(*out));
    out->type = get16(data);
    out->id = data[2];
    num_len = get16(data + 3);
    if (num_len > 513 || num_len > len - 5) return false;
    out->number = data + 5;
    out->number_len = num_len;
    at += num_len;

    /* Optional tail matching RilIndCallRing.java through mCallReleaseCause. */
    if (!read_u16_le(data, len, &at, &sdp_len)) return true;
    if (sdp_len > 1750) sdp_len = 1750;
    if (!skip_bytes(&at, len, sdp_len)) return true;
    if (!skip_bytes(&at, len, 1)) return true; /* mUssdLanguageCode */
    if (at >= len) return true;
    {
        size_t ussd_len = data[at++];
        if (ussd_len > 32) ussd_len = 32;
        if (!skip_bytes(&at, len, ussd_len)) return true;
    }
    if (!skip_bytes(&at, len, 3)) return true; /* alerting + server_type + is_focus */
    if (at < len) {
        size_t disp_len = data[at++];
        if (disp_len > 129) disp_len = 129;
        if (!skip_bytes(&at, len, disp_len)) return true;
    }
    if (!skip_bytes(&at, len, 1)) return true; /* mVerstat */
    if (at < len) {
        if (!read_u32_le(data, len, &at, &sip_dump_len)) return true;
        if (sip_dump_len > 8192) sip_dump_len = 8192;
        if (!skip_bytes(&at, len, sip_dump_len)) return true;
    }
    if (at < len) {
        out->release_cause = data[at];
        out->has_release_cause = true;
    }
    return true;
}

bool felix_ims_is_init_or_pdn_msg(unsigned message)
{
    return message == 136 || message == 138 || message == 48 || message == 45 ||
        message == 137 || message == 104 || message == 105;
}

bool felix_ims_is_offline_msg(unsigned message)
{
    return message == 103 || message == 136 || message == 138 || message == 48;
}

bool felix_ims_lifecycle_is_registered(const FelixImsLifecycle *st)
{
    return st && st->cp_registered && st->initialized && st->pdn_acked &&
        st->reg_feedback_sent && !st->fault && !st->radio_off &&
        st->offline_phase == FELIX_OFFLINE_IDLE;
}

void felix_ims_lifecycle_invalidate(FelixImsLifecycle *st)
{
    if (!st) return;
    st->init_step = 0;
    st->initialized = false;
    st->pdn_acked = false;
    st->cp_registered = false;
    st->reg_feedback_sent = false;
    st->registration_seen = false;
    st->fault = false;
    if (felix_ims_is_init_or_pdn_msg(st->pending_msg)) {
        st->reinit_pending = true;
    }
}

void felix_ims_lifecycle_on_radio_off(FelixImsLifecycle *st)
{
    if (!st) return;
    st->radio_off = true;
    st->bearer_dropped = false;
    felix_ims_lifecycle_invalidate(st);
}

void felix_ims_lifecycle_on_radio_on(FelixImsLifecycle *st)
{
    if (!st) return;
    st->radio_off = false;
    st->bearer_dropped = false;
}

void felix_ims_lifecycle_on_bearer_lost(FelixImsLifecycle *st)
{
    if (!st) return;
    st->bearer_dropped = true;
    felix_ims_lifecycle_invalidate(st);
}

bool felix_ims_lifecycle_can_init(FelixImsLifecycle *st, bool has_pdn)
{
    if (!st || st->fault || st->pending_msg || !has_pdn ||
        st->offline_phase != FELIX_OFFLINE_IDLE) return false;
    if (st->radio_off) {
        if (!st->bearer_dropped) {
            /* Radio is shutting down and the previous IMS bearer has not
             * torn down yet; do not send 136/138 into a dying bearer. */
            return false;
        }
        /* A fresh IMS bearer appeared after the old one dropped: radio is
         * back online even if indication 1002(ON) arrived out of order. */
        st->radio_off = false;
        st->bearer_dropped = false;
    }
    return true;
}

FelixOfflinePhase felix_ims_offline_begin(FelixImsLifecycle *st)
{
    if (!st || st->fault || st->radio_off ||
        st->offline_phase != FELIX_OFFLINE_IDLE) {
        return FELIX_OFFLINE_IDLE;
    }
    if (st->pending_msg) {
        if (st->cp_registered || st->initialized || st->pdn_acked ||
            st->init_step > 0 || felix_ims_is_init_or_pdn_msg(st->pending_msg)) {
            st->offline_phase = FELIX_OFFLINE_WAIT_PENDING;
        } else {
            st->offline_phase = FELIX_OFFLINE_IDLE;
        }
        return st->offline_phase;
    }
    if (st->cp_registered) {
        st->offline_phase = FELIX_OFFLINE_DEREG;
    } else if (st->initialized || st->pdn_acked) {
        st->offline_phase = FELIX_OFFLINE_DEL_PDN;
    } else {
        st->offline_phase = FELIX_OFFLINE_IDLE;
    }
    return st->offline_phase;
}

FelixOfflinePhase felix_ims_offline_on_response(FelixImsLifecycle *st,
    unsigned message, unsigned error)
{
    if (!st || st->offline_phase == FELIX_OFFLINE_IDLE) {
        return FELIX_OFFLINE_IDLE;
    }
    st->pending_msg = 0;
    if (st->offline_phase == FELIX_OFFLINE_WAIT_PENDING) {
        if (message == 105 && !error) {
            st->pdn_acked = true;
            st->initialized = true;
        }
        if (st->cp_registered) {
            st->offline_phase = FELIX_OFFLINE_DEREG;
        } else if (st->initialized || st->pdn_acked || st->init_step > 0) {
            st->offline_phase = FELIX_OFFLINE_DEL_PDN;
        } else {
            st->offline_phase = FELIX_OFFLINE_IDLE;
        }
    } else if (st->offline_phase == FELIX_OFFLINE_DEREG && message == 103) {
        if (!error && st->cp_registered) {
            st->offline_phase = FELIX_OFFLINE_WAIT_3012;
        } else {
            st->offline_phase = FELIX_OFFLINE_DEL_PDN;
        }
    } else if (st->offline_phase == FELIX_OFFLINE_DEL_PDN && message == 136) {
        st->offline_phase = FELIX_OFFLINE_STACK_STOP;
    } else if (st->offline_phase == FELIX_OFFLINE_STACK_STOP && message == 138) {
        st->offline_phase = FELIX_OFFLINE_CLEAR_REG;
    } else if (st->offline_phase == FELIX_OFFLINE_CLEAR_REG && message == 48) {
        st->offline_phase = FELIX_OFFLINE_IDLE;
    } else {
        /* Unexpected response during shutdown: advance cleanly to finish. */
        st->offline_phase = FELIX_OFFLINE_IDLE;
    }
    return st->offline_phase;
}

FelixOfflinePhase felix_ims_offline_on_3012(FelixImsLifecycle *st,
    uint8_t reg_state)
{
    if (!st || st->offline_phase != FELIX_OFFLINE_WAIT_3012) {
        return st ? st->offline_phase : FELIX_OFFLINE_IDLE;
    }
    if (reg_state != 2) {
        st->cp_registered = false;
        st->offline_phase = FELIX_OFFLINE_DEL_PDN;
    }
    return st->offline_phase;
}

FelixOfflinePhase felix_ims_offline_on_dereg_timeout(FelixImsLifecycle *st)
{
    if (!st || st->offline_phase != FELIX_OFFLINE_WAIT_3012) {
        return st ? st->offline_phase : FELIX_OFFLINE_IDLE;
    }
    st->offline_phase = FELIX_OFFLINE_DEL_PDN;
    return st->offline_phase;
}

void felix_ims_offline_cancel(FelixImsLifecycle *st)
{
    if (!st) return;
    if (st->offline_phase != FELIX_OFFLINE_IDLE) {
        st->offline_phase = FELIX_OFFLINE_IDLE;
        if (felix_ims_is_offline_msg(st->pending_msg) ||
            felix_ims_is_init_or_pdn_msg(st->pending_msg)) {
            st->reinit_pending = true;
        }
        st->init_step = 0;
        st->initialized = false;
        st->pdn_acked = false;
        st->cp_registered = false;
        st->reg_feedback_sent = false;
        st->registration_seen = false;
        st->radio_off = false;
        st->bearer_dropped = false;
    }
}

bool felix_ims_should_block_cs_dial(const FelixImsLifecycle *st,
    bool context_or_pdn_pending, bool reg_pending, const char *number)
{
    uint8_t dummy[FELIX_IMS_DIAL_LEN];

    if (!st || !number || st->fault || st->radio_off ||
        st->offline_phase != FELIX_OFFLINE_IDLE) {
        return false;
    }
    /* Only guard ordinary numbers that felix-ims itself handles; emergency
     * numbers (911, 112, etc.) and shortcodes always bypass this guard. */
    if (!felix_ims_encode_dial(number, dummy)) {
        return false;
    }
    return st->cp_registered || st->pending_msg != 0 || st->init_step > 0 ||
        context_or_pdn_pending || (st->pdn_acked && reg_pending);
}

bool felix_ims_lifecycle_on_init_response(FelixImsLifecycle *st,
    unsigned message, unsigned error)
{
    if (!st || !felix_ims_is_init_or_pdn_msg(message)) return false;
    st->pending_msg = 0;
    if (st->reinit_pending) {
        /* Stale response from before radio-off / bearer loss: ignore error
         * and restart cleanly from step 0 once the IMS bearer is available. */
        st->reinit_pending = false;
        st->init_step = 0;
        st->initialized = false;
        st->pdn_acked = false;
        return true;
    }
    if (message == 105) {
        if (error) {
            st->pdn_acked = false;
            st->fault = true;
            return false;
        }
        st->pdn_acked = true;
        st->initialized = true;
        return false;
    }
    if (error && message != 136) {
        st->fault = true;
        return false;
    }
    if (st->init_step < FELIX_IMS_INIT_STEPS) {
        st->init_step++;
    }
    return true;
}

bool felix_ims_lifecycle_on_timeout(FelixImsLifecycle *st)
{
    if (!st) return false;
    const bool absorbed = st->reinit_pending &&
        felix_ims_is_init_or_pdn_msg(st->pending_msg);
    st->pending_msg = 0;
    if (absorbed) {
        st->reinit_pending = false;
        st->init_step = 0;
        st->initialized = false;
        st->pdn_acked = false;
        return true;
    }
    st->fault = true;
    return false;
}
