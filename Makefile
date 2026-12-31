# make build     compile the loader and its plugin into build/
# make install   install them into loaders/ and plugins/ of $IDAHOMEDIR, by default the user directory of IDA
# make clean     remove build/
#
# Needs IDASDK to be set to the directory of the IDA SDK.

CMAKE ?= cmake
BUILD_DIR := build
CONFIG ?= Release

ifeq ($(strip $(IDAHOMEDIR)),)
ifeq ($(OS),Windows_NT)
IDAHOMEDIR := $(APPDATA)/Hex-Rays/IDA Pro
else
IDAHOMEDIR := $(HOME)/.idapro
endif
endif

.PHONY: all build install clean
.DEFAULT_GOAL := build

all: build

build:
	$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=$(CONFIG)
	$(CMAKE) --build $(BUILD_DIR) --config $(CONFIG) --parallel

install: build
	$(CMAKE) --install $(BUILD_DIR) --config $(CONFIG) --prefix "$(IDAHOMEDIR)"

clean:
	$(CMAKE) -E rm -rf $(BUILD_DIR)
