#include "felix_call_shadow.h"
#include <ofono/voicecall.h>
#include <string.h>

typedef struct felix_call_shadow {
    int direction;
    int type;
    char* number;
    gint64 retain_until;
} FelixCallShadow;

typedef struct felix_recent_ims_call {
    int direction;
    int type;
    char* number;
    gint64 expires;
} FelixRecentImsCall;

struct felix_call_shadow_table {
    GHashTable* records;
    GHashTable* seen;
    GQueue recent_ims;
};

#define FELIX_RECENT_IMS_SHADOW_US (30 * G_USEC_PER_SEC)
#define FELIX_RECENT_IMS_SHADOW_LIMIT 16

static void felix_call_shadow_free(gpointer data)
{
    FelixCallShadow* shadow = data;
    g_free(shadow->number);
    g_free(shadow);
}

static void felix_recent_ims_call_free(FelixRecentImsCall* call)
{
    g_free(call->number);
    g_free(call);
}

static void felix_recent_ims_prune(FelixCallShadowTable* table, gint64 now)
{
    GList* l;
    for (l = table->recent_ims.head; l; ) {
        GList* next = l->next;
        FelixRecentImsCall* call = l->data;
        if (call->expires <= now) {
            g_queue_delete_link(&table->recent_ims, l);
            felix_recent_ims_call_free(call);
        }
        l = next;
    }
    while (g_queue_get_length(&table->recent_ims) >=
        FELIX_RECENT_IMS_SHADOW_LIMIT) {
        felix_recent_ims_call_free(g_queue_pop_head(&table->recent_ims));
    }
}

static void felix_call_shadow_table_remember_until(
    FelixCallShadowTable* table, guint id, int direction, int type,
    const char* number, gint64 retain_until)
{
    FelixCallShadow* shadow = g_new0(FelixCallShadow, 1);
    shadow->direction = direction;
    shadow->type = type;
    shadow->number = g_strdup(number);
    shadow->retain_until = retain_until;
    g_hash_table_replace(table->records, GUINT_TO_POINTER(id + 1), shadow);
}

static gsize felix_call_shadow_normalize_digits(const char* src, char* out,
    gsize cap)
{
    gsize n = 0;
    if (!src) return 0;
    for (; *src; src++) {
        if (g_ascii_isdigit(*src)) {
            if (n >= cap) return 0;
            out[n++] = *src;
        }
    }
    /* Normalize 11-digit NANP (1 + NXX-NXXXXXX) to 10-digit NANP so
     * "+1XXXXXXXXXX", "1XXXXXXXXXX", and "XXXXXXXXXX" match consistently. */
    if (n == 11 && out[0] == '1' && out[1] >= '2' && out[1] <= '9' &&
        out[4] >= '2' && out[4] <= '9') {
        memmove(out, out + 1, 10);
        n = 10;
    }
    return n;
}

gboolean felix_call_shadow_numbers_equal(const char* a, const char* b)
{
    char da[64], db[64];
    gsize na, nb;
    if (!a || !b) return FALSE;
    na = felix_call_shadow_normalize_digits(a, da, sizeof(da));
    nb = felix_call_shadow_normalize_digits(b, db, sizeof(db));
    return na > 0 && na == nb && memcmp(da, db, na) == 0;
}

static gboolean felix_call_shadow_ongoing(int status)
{
    return status == OFONO_CALL_STATUS_DIALING ||
        status == OFONO_CALL_STATUS_ALERTING ||
        status == OFONO_CALL_STATUS_ACTIVE || status == OFONO_CALL_STATUS_HELD;
}

gboolean felix_call_shadow_calls_match(gboolean ims_required,
    int radio_direction, int radio_type, int radio_status,
    const char* radio_number, int ims_direction, int ims_type, int ims_status,
    const char* ims_number)
{
    return ims_required && radio_type == OFONO_CALL_MODE_VOICE &&
        ims_type == OFONO_CALL_MODE_VOICE &&
        radio_direction == OFONO_CALL_DIRECTION_MOBILE_ORIGINATED &&
        ims_direction == OFONO_CALL_DIRECTION_MOBILE_ORIGINATED &&
        felix_call_shadow_ongoing(radio_status) &&
        felix_call_shadow_ongoing(ims_status) &&
        felix_call_shadow_numbers_equal(radio_number, ims_number);
}

FelixCallShadowTable* felix_call_shadow_table_new(void)
{
    FelixCallShadowTable* table = g_new0(FelixCallShadowTable, 1);
    table->records = g_hash_table_new_full(g_direct_hash, g_direct_equal,
        NULL, felix_call_shadow_free);
    table->seen = g_hash_table_new(g_direct_hash, g_direct_equal);
    return table;
}

