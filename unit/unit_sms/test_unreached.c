/*
 *  oFono - Open Source Telephony - binder based adaptation
 *
 *  Copyright (C) 2026 Herman van Hazendonk <github.com@herrie.org>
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

/*
 * Linked in with binder_sms.c's neighbours but never reached by unit_sms.
 * No headers here: only the symbol names matter.
 */

#include <glib.h>

#define TEST_UNREACHED(name) void name(void); \
    void name(void) { g_assert_not_reached(); }
TEST_UNREACHED(gbinder_reader_bytes_remaining)
TEST_UNREACHED(gbinder_reader_finish_parcelable)
TEST_UNREACHED(gbinder_reader_read_bool)
TEST_UNREACHED(gbinder_reader_read_byte_array)
TEST_UNREACHED(gbinder_reader_read_hidl_string_c)
TEST_UNREACHED(gbinder_reader_read_hidl_struct1)
TEST_UNREACHED(gbinder_reader_read_hidl_vec1)
TEST_UNREACHED(gbinder_reader_read_int32)
TEST_UNREACHED(gbinder_reader_read_nullable_string16)
TEST_UNREACHED(gbinder_reader_read_string16)
TEST_UNREACHED(gbinder_reader_start_parcelable)
TEST_UNREACHED(gbinder_writer_add_cleanup)
TEST_UNREACHED(gbinder_writer_append_buffer_object)
TEST_UNREACHED(gbinder_writer_append_buffer_object_with_parent)
TEST_UNREACHED(gbinder_writer_append_hidl_string)
TEST_UNREACHED(gbinder_writer_append_hidl_string_copy)
TEST_UNREACHED(gbinder_writer_append_string16)
TEST_UNREACHED(gbinder_writer_finish_parcelable)
TEST_UNREACHED(gbinder_writer_malloc0)
TEST_UNREACHED(gbinder_writer_start_parcelable)
TEST_UNREACHED(ofono_modem_get_data)
TEST_UNREACHED(ofono_modem_get_path)
TEST_UNREACHED(ofono_radio_access_max_mode)
TEST_UNREACHED(ofono_sim_context_create)
TEST_UNREACHED(ofono_sim_read_record)
TEST_UNREACHED(ofono_sms_driver_register)
TEST_UNREACHED(ofono_sms_driver_unregister)
TEST_UNREACHED(ofono_sms_register)
TEST_UNREACHED(ofono_watch_new)
TEST_UNREACHED(radio_client_add_indication_handler)
TEST_UNREACHED(radio_client_aidl_interface)
TEST_UNREACHED(radio_client_interface)
TEST_UNREACHED(radio_request_group_new)

/*
 * Local Variables:
 * mode: C
 * c-basic-offset: 4
 * indent-tabs-mode: nil
 * End:
 */
