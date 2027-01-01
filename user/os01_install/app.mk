APP_SOURCES := main.c boot_copy.c live_clone.c
APP_SHARED_SOURCES := diskfmt/cli_common.c
APP_CFLAGS := -I$(OS01_ROOT)/user/diskfmt -I$(OBJ_DIR)/os01_install
APP_LDLIBS := $(USER_RUNTIME_ARCHIVE)

OS01_INSTALL_SETS_DIR := $(OS01_ROOT)/config/image-sets
OS01_INSTALL_GEN_H := $(OBJ_DIR)/os01_install/image_sets_gen.h

$(OS01_INSTALL_GEN_H): $(OS01_ROOT)/scripts/gen_install_profiles.py \
	$(OS01_INSTALL_SETS_DIR)/base.json \
	$(OS01_INSTALL_SETS_DIR)/ssh.json \
	$(OS01_INSTALL_SETS_DIR)/desktop.json \
	$(OS01_INSTALL_SETS_DIR)/compat.json
	@mkdir -p $(dir $@)
	python3 $(OS01_ROOT)/scripts/gen_install_profiles.py \
		--sets-dir $(OS01_INSTALL_SETS_DIR) \
		--output $@

$(OBJ_DIR)/os01_install/main.o: $(OS01_INSTALL_GEN_H)
