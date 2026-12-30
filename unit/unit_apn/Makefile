# -*- Mode: makefile-gmake -*-

EXE = unit_apn
PKGS += ofono

# Test the call cache without creating a radio or registering a modem.
DEFINES += -DG_DISABLE_CAST_CHECKS
override CFLAGS += -ffunction-sections -fdata-sections
override LDFLAGS += -Wl,--gc-sections

include ../common/Makefile
