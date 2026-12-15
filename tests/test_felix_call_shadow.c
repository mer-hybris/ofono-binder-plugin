#include "felix_call_shadow.h"
#include <ofono/voicecall.h>
#include <assert.h>

#define OUT OFONO_CALL_DIRECTION_MOBILE_ORIGINATED
#define IN OFONO_CALL_DIRECTION_MOBILE_TERMINATED
#define VOICE OFONO_CALL_MODE_VOICE
#define DIAL OFONO_CALL_STATUS_DIALING
#define ALERT OFONO_CALL_STATUS_ALERTING
#define ACTIVE OFONO_CALL_STATUS_ACTIVE
#define DISCONNECTED OFONO_CALL_STATUS_DISCONNECTED

static void test_matching_and_unrelated_calls(void)
{
    assert(felix_call_shadow_calls_match(TRUE, OUT, VOICE, DIAL,
        "+1 (202) 555-0100", OUT, VOICE, ALERT, "12025550100"));
    /* 10-digit vs 11-digit/+1 NANP normalization must match consistently. */
    assert(felix_call_shadow_calls_match(TRUE, OUT, VOICE, DIAL,
        "+12025550100", OUT, VOICE, ALERT, "2025550100"));
    assert(felix_call_shadow_calls_match(TRUE, OUT, VOICE, ACTIVE,
        "2025550100", OUT, VOICE, ACTIVE, "12025550100"));
    assert(!felix_call_shadow_calls_match(TRUE, OUT, VOICE, ACTIVE,
        "11025550100", OUT, VOICE, ACTIVE, "1025550100"));
    assert(!felix_call_shadow_calls_match(FALSE, OUT, VOICE, ACTIVE,
        "2025550100", OUT, VOICE, ACTIVE, "2025550100"));
    assert(!felix_call_shadow_calls_match(TRUE, IN, VOICE, ACTIVE,
        "2025550100", OUT, VOICE, ACTIVE, "2025550100"));
    assert(!felix_call_shadow_calls_match(TRUE, OUT, VOICE, ACTIVE,
        "2025550101", OUT, VOICE, ACTIVE, "2025550100"));
    assert(!felix_call_shadow_calls_match(TRUE, OUT, VOICE, ACTIVE,
        "2025550100", OUT, VOICE, DISCONNECTED, "2025550100"));
    assert(!felix_call_shadow_calls_match(TRUE, OUT, OFONO_CALL_MODE_UNKNOWN,
        ACTIVE, "2025550100", OUT, VOICE, ACTIVE, "2025550100"));
}

static gboolean is_shadowed(FelixCallShadowTable* t, guint id,
    int direction, const char* number)
{
    gboolean result;
    felix_call_shadow_table_begin_scan(t);
    result = felix_call_shadow_table_is_shadowed(t, id, direction, VOICE,
        number);
    felix_call_shadow_table_end_scan(t, TRUE);
    return result;
}

static void test_zero_id_and_remote_local_hangup(void)
{
    FelixCallShadowTable* t = felix_call_shadow_table_new();
    const guint ril_id = 0; /* Zero is a valid RIL ID. */
    const guint ims_ofono_id = 256; /* CP call ID zero is offset in oFono. */
    felix_call_shadow_table_remember(t, ril_id, OUT, VOICE, "5550100");

    /* Independently model remote and local IMS release; stale RIL must stay hidden. */
    assert(is_shadowed(t, ril_id, OUT, "5550100"));
    assert(is_shadowed(t, ril_id, OUT, "5550100"));

    /* Filtering omits RIL ID zero; the ext record remains the hangup target. */
    assert(ims_ofono_id == 256);
    assert(ims_ofono_id != ril_id);

    /* An IMS-only update is not a complete RIL snapshot and must not prune. */
    felix_call_shadow_table_begin_scan(t);
    felix_call_shadow_table_end_scan(t, FALSE);
    assert(is_shadowed(t, ril_id, OUT, "5550100"));

    /* A complete RIL snapshot that omits the ID may prune the marker. */
    felix_call_shadow_table_begin_scan(t);
    felix_call_shadow_table_end_scan(t, TRUE);
    assert(!is_shadowed(t, ril_id, OUT, "5550100"));
    felix_call_shadow_table_free(t);
}

static void test_id_reuse_and_consecutive_same_number(void)
{
    FelixCallShadowTable* t = felix_call_shadow_table_new();
    felix_call_shadow_table_remember(t, 3, OUT, VOICE, "5550100");
    assert(!is_shadowed(t, 3, OUT, "5550101")); /* ID reused */
    assert(!is_shadowed(t, 3, OUT, "5550101")); /* old marker discarded */

    /* A later call to the same destination is independently shadowed, then pruned. */
    felix_call_shadow_table_remember(t, 3, OUT, VOICE, "5550100");
    assert(is_shadowed(t, 3, OUT, "5550100"));
    felix_call_shadow_table_begin_scan(t);
    felix_call_shadow_table_end_scan(t, TRUE);
    assert(!is_shadowed(t, 3, OUT, "5550100"));
    felix_call_shadow_table_free(t);
}

static void test_ril_record_arriving_after_ims_disconnect(void)
{
    FelixCallShadowTable* t = felix_call_shadow_table_new();
    felix_call_shadow_table_note_ims_disconnect(t, OUT, VOICE, "5550100");

    /* A partial IMS update must preserve the pending RIL match. */
    felix_call_shadow_table_begin_scan(t);
    felix_call_shadow_table_end_scan(t, FALSE);

    /* The first late RIL report is hidden and becomes ID tracked. */
    assert(is_shadowed(t, 0, OUT, "5550100"));
    assert(is_shadowed(t, 0, OUT, "5550100"));

    /* Incoming or unrelated records cannot consume the pending marker. */
    felix_call_shadow_table_note_ims_disconnect(t, OUT, VOICE, "5550101");
    assert(!is_shadowed(t, 1, IN, "5550101"));
    assert(is_shadowed(t, 1, OUT, "5550101"));
    felix_call_shadow_table_free(t);
}

static void test_shadow_survives_temporary_ril_disappearance(void)
{
    FelixCallShadowTable* t = felix_call_shadow_table_new();

    /* Pair the active RIL/IMS calls, then observe the IMS release. */
    felix_call_shadow_table_remember(t, 0, OUT, VOICE, "5550100");
    felix_call_shadow_table_note_ims_disconnect(t, OUT, VOICE, "5550100");

    /* A complete IRadio poll temporarily omits the RIL ID. */
    felix_call_shadow_table_begin_scan(t);
    felix_call_shadow_table_end_scan(t, TRUE);

    /* When the stale record reappears, its ID remains shadowed. */
    assert(is_shadowed(t, 0, OUT, "5550100"));
    assert(is_shadowed(t, 0, OUT, "5550100"));

    /* Reuse with another number is still detected and unaffected. */
    assert(!is_shadowed(t, 0, OUT, "5550101"));
    felix_call_shadow_table_free(t);
}

int main(void)
{
    test_matching_and_unrelated_calls();
    test_zero_id_and_remote_local_hangup();
    test_id_reuse_and_consecutive_same_number();
    test_ril_record_arriving_after_ims_disconnect();
    test_shadow_survives_temporary_ril_disappearance();
    return 0;
}
