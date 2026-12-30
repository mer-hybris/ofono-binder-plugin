/*
 *  oFono - Open Source Telephony - binder based adaptation
 *
 *  Copyright (C) 2026 Jolla Mobile Ltd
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

#include "binder_data.c"

static char test_apn[] = "internet";

void
ofono_dbg(
    const struct ofono_debug_desc* desc,
    const char* format,
    ...)
{
}

static
void
test_lookup(
    void)
{
    BinderDataObject self = { 0 };
    BinderDataCall call = {
        .cid = 1,
        .active = RADIO_DATA_CALL_ACTIVE,
        .status = RADIO_DATA_CALL_FAIL_NONE,
        .ifname = "test0"
    };
    BinderDataCallInfo info = { .apn = test_apn };
    BinderDataRequestDeact deact = {
        .req.flags = DATA_REQUEST_FLAG_DEACTIVATE,
        .cid = call.cid
    };
    BinderDataRequest queued = { .next = &deact.req };
    GSList list = { .data = &call };

    self.pub.calls = &list;
    self.call_info = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_hash_table_insert(self.call_info, GINT_TO_POINTER(call.cid), &info);
    g_assert(binder_data_call_find_apn(&self.pub, test_apn) == &call);

    call.active = RADIO_DATA_CALL_INACTIVE;
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    call.active = RADIO_DATA_CALL_DORMANT;
    g_assert(binder_data_call_find_apn(&self.pub, test_apn) == &call);

    call.status = RADIO_DATA_CALL_FAIL_UNSPECIFIED;
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    call.status = RADIO_DATA_CALL_FAIL_NONE;
    call.ifname = NULL;
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    call.ifname = "";
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    call.ifname = "test0";

    self.req_queue = &queued;
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    self.req_queue = NULL;
    self.pending_req = &deact.req;
    g_assert(!binder_data_call_find_apn(&self.pub, test_apn));
    deact.cid++;
    g_assert(binder_data_call_find_apn(&self.pub, test_apn) == &call);
    deact.cid--;
    self.pending_req = NULL;
    g_assert(binder_data_call_find_apn(&self.pub, test_apn) == &call);

    g_hash_table_destroy(self.call_info);
}

static
void
test_replace(
    void)
{
    BinderDataObject self = { 0 };
    BinderDataCall call = {
        .cid = 1,
        .active = RADIO_DATA_CALL_INACTIVE,
        .status = RADIO_DATA_CALL_FAIL_NONE
    };
    BinderDataCall* replacement;
    BinderDataCall* duplicate;

    self.call_info = g_hash_table_new_full(g_direct_hash, g_direct_equal,
        NULL, binder_data_call_info_destroy);
    g_assert(binder_data_call_store(&self, binder_data_call_dup(&call),
        test_apn));
    g_assert(binder_data_call_grab(&self.pub, call.cid, &self));

    call.active = RADIO_DATA_CALL_ACTIVE;
    call.ifname = "test0";
    replacement = binder_data_call_dup(&call);
    g_assert(binder_data_call_store(&self, replacement, test_apn));
    g_assert_cmpuint(g_slist_length(self.pub.calls), == ,1);
    g_assert(binder_data_call_find_apn(&self.pub, test_apn) == replacement);
    g_assert(binder_data_call_in_use(&self.pub, call.cid));

    duplicate = binder_data_call_dup(&call);
    g_assert(!binder_data_call_store(&self, duplicate, test_apn));
    binder_data_call_free(duplicate);
    g_assert(binder_data_call_find(self.pub.calls, call.cid) == replacement);

    binder_data_call_list_free(self.pub.calls);
    g_hash_table_destroy(self.call_info);
}

int main(int argc, char* argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/data/lookup", test_lookup);
    g_test_add_func("/data/replace", test_replace);
    return g_test_run();
}

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
