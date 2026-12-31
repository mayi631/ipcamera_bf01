include $(SRCTREE)/build/rule.mk
#
TARGET = $(TARGET_OUT_DIR)/$(PROJECT)/$(PROJECT)
#
SEXT	:= c
SDIR	+= $(CURDIR)/src
ifeq ($(SRCS), )
SRCS ?= $(shell find $(SDIR) -type f -name "*.$(SEXT)")
endif
#
ODIR 	+= $(CURDIR)/obj
OBJS 	:= $(SRCS:$(SDIR)/%.c=$(ODIR)/%.$(TARGET_MACHINE).$(SOC_NICK_NAME_LOWER).o)
DEPS 	:= $(OBJS:%.o=%.d)
BF01_BOOT_AI_TEST_INPUT ?= 0
ifneq ($(BF01_BOOT_AI_TEST_INPUT),0)
ifneq ($(BF01_BOOT_AI_TEST_INPUT),1)
  $(error BF01_BOOT_AI_TEST_INPUT must be 0 or 1)
endif
endif
BOOT_AI_OBJECT := $(ODIR)/app_ipcam_boot_ai.$(TARGET_MACHINE).$(SOC_NICK_NAME_LOWER).o
BOOT_AI_MODE := $(ODIR)/.boot-ai-input-mode.$(TARGET_MACHINE).$(SOC_NICK_NAME_LOWER)
VERSION_HEADER := $(ODIR)/bf01_version.h
VERSION_OBJECTS := $(filter $(ODIR)/app_ipcam_main.% $(ODIR)/app_ipcam_wifi_link.%,$(OBJS))
#
INCS	+= -I$(CURDIR)/include
INCS += -I$(APP_PREBUILT_DIR)/ffmpeg/include
LIBS += -Wl,-Bstatic -L$(FFMPEG_LIB_DIR) -lavformat -lavcodec -lswresample -lavutil -Wl,-Bdynamic -lm
#
CFLAGS += $(INCS)
CXXFLAGS += $(INCS)
#
ifeq ("$(origin V)", "command line")
  KBUILD_VERBOSE = $(V)
endif
ifndef KBUILD_VERBOSE
  KBUILD_VERBOSE = 0
endif

ifeq ($(KBUILD_VERBOSE),1)
  quiet =
  Q =
else
  quiet=quiet_
  Q = @
endif
#
SUBDIRS := \
	$(SRCTREE)/components \
	$(SRCTREE)/modules \
#
all : $(SUBDIRS) $(TARGET)

ifeq ($(CONFIG_RESOURCE_INSTALL_FBM_CV1815JA_BF01_GC4683),y)
CFLAGS += -MMD -MP
LIBS += -Wl,--as-needed
$(OBJS): $(CURDIR)/Makefile
endif

$(BOOT_AI_OBJECT): CFLAGS += -DBF01_BOOT_AI_TEST_INPUT=$(BF01_BOOT_AI_TEST_INPUT)

$(SUBDIRS) :
	$(MAKE) -C $@

$(VERSION_OBJECTS): $(VERSION_HEADER)
$(VERSION_OBJECTS): CFLAGS += -I$(ODIR)

$(VERSION_HEADER): $(SRCTREE)/VERSION FORCE_VERSION
	$(Q)mkdir -p $(dir $@)
	$(Q)version=$$(LC_ALL=C awk 'NR == 1 && length <= 64 && /^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$$/ { version = $$0 } \
		END { if (NR != 1 || version == "") exit 1; print version }' "$<") || \
		{ echo 'Invalid VERSION: expected one MAJOR.MINOR.PATCH line (max 64 bytes)' >&2; exit 1; }; \
	printf '#define BF01_FIRMWARE_VERSION "%s"\n' "$$version" > "$@.tmp" && \
	if cmp -s "$@.tmp" "$@"; then rm -f "$@.tmp"; else mv -f "$@.tmp" "$@"; fi

.PHONY: FORCE_VERSION

$(ODIR)/%.$(TARGET_MACHINE).$(SOC_NICK_NAME_LOWER).o : $(SDIR)/%.c $(SRCTREE)/.config $(SRCTREE)/build/dep.mk
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(CFLAGS) -o $@ -c $<

$(BOOT_AI_OBJECT): $(BOOT_AI_MODE)

$(BOOT_AI_MODE): FORCE_BOOT_AI_MODE
	$(Q)mkdir -p $(dir $@)
	$(Q)printf '%s\n' '$(BF01_BOOT_AI_TEST_INPUT)' | cmp -s - $@ || printf '%s\n' '$(BF01_BOOT_AI_TEST_INPUT)' > $@

.PHONY: FORCE_BOOT_AI_MODE

# Build the module libraries before linking, including incremental builds.
$(TARGET) : $(SUBDIRS) $(OBJS)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CXX) $(TARGETFLAGS) $(OBJS) $(LIBS) -o $@
	$(Q)$(STRIP) $@

clean:
	$(MAKE) -C $(SRCTREE)/modules clean
	$(MAKE) -C $(SRCTREE)/components clean
	$(Q)rm -rf $(TARGET)
	$(Q)rm -rf $(TARGET_OUT_DIR)
	$(Q)rm -rf $(SRCTREE)/install

clean_all: clean
	$(MAKE) -C $(SRCTREE)/modules clean_all
	$(Q)if [ -d "$(SDIR)" ]; then \
		echo "rm -rf $(ODIR)"; \
		rm -rf $(ODIR); \
	fi

-include $(DEPS)
-include $(SRCTREE)/build/install.mk
.PHONY: $(SUBDIRS)
