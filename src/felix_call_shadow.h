/* Call-list de-duplication for the felix IMS/IRadio dual reporting case. */
#ifndef FELIX_CALL_SHADOW_H
#define FELIX_CALL_SHADOW_H

#include <glib.h>

typedef struct felix_call_shadow_table FelixCallShadowTable;

FelixCallShadowTable* felix_call_shadow_table_new(void);
void felix_call_shadow_table_free(FelixCallShadowTable* table);
void felix_call_shadow_table_clear(FelixCallShadowTable* table);
void felix_call_shadow_table_remember(FelixCallShadowTable* table, guint id,
    int direction, int type, const char* number);
guint felix_call_shadow_table_note_ims_disconnect(FelixCallShadowTable* table,
    int direction, int type, const char* number);
void felix_call_shadow_table_begin_scan(FelixCallShadowTable* table);
gboolean felix_call_shadow_table_is_shadowed(FelixCallShadowTable* table,
    guint id, int direction, int type, const char* number);
void felix_call_shadow_table_end_scan(FelixCallShadowTable* table,
    gboolean prune_missing);
gboolean felix_call_shadow_numbers_equal(const char* a, const char* b);
gboolean felix_call_shadow_calls_match(gboolean ims_required,
    int radio_direction, int radio_type, int radio_status,
    const char* radio_number, int ims_direction, int ims_type, int ims_status,
    const char* ims_number);

#endif