void felix_call_shadow_table_free(FelixCallShadowTable* table)
{
    if (table) {
        FelixRecentImsCall* call;
        while ((call = g_queue_pop_head(&table->recent_ims)) != NULL)
            felix_recent_ims_call_free(call);
        g_hash_table_destroy(table->seen);
        g_hash_table_destroy(table->records);
        g_free(table);
    }
}

void felix_call_shadow_table_clear(FelixCallShadowTable* table)
{
    FelixRecentImsCall* call;
    while ((call = g_queue_pop_head(&table->recent_ims)) != NULL)
        felix_recent_ims_call_free(call);
    g_hash_table_remove_all(table->seen);
    g_hash_table_remove_all(table->records);
}

guint felix_call_shadow_table_note_ims_disconnect(FelixCallShadowTable* table,
    int direction, int type, const char* number)
{
    guint retained = 0;
    if (number && *number) {
        FelixRecentImsCall* call = g_new0(FelixRecentImsCall, 1);
        const gint64 now = g_get_monotonic_time();
        GHashTableIter iter;
        gpointer key, value;
        felix_recent_ims_prune(table, now);
        call->direction = direction;
        call->type = type;
        call->number = g_strdup(number);
        call->expires = now + FELIX_RECENT_IMS_SHADOW_US;

        /* A matching RIL record may disappear for one poll and then reappear
         * after the IMS release. Keep its ID tombstoned for the same short
         * window as late-arriving records. A different number on that ID
         * still clears the tombstone immediately as normal ID reuse. */
        g_hash_table_iter_init(&iter, table->records);
        while (g_hash_table_iter_next(&iter, &key, &value)) {
            FelixCallShadow* shadow = value;
            if (shadow->direction == direction && shadow->type == type &&
                felix_call_shadow_numbers_equal(shadow->number, number)) {
                shadow->retain_until = call->expires;
                retained++;
            }
        }
        g_queue_push_tail(&table->recent_ims, call);
    }
    return retained;
}

void felix_call_shadow_table_remember(FelixCallShadowTable* table, guint id,
    int direction, int type, const char* number)
{
    felix_call_shadow_table_remember_until(table, id, direction, type,
        number, 0);
}

void felix_call_shadow_table_begin_scan(FelixCallShadowTable* table)
{
    g_hash_table_remove_all(table->seen);
}

gboolean felix_call_shadow_table_is_shadowed(FelixCallShadowTable* table,
    guint id, int direction, int type, const char* number)
{
    gpointer key = GUINT_TO_POINTER(id + 1);
    FelixCallShadow* shadow = g_hash_table_lookup(table->records, key);
    GList* l;
    g_hash_table_add(table->seen, key);
    if (shadow) {
        if (shadow->retain_until && shadow->retain_until <=
            g_get_monotonic_time()) {
            g_hash_table_remove(table->records, key);
            shadow = NULL;
        }
    }
    if (shadow) {
        if (shadow->direction == direction && shadow->type == type &&
            felix_call_shadow_numbers_equal(shadow->number, number)) return TRUE;
        /* Same modem ID now identifies a different call. */
        g_hash_table_remove(table->records, key);
    }
    /* RIL may publish its stale call record only after IMS reports release. */
    felix_recent_ims_prune(table, g_get_monotonic_time());
    for (l = table->recent_ims.head; l; ) {
        GList* next = l->next;
        FelixRecentImsCall* recent = l->data;
        if (recent->direction == direction && recent->type == type &&
            felix_call_shadow_numbers_equal(recent->number, number)) {
            felix_call_shadow_table_remember_until(table, id, direction,
                type, number, recent->expires);
            g_queue_delete_link(&table->recent_ims, l);
            felix_recent_ims_call_free(recent);
            return TRUE;
        }
        l = next;
    }
    return FALSE;
}

void felix_call_shadow_table_end_scan(FelixCallShadowTable* table,
    gboolean prune_missing)
{
    GHashTableIter iter;
    gpointer key, value;
    const gint64 now = g_get_monotonic_time();
    if (!prune_missing) return;
    g_hash_table_iter_init(&iter, table->records);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        FelixCallShadow* shadow = value;
        if (!g_hash_table_contains(table->seen, key) &&
            (!shadow->retain_until || shadow->retain_until <= now))
            g_hash_table_iter_remove(&iter);
    }
}
