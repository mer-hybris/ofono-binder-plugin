# Opt-In Samsung `IRadioExternal` Native VoLTE Extension (`felix-ims`)

`felix-ims` is a strictly opt-in `BinderExtPlugin` (`BinderExtIms` + `BinderExtCall`)
for Samsung Exynos/Tensor modems exposing
`vendor.samsung_slsi.telephony.hardware.radioExternal@1.0::IOemSlsiRadioExternal`
(developed and physically verified on Google Pixel Fold / Tensor G2 / Samsung g5300).

## Device Isolation

`felix-ims` is **inactive by default** and has zero behavioral impact on unrelated
devices or slots. It activates only when a slot explicitly configures:

```ini
extPlugin = felix-ims:config=/etc/ofono/binder.d/felix-ims-104.conf
```

## Required `104:` Media Configuration (Not Redistributed)

The Samsung g5300 IMS stack requires two `104:` media-configuration records
(151 bytes and 879 bytes containing codec/RTP/SIP timer parameters — no subscriber
IMSI, phone number, or IP address) prior to request `105`. Because these binary
records originate from the device's vendor `ShannonIms.apk`, they are **not**
included in this repository.

Extract them locally from your own device's stock firmware (`system_ext.img` ->
`ShannonIms.apk`) into a two-line file (`root:radio`, mode `0640`):

```text
104:<302-hex-chars>
104:<1758-hex-chars>
```

## Regression & Integration Tests

```sh
# 1. Host protocol & lifecycle state-machine tests
cc -std=c11 -Wall -Wextra -Werror -pedantic -Isrc \
    src/felix_ims_protocol.c tests/test_felix_ims_protocol.c \
    -o /tmp/test_felix_ims_protocol && /tmp/test_felix_ims_protocol

# 2. Call-shadow de-duplication tests
cc -Wall -Wextra -Werror -Isrc $(pkg-config --cflags ofono glib-2.0) \
    src/felix_call_shadow.c tests/test_felix_call_shadow.c \
    $(pkg-config --libs glib-2.0) -o /tmp/test_felix_call_shadow && \
    /tmp/test_felix_call_shadow

# 3. Production-callback integration harness (exercises binder_felix_ims.c end-to-end)
cc -Wall -Wextra -Wno-unused-parameter -Werror -Isrc -Ilib/include \
    $(pkg-config --cflags ofono glib-2.0 gio-2.0 gobject-2.0 libgbinder libgbinder-radio libglibutil) \
    tests/test_felix_ims_integration.c src/felix_ims_protocol.c \
    lib/build/release/libofonobinderpluginext.so.* -Wl,-rpath,$PWD/lib/build/release \
    $(pkg-config --libs gio-2.0 gobject-2.0 glib-2.0 libglibutil) \
    -o /tmp/test_felix_ims_integration && /tmp/test_felix_ims_integration
```
