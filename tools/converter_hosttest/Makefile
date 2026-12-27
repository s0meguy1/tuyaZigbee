# The converter against the pretend lamp. See test_converter.py.
#
#   make check Z2M_NODE='docker run --rm -i --network none -e NODE_PATH=/app/node_modules \
#       -v /path/to/this/repository:/repo:ro -w /repo --entrypoint node ghcr.io/koenkk/zigbee2mqtt:2.14.3'
LAMP := ../lamp_hosttest

.PHONY: check
ifeq ($(strip $(Z2M_NODE)),)
check:
	@echo "SKIP converter_hosttest: set Z2M_NODE, see the Makefile"
else
check:
	@$(MAKE) -s -C $(LAMP) lib
	@Z2M_NODE="$(Z2M_NODE)" LAMP_SO=$(abspath $(LAMP)/build/lamp.so) python3 test_converter.py
endif
