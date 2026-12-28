# The pretend lamp: the real firmware sources compiled for the PC. See README.md.
#
#   make            build it and run every test
#   make lib        only build build/lamp.so
#   make SDK=/path/to/tl_zigbee_sdk
#
# The SDK is the patched one the firmware itself is built from. Without it there
# is nothing to test against, so the tests are skipped with a message.

ROOT ?= ../..
SDK ?= $(firstword $(wildcard $(addsuffix /tl_zigbee_sdk,$(ROOT)/.. $(ROOT) $(ROOT)/../vendor/b45 $(ROOT)/../vendor/b44)))
BUILD ?= build
CC := gcc
PYTHON ?= python3
APP_BUILD ?= 52

DEFS := -DBUILD_TS0505B=1 -DEND_DEVICE=1 -DMCU_CORE_8258=1 -DMCU_STARTUP_8258=1 -DMIMIC_HEIMAN=0 \
	-DMOES_APP_BUILD_OVERRIDE=$(APP_BUILD) -DMOES_BENCH_SELFTEST=0 -DMOES_NV_BASE_ADDRESS=0xD8000 \
	-DROUTER=1 -D__PROJECT_TL_DIMMABLE_LIGHT__=1
INC := -I$(ROOT) -I$(ROOT)/cmake_timestamp -I$(ROOT)/common -I$(ROOT)/light \
	$(addprefix -I$(SDK)/,zigbee/af zigbee/bdb/includes zigbee/ota zigbee/zcl zigbee/common/includes \
	zigbee/zbapi zigbee/gp proj proj/common platform)
# Packed structures and short enums, as the chip's own compiler is told to: the
# settings lie in the flash that way, and are read back from fixed places.
CFLAGS := -std=gnu99 -O1 -g -fPIC -w -fno-strict-aliasing -fvisibility=default -fpack-struct -fshort-enums $(EXTRA)

APP := $(addprefix $(ROOT)/light/,tuyaLight.c tuyaLightCtrl.c tuyaLightEpCfg.c zb_appCb.c \
	zcl_tuyaLightCb.c zcl_levelCb.c zcl_onOffCb.c zcl_colorCtrlCb.c zcl_sceneCb.c zcl_tuyaMfg.c \
	light_effects.c moes_fxwire.c moes_fxrate.c moes_dim.c moes_color.c moes_flashcfg.c moes_nvheal.c \
	moes_rescue.c moes_eui.c moes_bootmark.c moes_liveness.c \
	moes_otaScheme.c $(APP_MORE)) \
	$(wildcard $(addprefix $(ROOT)/light/,moes_health.c moes_hub.c moes_shows.c)) $(ROOT)/common/factory_reset.c
GEN := basic basic_attr identify identify_attr group group_attr scene scene_attr onoff onoff_attr level level_attr
VENDOR := $(addprefix $(SDK)/,proj/drivers/drv_nv.c proj/os/ev_timer.c proj/common/utility.c \
	zigbee/af/zb_af.c zigbee/aps/aps_group.c zigbee/zcl/zcl.c zigbee/zcl/zcl_nv.c zigbee/zcl/zcl_reporting.c \
	$(patsubst %,zigbee/zcl/general/zcl_%.c,$(GEN)) \
	zigbee/zcl/light_color_control/zcl_light_colorCtrl.c zigbee/zcl/light_color_control/zcl_light_colorCtrl_attr.c \
	zigbee/zcl/ota_upgrading/zcl_ota.c zigbee/zcl/ota_upgrading/zcl_ota_attr.c \
	zigbee/ota/ota.c zigbee/ota/otaEpCfg.c)
SRC := $(APP) $(VENDOR) sim.c
OBJ := $(addprefix $(BUILD)/,$(notdir $(SRC:.c=.o))) $(BUILD)/sim_host.o
TESTS := $(sort $(wildcard test_*.py))

vpath %.c $(sort $(dir $(SRC)))

.PHONY: test lib even clean $(TESTS)

ifeq ($(wildcard $(SDK)/proj/tl_common.h),)
test lib:
	@echo "SKIP lamp_hosttest: no Telink SDK found, set SDK=/path/to/tl_zigbee_sdk"
else
test: $(TESTS) even
	@echo "PASS lamp_hosttest"

lib: $(BUILD)/lamp.so

$(TESTS): $(BUILD)/lamp.so
	@LAMP_SO=$(abspath $(BUILD)/lamp.so) APP_BUILD=$(APP_BUILD) $(PYTHON) $@
endif

# The light and show tests once more, on a lamp set to the even brightness scale.
even:
	@$(MAKE) --no-print-directory lib BUILD=build-even EXTRA=-DMOES_CURVE_DEFAULT=1
	@for t in test_light.py test_show.py test_agree.py; do \
		LAMP_CURVE=even LAMP_SO=$(abspath build-even/lamp.so) APP_BUILD=$(APP_BUILD) $(PYTHON) $$t || exit 1; done

$(BUILD)/lamp.so: $(OBJ)
	$(CC) -shared -Wl,-z,defs -o $@ $^

$(BUILD)/%.o: %.c sim_pre.h Makefile $(wildcard $(ROOT)/light/*.h $(ROOT)/common/*.h) | $(BUILD)
	$(CC) $(CFLAGS) $(DEFS) $(INC) -include sim_pre.h -c $< -o $@

$(BUILD)/sim_host.o: sim_host.c Makefile | $(BUILD)
	$(CC) -std=gnu99 -O1 -g -fPIC -Wall -c $< -o $@

$(BUILD):
	@mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD) build-even
