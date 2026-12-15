#include "felix_ims_protocol.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    uint8_t dial[FELIX_IMS_DIAL_LEN];
    uint8_t answer[FELIX_IMS_ANSWER_LEN];
    uint8_t hangup[FELIX_IMS_HANGUP_LEN];
    uint8_t pdn[1024];
    size_t pdn_len = 0;
    const char *number[] = {"2025550100", "+12025550100", "12025550100"};
    const char *addresses[] = {"2001:db8::10/64"};
    const char *dual_addresses[] = {"10.20.30.40/29", "2001:db8::10/64"};
    const char *pcscf[] = {"2001:db8::1", "2001:db8::2", "2001:db8::3"};
    const char *dual_pcscf[] = {"192.0.2.1", "2001:db8::1",
        "192.0.2.2", "2001:db8::2", "2001:db8::3"};
    const char *dns[] = {"2001:4860:4860::8888", "2001:4860:4860::8844"};
    const char *dual_dns[] = {"192.0.2.53", "2001:4860:4860::8888",
        "192.0.2.54", "2001:4860:4860::8844"};
    uint8_t reg[] = {2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t call[] = {1, 0, 0, 6, 0, 0, 0, 0, 255};
    FelixImsRegInd ri;
    FelixImsCallInd ci;

    assert(felix_ims_encode_dial(number[0], dial));
    assert(felix_ims_encode_dial(number[1], dial));
    assert(felix_ims_encode_dial(number[2], dial));
    assert(dial[0] == 1 && dial[1] == 0 && dial[2] == 0);
    assert(dial[3] == 10 && dial[4] == 0);
    assert(!memcmp(dial + 5, "2025550100", 10));
    /* International E.164 (non-US) preserved verbatim; emergency rejected. */
    assert(felix_ims_encode_dial("+442079460000", dial));
    assert(dial[3] == 13 && dial[4] == 0);
    assert(!memcmp(dial + 5, "+442079460000", 13));
    assert(!felix_ims_encode_dial("911", dial));
    assert(!felix_ims_encode_dial("112", dial));
    assert(!felix_ims_encode_dial("+112", dial));
    assert(!felix_ims_encode_dial("11025550100", dial));
    assert(!felix_ims_encode_dial("202555010X", dial));

    assert(felix_ims_encode_answer(answer));
    assert(answer[0] == 1 && answer[2] == 1 && answer[4] == 0);
    assert(felix_ims_encode_hangup(0, hangup));
    assert(hangup[0] == 0 && hangup[1] == 1 && hangup[2] == 0);

    assert(felix_ims_encode_pdn(addresses, 1, pcscf, 3, dns, 2,
        pdn, sizeof(pdn), &pdn_len));
    assert(pdn_len == 711); /* live-tested triple IPv6 P-CSCF config */
    assert(pdn[0] == 2 && pdn[1] == 2);
    assert(pdn[22] == 17 && pdn[25] == 1);
    assert(pdn[28] == 35 && pdn[29] == 0);
    assert(pdn[39] == 0 && pdn[40] == 3);

    /* A dual-stack active context must emit the same IPv6-only request 105
     * as the live-tested standalone client. */
    assert(felix_ims_encode_pdn(dual_addresses, 2, dual_pcscf, 5,
        dual_dns, 4, pdn, sizeof(pdn), &pdn_len));
    assert(pdn_len == 711);
    assert(pdn[0] == 2 && pdn[1] == 2);
    assert(pdn[2] == 0 && pdn[3] == 0 && pdn[4] == 0 && pdn[5] == 0);
    assert(pdn[28] == 35 && pdn[29] == 0);
    assert(pdn[39] == 0 && pdn[40] == 3);

    assert(felix_ims_decode_registration(reg, sizeof(reg), &ri));
    assert(ri.state == 2 && ri.feature == 3 && ri.reason == 0);
    assert(!felix_ims_decode_registration(reg, 8, &ri));
    assert(felix_ims_decode_call_status(call, sizeof(call), &ci));
    assert(ci.type == 1 && ci.id == 0 && ci.state == 6);
    assert(ci.state_reason == 0 && ci.end_cause == 0 && !ci.has_sip_error_code && ci.sip_error_code == 0);
    assert(!felix_ims_decode_call_status(call, 4, &ci));

    /* Full non-multiparty RilIndCallStatus with SDP, party strings, and SIP 486. */
    {
        uint8_t full[64];
        size_t pos = 0;
        memset(full, 0, sizeof(full));
        full[pos++] = 1; full[pos++] = 0;   /* mCallType = 1 (voice) */
        full[pos++] = 2;                    /* mCallId = 2 */
        full[pos++] = 6;                    /* mCallState = 6 (disconnected) */
        full[pos++] = 0;                    /* mIsMultiParty = 0 */
        full[pos++] = 0;                    /* mUserCount = 0 */
        full[pos++] = 5;                    /* mStateReason = 5 */
        full[pos++] = 17;                   /* mEndCause = 17 (user busy) */
        full[pos++] = 0;                    /* mEccCategory = 0 */
        full[pos++] = 4; full[pos++] = 0;   /* mSdpLength = 4 */
        pos += 4;                           /* mSdpInfo */
        full[pos++] = 1; full[pos++] = 0;   /* mMediaDirection = 1 */
        full[pos++] = 3; full[pos++] = 0;   /* mConnPartyNumber len = 3 */
        pos += 3;                           /* mConnPartyNumber */
        full[pos++] = 0; full[pos++] = 0;   /* mRemoteSupportedMedia */
        full[pos++] = 0;                    /* mEcbm */
        full[pos++] = 2; full[pos++] = 0;   /* mCalledPartyNum len = 2 */
        pos += 2;                           /* mCalledPartyNum */
        pos += 4;                           /* mAudioQuality */
        pos += 1;                           /* reserved byte */
        full[pos++] = (uint8_t)(486 & 0xff);
        full[pos++] = (uint8_t)(486 >> 8);  /* mSipErrorCode = 486 */

        assert(felix_ims_decode_call_status(full, pos, &ci));
        assert(ci.type == 1 && ci.id == 2 && ci.state == 6);
        assert(ci.state_reason == 5 && ci.end_cause == 17);
        assert(ci.has_sip_error_code && ci.sip_error_code == 486);

        /* Truncated before mSipErrorCode still decodes state_reason/end_cause. */
        assert(felix_ims_decode_call_status(full, pos - 1, &ci));
        assert(ci.state_reason == 5 && ci.end_cause == 17);
        assert(!ci.has_sip_error_code && ci.sip_error_code == 0);
    }

    /* Multiparty RilIndCallStatus with 1 member and SIP 503. */
    {
        uint8_t mp[64];
        size_t pos = 0;
        memset(mp, 0, sizeof(mp));
        mp[pos++] = 1; mp[pos++] = 0;       /* mCallType = 1 */
        mp[pos++] = 1;                      /* mCallId = 1 */
        mp[pos++] = 6;                      /* mCallState = 6 */
        mp[pos++] = 1;                      /* mIsMultiParty = 1 */
        mp[pos++] = 1;                      /* mUserCount = 1 */
        mp[pos++] = 0; mp[pos++] = 0;       /* member flags */
        mp[pos++] = 2; mp[pos++] = 0;       /* member number len = 2 */
        pos += 2;                           /* member number */
        mp[pos++] = 3;                      /* mStateReason = 3 */
        mp[pos++] = 41;                     /* mEndCause = 41 */
        mp[pos++] = 0;                      /* mEccCategory = 0 */
        mp[pos++] = 0; mp[pos++] = 0;       /* mSdpLength = 0 */
        mp[pos++] = 0; mp[pos++] = 0;       /* mMediaDirection */
        mp[pos++] = 0; mp[pos++] = 0;       /* mConnPartyNumber len = 0 */
        mp[pos++] = 0; mp[pos++] = 0;       /* mRemoteSupportedMedia */
        mp[pos++] = 0;                      /* mEcbm */
        mp[pos++] = 0; mp[pos++] = 0;       /* mCalledPartyNum len = 0 */
        pos += 4;                           /* mAudioQuality */
        pos += 1;                           /* reserved byte */
        mp[pos++] = (uint8_t)(503 & 0xff);
        mp[pos++] = (uint8_t)(503 >> 8);    /* mSipErrorCode = 503 */

        assert(felix_ims_decode_call_status(mp, pos, &ci));
        assert(ci.id == 1 && ci.state == 6);
        assert(ci.state_reason == 3 && ci.end_cause == 41);
        assert(ci.has_sip_error_code && ci.sip_error_code == 503);

        /* Truncated inside multiparty member list must fail cleanly. */
        assert(!felix_ims_decode_call_status(mp, 10, &ci));
    }

    /* DEL_PDN_INFO (136), registration feedback (48), and CallRing (3010) tests. */
    {
        uint8_t del_pdn[FELIX_IMS_DEL_PDN_LEN];
        uint8_t fb[FELIX_IMS_REG_FEEDBACK_LEN];
        FelixImsRingInd ri;

        assert(felix_ims_encode_del_pdn(del_pdn));
        assert(del_pdn[0] == 1 && del_pdn[1] == 2 && del_pdn[2] == 0);

        assert(felix_ims_encode_reg_feedback(false, fb));
        assert(fb[0] == 0 && fb[4] == 0);
        assert(felix_ims_encode_reg_feedback(true, fb));
        assert(fb[0] == 1 && fb[1] == 0 && fb[4] == 1 && fb[7] == 0);

        /* Minimal 3010 without optional tail. */
        uint8_t ring_min[15];
        memset(ring_min, 0, sizeof(ring_min));
        ring_min[0] = 1; /* TYPE_VOICE */
        ring_min[2] = 3; /* call_id */
        ring_min[3] = 10; /* number_len */
        memcpy(ring_min + 5, "5550199999", 10);
        assert(felix_ims_decode_call_ring(ring_min, sizeof(ring_min), &ri));
        assert(ri.type == 1 && ri.id == 3 && ri.number_len == 10);
        assert(!ri.has_release_cause);

        /* Full 3010 with non-zero mCallReleaseCause (autodrop / invalid ring). */
        uint8_t ring_full[64];
        size_t p = 0;
        memset(ring_full, 0, sizeof(ring_full));
        ring_full[p++] = 1; ring_full[p++] = 0; /* mCallType = 1 */
        ring_full[p++] = 8;                     /* mCallId = 8 */
        ring_full[p++] = 4; ring_full[p++] = 0; /* mNumberLength = 4 */
        memcpy(ring_full + p, "1234", 4); p += 4;
        ring_full[p++] = 0; ring_full[p++] = 0; /* mSdpLength = 0 */
        ring_full[p++] = 0;                     /* mUssdLanguageCode */
        ring_full[p++] = 0;                     /* mUssdLength = 0 */
        ring_full[p++] = 0;                     /* mUssdAlertingPattern */
        ring_full[p++] = 0;                     /* mUssdServerInitiatedType */
        ring_full[p++] = 0;                     /* mIsFocus */
        ring_full[p++] = 0;                     /* mDisplayNameLength = 0 */
        ring_full[p++] = 0;                     /* mVerstat */
        p += 4;                                 /* mSipMsgDumpLength = 0 */
        ring_full[p++] = 1;                     /* mCallReleaseCause = 1 */
        assert(felix_ims_decode_call_ring(ring_full, p, &ri));
        assert(ri.type == 1 && ri.id == 8 && ri.number_len == 4);
        assert(ri.has_release_cause && ri.release_cause == 1);

        /* Truncated 3010 must fail cleanly. */
        assert(!felix_ims_decode_call_ring(ring_min, 4, &ri));
        assert(!felix_ims_decode_call_ring(ring_min, 10, &ri));
    }

    /* IMS recovery lifecycle tests: cold-boot init (including 136 error tolerance),
     * airplane mode / bearer loss invalidation, full re-init, and interrupted init. */
    {
        static const unsigned init_msgs[FELIX_IMS_INIT_STEPS] = {
            136, 138, 48, 45, 137, 104, 104
        };
        FelixImsLifecycle st;
        memset(&st, 0, sizeof(st));

        /* 1. Cold-boot sequence: 136 returning error (no prior PDN) must still advance. */
        st.pending_msg = 136;
        assert(felix_ims_lifecycle_on_init_response(&st, 136, 1));
        assert(st.init_step == 1 && !st.fault);
        for (unsigned i = 1; i < FELIX_IMS_INIT_STEPS; i++) {
            st.pending_msg = init_msgs[i];
            assert(felix_ims_lifecycle_on_init_response(&st, init_msgs[i], 0));
            assert(st.init_step == i + 1);
            assert(!st.fault);
        }
        st.pending_msg = 105;
        assert(!felix_ims_lifecycle_on_init_response(&st, 105, 0));
        assert(st.initialized && st.pdn_acked && !st.fault);
        st.cp_registered = true;
        st.registration_seen = true;

        /* 2. Airplane mode / indication 1002 + bearer loss resets full init. */
        felix_ims_lifecycle_invalidate(&st);
        assert(st.init_step == 0 && !st.initialized && !st.pdn_acked);
        assert(!st.cp_registered && !st.registration_seen && !st.fault);
        assert(!st.reinit_pending);

        /* 3. After bearer returns, full 136->138->48->45->137->104->104->105 runs again. */
        for (unsigned i = 0; i < FELIX_IMS_INIT_STEPS; i++) {
            st.pending_msg = init_msgs[i];
            assert(felix_ims_lifecycle_on_init_response(&st, init_msgs[i], 0));
            assert(st.init_step == i + 1);
        }
        st.pending_msg = 105;
        assert(!felix_ims_lifecycle_on_init_response(&st, 105, 0));
        assert(st.initialized && st.pdn_acked && !st.fault);

        /* 4. Interrupted initialization (airplane mode mid-48 with radio-off error)
         * must NOT latch a permanent fault and must restart cleanly from step 0. */
        felix_ims_lifecycle_invalidate(&st);
        st.pending_msg = 136;
        assert(felix_ims_lifecycle_on_init_response(&st, 136, 0));
        assert(st.init_step == 1);
        st.pending_msg = 138;
        assert(felix_ims_lifecycle_on_init_response(&st, 138, 0));
        assert(st.init_step == 2);
        st.pending_msg = 48;
        felix_ims_lifecycle_invalidate(&st); /* interrupted while 48 in flight */
        assert(st.reinit_pending && st.init_step == 0 && !st.fault);
        assert(felix_ims_lifecycle_on_init_response(&st, 48, 2)); /* stale radio-off error */
        assert(!st.reinit_pending && st.init_step == 0 && !st.fault);

        /* 5. Timeout of an invalidated in-flight init request is absorbed cleanly. */
        st.pending_msg = 104;
        felix_ims_lifecycle_invalidate(&st);
        assert(felix_ims_lifecycle_on_timeout(&st));
        assert(!st.reinit_pending && st.init_step == 0 && !st.fault);

        /* 6. Dying-bearer race (exact Cycle 2 bug): 1002(radio off) arrives while
         * old IMS bearer is still listed (1 calls). Must NOT allow init until the
         * old bearer drops (0 calls) and a new bearer (or 1002 ON) arrives. */
        for (unsigned cycle = 0; cycle < 4; cycle++) {
            felix_ims_lifecycle_on_radio_off(&st);
            assert(st.radio_off && !st.bearer_dropped);
            /* Dying old bearer still present -> MUST block init! */
            assert(!felix_ims_lifecycle_can_init(&st, true));
            /* Old bearer drops (0 calls). */
            felix_ims_lifecycle_on_bearer_lost(&st);
            assert(st.radio_off && st.bearer_dropped);
            assert(!felix_ims_lifecycle_can_init(&st, false));
            /* On even cycles 1002(ON) arrives first; on odd cycles new bearer arrives first. */
            if (cycle % 2 == 0) {
                felix_ims_lifecycle_on_radio_on(&st);
                assert(!st.radio_off && !st.bearer_dropped);
            }
            assert(felix_ims_lifecycle_can_init(&st, true));
            assert(!st.radio_off && !st.bearer_dropped);
            /* Full 136->138->48->45->137->104->104->105 runs cleanly on every cycle. */
            for (unsigned i = 0; i < FELIX_IMS_INIT_STEPS; i++) {
                st.pending_msg = init_msgs[i];
                assert(felix_ims_lifecycle_on_init_response(&st, init_msgs[i], 0));
                assert(st.init_step == i + 1 && !st.fault);
            }
            st.pending_msg = 105;
            assert(!felix_ims_lifecycle_on_init_response(&st, 105, 0));
            assert(st.initialized && st.pdn_acked && !st.fault);
        }

        /* 7. Repeated invalidation + delayed response from previous session. */
        st.pending_msg = 138;
        felix_ims_lifecycle_on_radio_off(&st);
        felix_ims_lifecycle_on_bearer_lost(&st);
        assert(st.reinit_pending && st.radio_off && st.bearer_dropped);
        /* Delayed response 138 arrives while radio is still off -> absorbed. */
        assert(felix_ims_lifecycle_on_init_response(&st, 138, 0));
        assert(!st.reinit_pending && st.init_step == 0 && !st.fault);
        /* Still cannot init without a new PDN. */
        assert(!felix_ims_lifecycle_can_init(&st, false));

        /* 8. Graceful pre-offline shutdown (103 -> 3012 -> 136 -> 138 -> 48(0)),
         * error fallback, 3012 timeout fallback, and rapid toggle cancellation. */
        {
            uint8_t dereg[FELIX_IMS_DEREG_LEN];
            assert(felix_ims_encode_dereg(dereg));
            assert(dereg[0] == 2 && dereg[1] == 126 && dereg[2] == 0 && dereg[3] == 0);

            /* 8a. Full happy-path graceful offline while registered. */
            memset(&st, 0, sizeof(st));
            st.initialized = true;
            st.pdn_acked = true;
            st.cp_registered = true;
            assert(felix_ims_offline_begin(&st) == FELIX_OFFLINE_DEREG);
            assert(!felix_ims_lifecycle_can_init(&st, true));
            st.pending_msg = 103;
            assert(felix_ims_offline_on_response(&st, 103, 0) == FELIX_OFFLINE_WAIT_3012);
            /* Still registered 3012 keeps waiting; deregistered 3012 advances. */
            assert(felix_ims_offline_on_3012(&st, 2) == FELIX_OFFLINE_WAIT_3012);
            assert(felix_ims_offline_on_3012(&st, 1) == FELIX_OFFLINE_DEL_PDN);
            assert(!st.cp_registered);
            st.pending_msg = 136;
            assert(felix_ims_offline_on_response(&st, 136, 0) == FELIX_OFFLINE_STACK_STOP);
            st.pending_msg = 138;
            assert(felix_ims_offline_on_response(&st, 138, 0) == FELIX_OFFLINE_CLEAR_REG);
            st.pending_msg = 48;
            assert(felix_ims_offline_on_response(&st, 48, 0) == FELIX_OFFLINE_IDLE);

            /* 8b. Failed 103 must NOT block offline; falls through 136->138->48. */
            memset(&st, 0, sizeof(st));
            st.initialized = true;
            st.pdn_acked = true;
            st.cp_registered = true;
            assert(felix_ims_offline_begin(&st) == FELIX_OFFLINE_DEREG);
            st.pending_msg = 103;
            assert(felix_ims_offline_on_response(&st, 103, 1) == FELIX_OFFLINE_DEL_PDN);
            st.pending_msg = 136;
            assert(felix_ims_offline_on_response(&st, 136, 1) == FELIX_OFFLINE_STACK_STOP);
            st.pending_msg = 138;
            assert(felix_ims_offline_on_response(&st, 138, 1) == FELIX_OFFLINE_CLEAR_REG);
            st.pending_msg = 48;
            assert(felix_ims_offline_on_response(&st, 48, 1) == FELIX_OFFLINE_IDLE);

            /* 8c. 3012 timeout fallback advances to DEL_PDN. */
            memset(&st, 0, sizeof(st));
            st.initialized = true;
            st.pdn_acked = true;
            st.cp_registered = true;
            assert(felix_ims_offline_begin(&st) == FELIX_OFFLINE_DEREG);
            st.pending_msg = 103;
            assert(felix_ims_offline_on_response(&st, 103, 0) == FELIX_OFFLINE_WAIT_3012);
            assert(felix_ims_offline_on_dereg_timeout(&st) == FELIX_OFFLINE_DEL_PDN);

            /* 8d. Rapid cancel mid-103 marks reinit_pending to absorb delayed response. */
            memset(&st, 0, sizeof(st));
            st.initialized = true;
            st.pdn_acked = true;
            st.cp_registered = true;
            assert(felix_ims_offline_begin(&st) == FELIX_OFFLINE_DEREG);
            st.pending_msg = 103;
            felix_ims_offline_cancel(&st);
            assert(st.offline_phase == FELIX_OFFLINE_IDLE && st.reinit_pending);
            assert(!st.initialized && !st.pdn_acked && !st.cp_registered);

            /* 9. Premature CS RIL dial guard (reproduces 22:42:53 / 22:43:38):
             * ordinary numbers are blocked while IMS init or 3012 wait is active,
             * while emergency numbers, shortcodes, and faulted/unregistered fallback
             * are never blocked. */
            memset(&st, 0, sizeof(st));
            st.init_step = 5; /* mid-104 */
            assert(felix_ims_should_block_cs_dial(&st, false, false, "2025550123"));
            assert(felix_ims_should_block_cs_dial(&st, false, false, "+12025550123"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "911"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "112"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "*611"));

            /* Post-105 waiting for 3012 state=2 (22:42:52 -> 22:42:53 window). */
            st.init_step = FELIX_IMS_INIT_STEPS;
            st.initialized = true;
            st.pdn_acked = true;
            st.cp_registered = false;
            assert(felix_ims_should_block_cs_dial(&st, false, true, "2025550123"));
            assert(!felix_ims_should_block_cs_dial(&st, false, true, "911"));

            /* Once 3012 state=2 arrives, request 48(1,1) is sent: not yet
             * registered until 48 is ACKed, and CS fallback remains blocked
             * for ordinary numbers (reproduces d46a2250 Cycles 6 & 8). */
            st.cp_registered = true;
            st.reg_feedback_sent = false;
            st.pending_msg = 48;
            assert(!felix_ims_lifecycle_is_registered(&st));
            assert(felix_ims_should_block_cs_dial(&st, false, false, "2025550123"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "911"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "*611"));

            /* After response 48 error 0: registered=true, transport idle, and
             * any transient decline (e.g. pending 102 hangup) still blocks CS
             * RIL fallback for ordinary numbers while allowing 911 and *611. */
            st.pending_msg = 0;
            st.reg_feedback_sent = true;
            assert(felix_ims_lifecycle_is_registered(&st));
            assert(felix_ims_should_block_cs_dial(&st, false, false, "2025550123"));
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "911"));
            st.pending_msg = 102;
            assert(felix_ims_should_block_cs_dial(&st, false, false, "2025550123"));
            st.pending_msg = 0;

            /* If IMS faults, radio is off, or retries exhausted (unregistered
             * & idle), legitimate CS fallback is allowed. */
            st.cp_registered = false;
            st.reg_feedback_sent = false;
            st.init_step = 0;
            st.pdn_acked = false;
            assert(!felix_ims_should_block_cs_dial(&st, false, false, "2025550123"));
            st.pdn_acked = true;
            st.fault = true;
            assert(!felix_ims_should_block_cs_dial(&st, false, true, "2025550123"));
            st.fault = false;
            st.radio_off = true;
            assert(!felix_ims_should_block_cs_dial(&st, false, true, "2025550123"));

            /* 10. End-to-end multi-cycle trace replay (reproduces d46a2250
             * Cycles 1-8 including rapid airplane-mode toggles, premature dial
             * during 105->3012 and during 3012->48(1,1), and airplane mode ON
             * while 48(1,1) is still in flight). */
            {
                static const unsigned init_msgs[FELIX_IMS_INIT_STEPS] = {
                    136, 138, 48, 45, 137, 104, 104
                };
                memset(&st, 0, sizeof(st));
                for (unsigned cycle = 0; cycle < 3; cycle++) {
                    /* Fresh bearer after radio ON. */
                    assert(felix_ims_lifecycle_can_init(&st, true));
                    for (unsigned step = 0; step < FELIX_IMS_INIT_STEPS; step++) {
                        st.pending_msg = init_msgs[step];
                        assert(!felix_ims_lifecycle_is_registered(&st));
                        assert(felix_ims_should_block_cs_dial(&st, false, false,
                            "2025550123"));
                        assert(!felix_ims_should_block_cs_dial(&st, false, false,
                            "911"));
                        assert(felix_ims_lifecycle_on_init_response(&st,
                            init_msgs[step], 0));
                    }
                    assert(st.init_step == FELIX_IMS_INIT_STEPS);

                    /* Request 105 -> response 105 error 0. */
                    st.pending_msg = 105;
                    assert(felix_ims_should_block_cs_dial(&st, false, false,
                        "2025550123"));
                    assert(!felix_ims_lifecycle_on_init_response(&st, 105, 0));
                    assert(st.initialized && st.pdn_acked);
                    assert(!felix_ims_lifecycle_is_registered(&st));

                    /* Premature dial between 105 ACK and 3012 state=2. */
                    assert(felix_ims_should_block_cs_dial(&st, false, true,
                        "2025550123"));

                    /* 3012 state=2 arrives -> 48(1,1) sent. */
                    st.cp_registered = true;
                    st.registration_seen = true;
                    st.pending_msg = 48;
                    /* 7ms-15ms race window before response 48: NOT registered
                     * yet, ordinary CS fallback MUST be blocked. */
                    assert(!felix_ims_lifecycle_is_registered(&st));
                    assert(felix_ims_should_block_cs_dial(&st, false, false,
                        "2025550123"));

                    if (cycle == 1) {
                        /* Airplane mode toggled ON during 48(1,1) in flight! */
                        assert(felix_ims_offline_begin(&st) ==
                            FELIX_OFFLINE_WAIT_PENDING);
                        /* Response 48 arrives -> advances to DEREG (103). */
                        assert(felix_ims_offline_on_response(&st, 48, 0) ==
                            FELIX_OFFLINE_DEREG);
                    } else {
                        /* Response 48 arrives -> NOW registered and idle. */
                        st.pending_msg = 0;
                        st.reg_feedback_sent = true;
                        assert(felix_ims_lifecycle_is_registered(&st));
                        /* Airplane mode ON from registered state. */
                        assert(felix_ims_offline_begin(&st) ==
                            FELIX_OFFLINE_DEREG);
                    }

                    /* Graceful teardown: 103 -> 3012(1) -> 136 -> 138 -> 48(0). */
                    st.pending_msg = 103;
                    assert(felix_ims_offline_on_response(&st, 103, 0) ==
                        FELIX_OFFLINE_WAIT_3012);
                    assert(felix_ims_offline_on_3012(&st, 1) ==
                        FELIX_OFFLINE_DEL_PDN);
                    st.pending_msg = 136;
                    assert(felix_ims_offline_on_response(&st, 136, 0) ==
                        FELIX_OFFLINE_STACK_STOP);
                    st.pending_msg = 138;
                    assert(felix_ims_offline_on_response(&st, 138, 0) ==
                        FELIX_OFFLINE_CLEAR_REG);
                    st.pending_msg = 48;
                    assert(felix_ims_offline_on_response(&st, 48, 0) ==
                        FELIX_OFFLINE_IDLE);

                    /* Radio-off + dying bearer ignored + bearer drop + radio-on. */
                    felix_ims_lifecycle_on_radio_off(&st);
                    assert(!felix_ims_lifecycle_is_registered(&st));
                    assert(!felix_ims_lifecycle_can_init(&st, true));
                    felix_ims_lifecycle_on_bearer_lost(&st);
                    felix_ims_lifecycle_on_radio_on(&st);
                }

                /* Cancel mid-WAIT_PENDING (pending 105) marks reinit_pending. */
                memset(&st, 0, sizeof(st));
                st.init_step = FELIX_IMS_INIT_STEPS;
                st.pending_msg = 105;
                assert(felix_ims_offline_begin(&st) ==
                    FELIX_OFFLINE_WAIT_PENDING);
                felix_ims_offline_cancel(&st);
                assert(st.offline_phase == FELIX_OFFLINE_IDLE &&
                    st.reinit_pending);
                assert(felix_ims_lifecycle_on_init_response(&st, 105, 0));
                assert(!st.reinit_pending && st.init_step == 0);
            }
        }
    }
    return 0;
}
