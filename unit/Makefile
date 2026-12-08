# -*- Mode: makefile-gmake -*-

.PHONY: clean all

all:
%:
	@$(MAKE) -C unit_base $*
	@$(MAKE) -C unit_ext_call $*
	@$(MAKE) -C unit_ext_ims $*
	@$(MAKE) -C unit_ext_plugin $*
	@$(MAKE) -C unit_ext_slot $*
	@$(MAKE) -C unit_oplist $*
	@$(MAKE) -C unit_radio_caps $*
	@$(MAKE) -C unit_sim $*
	@$(MAKE) -C unit_sim_card $*
	@$(MAKE) -C unit_sim_settings $*
	@$(MAKE) -C unit_system $*
	@$(MAKE) -C unit_util $*

clean: unitclean
	rm -f coverage/*.gcov
	rm -fr coverage/report
