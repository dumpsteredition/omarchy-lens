OUT ?= libomarchy-lens.so
CXX ?= c++
PKG_CONFIG ?= pkg-config
SED ?= sed

HYPRLAND_CFLAGS := $(shell $(PKG_CONFIG) --cflags hyprland 2>/dev/null)
HYPRLAND_LIBS := $(shell $(PKG_CONFIG) --libs hyprland 2>/dev/null)
HYPRLAND_VERSION := $(shell $(PKG_CONFIG) --modversion hyprland 2>/dev/null)
HYPRLAND_PREFIX := $(shell $(PKG_CONFIG) --variable=prefix hyprland 2>/dev/null)
HYPRLAND_HEADER := $(HYPRLAND_PREFIX)/hyprland/src/version.h
HYPRLAND_HEADER_COMMIT := $(shell $(SED) -n 's/^#define[[:space:]]\+GIT_COMMIT_HASH[[:space:]]\+"\([0-9a-f]\{40\}\)".*/\1/p' "$(HYPRLAND_HEADER)" 2>/dev/null)

ABI_VERSION ?= $(HYPRLAND_VERSION)
ABI_COMMIT ?= $(HYPRLAND_HEADER_COMMIT)

ifneq ($(ABI_VERSION),$(HYPRLAND_VERSION))
$(error Hyprland pkg-config version '$(HYPRLAND_VERSION)' does not match selected ABI_VERSION '$(ABI_VERSION)')
endif
ifneq ($(ABI_COMMIT),$(HYPRLAND_HEADER_COMMIT))
$(error Hyprland header commit '$(HYPRLAND_HEADER_COMMIT)' does not match selected ABI_COMMIT '$(ABI_COMMIT)')
endif

ifeq ($(ABI_VERSION):$(ABI_COMMIT),0.56.2:efb50993780079460b0cbed1363e2166a2de1d9f)
LENS_SOURCE := lens_native.cpp
else ifeq ($(ABI_VERSION):$(ABI_COMMIT),0.57.2:11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947)
LENS_SOURCE := lens_057.cpp
else
$(error Unsupported Hyprland version/commit pair: $(ABI_VERSION):$(ABI_COMMIT))
endif

.PHONY: all
all: $(OUT)

$(OUT): $(LENS_SOURCE) lens_policy.hpp $(HYPRLAND_HEADER)
	$(CXX) -std=c++23 -fPIC -shared $(HYPRLAND_CFLAGS) $(CXXFLAGS) -o "$@" $(LENS_SOURCE) $(LDFLAGS) $(HYPRLAND_LIBS) $(LDLIBS)
