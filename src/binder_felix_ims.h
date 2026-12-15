#ifndef BINDER_FELIX_IMS_H
#define BINDER_FELIX_IMS_H

#include "binder_ext_types.h"

void binder_felix_ims_register(void);

typedef void (*BinderFelixOfflineDoneFunc)(gpointer user_data);

/* Starts bounded graceful IMS teardown (103 -> 136 -> 138 -> 48(0)) before
 * radio power-off. Returns TRUE if asynchronous teardown was started and
 * done(user_data) will be invoked; FALSE if caller should proceed immediately. */
gboolean binder_felix_ims_prepare_offline(
    BinderExtSlot* slot,
    BinderFelixOfflineDoneFunc done,
    gpointer user_data);

/* Cancels any in-progress graceful offline teardown (e.g. rapid toggle back
 * online or modem removal). Does not invoke the previous done callback. */
void binder_felix_ims_cancel_offline(
    BinderExtSlot* slot);

/* Returns TRUE if an ordinary non-emergency CS RIL dial should be rejected
 * temporarily because felix-ims is actively initializing or awaiting 3012. */
gboolean binder_felix_ims_should_block_cs_dial(
    BinderExtCall* call,
    const char* number);

#endif
