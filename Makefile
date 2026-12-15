# Convenience wrapper around Ardour's waf build.
#
#   make help        show this help
#   make deps        install build dependencies (Debian/Ubuntu, needs sudo)
#   make realtime    check the system for low-latency audio and offer fixes
#                    (realtime group, locked memory, kernel, CPU power);
#                    asks before each change
#   make check-realtime  the same checks, changing nothing
#   make             fetch version tags if missing, configure, and build
#   make reconfigure re-run configure (after changing PREFIX or CONFIG_FLAGS)
#   make run         run the freshly built Ardour from the build tree
#                    (through PipeWire's JACK when pw-jack is installed)
#   make jack        same as run, but require PipeWire's JACK (pw-jack)
#   make debug       run under gdb, the same way as `make run`
#   make install     install to the configured PREFIX (uses sudo if needed),
#                    plus an ardour<N>-jack launcher that uses PipeWire's JACK
#   make uninstall   remove what `make install` put there
#   make package     build dist/ardour-<version>-<arch>.deb and .tar.xz
#   make clean       remove build objects (keeps configuration)
#   make distclean   remove the whole build directory and dist/
#
# Variables:
#   PYTHON           interpreter used to run waf (default: python3)
#   JOBS             parallel compile jobs (default: number of CPUs)
#   PREFIX           install prefix (default: /usr/local)
#   CONFIG_FLAGS     extra flags for `waf configure` (default: --optimize)
#   UPSTREAM         repository used to fetch release tags
#   DIST             output folder for `make package` (default: dist)
#   JACK             pipewire (default when pw-jack exists) or none
#   JACK_PERIOD      PipeWire buffer size, forced while Ardour runs (default: 512)
#   JACK_RATE        PipeWire sample rate (default: 48000)
#
# PREFIX is fixed at configure time; to change it run
# `make reconfigure PREFIX=/opt/ardour`, then build and install/package.

PYTHON       ?= python3
WAF          := $(PYTHON) ./waf
JOBS         ?= $(shell nproc 2>/dev/null || echo 4)
PREFIX       ?= /usr/local
CONFIG_FLAGS ?= --optimize
UPSTREAM     ?= https://github.com/Ardour/ardour.git

# waf writes this file at the end of a successful configure.
CONFIG_STAMP := build/c4che/_cache.py

# Values recorded by configure (recursively expanded: read when used).
cfg = $(shell sed -n "s/^$(1) = '\(.*\)'$$/\1/p" $(CONFIG_STAMP) 2>/dev/null)
CFG_PREFIX  = $(call cfg,PREFIX)
VERSION     = $(call cfg,VERSION)
MAJOR       = $(call cfg,MAJOR)

# Install with sudo only when the prefix is not writable by us.
SUDO = $(shell d='$(CFG_PREFIX)'; while [ ! -e "$$d" ]; do d=$$(dirname "$$d"); done; \
	[ -w "$$d" ] || echo sudo)

# Without pipewire-jack, libjack.so.0 is JACK2's and needs a running jackd.
# pw-jack points Ardour at PipeWire's libjack instead, so choosing "JACK"
# in Ardour's Audio/MIDI Setup talks to PipeWire.
PW_JACK     := $(shell command -v pw-jack 2>/dev/null)
JACK        ?= $(if $(PW_JACK),pipewire,none)
JACK_PERIOD ?= 512
JACK_RATE   ?= 48000
JACK_CMD     = pw-jack -p $(JACK_PERIOD) -s $(JACK_RATE)
LAUNCH       = $(if $(filter pipewire,$(JACK)),$(JACK_CMD))
# PIPEWIRE_QUANTUM (set by pw-jack -p) is only a request: another app can
# keep the graph at a larger buffer. Force the size while Ardour runs and
# release it on exit, Ctrl-C included.
PW_SETTINGS  = pw-metadata -n settings 0
PW_RELEASE   = $(PW_SETTINGS) clock.force-quantum 0 >/dev/null; $(PW_SETTINGS) clock.force-rate 0 >/dev/null
PW_FORCE     = $(PW_SETTINGS) clock.force-quantum $(JACK_PERIOD) >/dev/null; \
	$(PW_SETTINGS) clock.force-rate $(JACK_RATE) >/dev/null;
# If Ardour crashes it can't hand the Arturia MiniLab 3 back to its own pad
# colours and display, so send the "DAW Disconnect" SysEx after every exit.
# Harmless if no MiniLab 3 is connected.
MINILAB3_RESET = aseqsend -p Minilab3:0 "F0 00 20 6B 7F 42 02 02 40 6A 20 F7" >/dev/null 2>&1 || true
ON_EXIT      = $(if $(filter pipewire,$(JACK)),$(PW_RELEASE); )$(MINILAB3_RESET)
FORCE        = trap '$(ON_EXIT)' EXIT INT TERM; $(if $(filter pipewire,$(JACK)),$(PW_FORCE))
JACK_LAUNCHER = ardour$(MAJOR)-jack

DIST     ?= dist
ARCH     := $(shell dpkg --print-architecture 2>/dev/null || uname -m)
PKGNAME   = ardour$(MAJOR)
PKGBASE   = ardour-$(VERSION)-$(ARCH)
STAGE     = build/package-root

APT_DEPS := \
	python-is-python3 libboost-dev libglibmm-2.4-dev libgtk2.0-dev \
	libcairomm-1.0-dev libpangomm-1.4-dev libpango1.0-dev libfontconfig-dev \
	libjack-jackd2-dev libsndfile1-dev libsamplerate0-dev libarchive-dev \
	libcurl4-openssl-dev liblo-dev libtag1-dev libfftw3-dev libaubio-dev \
	libxml2-dev liblrdf0-dev librubberband-dev vamp-plugin-sdk lv2-dev \
	libserd-dev libsord-dev libsratom-dev liblilv-dev libsuil-dev \
	libusb-1.0-0-dev libhidapi-dev libwebsockets-dev libfluidsynth-dev \
	libcppunit-dev

.PHONY: all help build configure reconfigure tags deps realtime check-realtime run jack debug check-jack install uninstall package clean distclean

all: build

# Prints the comment block at the top of this file.
help:
	@sed -n '1,/^$$/{/^#/s/^# \{0,1\}//p}' $(firstword $(MAKEFILE_LIST))

# Ardour derives its version from `git describe`. Forks often lack the
# upstream release tags, which makes configure fail with
# "fatal: No names found, cannot describe anything".
tags:
	@if ! git describe HEAD >/dev/null 2>&1; then \
		echo "No release tags found; fetching them from $(UPSTREAM)"; \
		git fetch --no-tags $(UPSTREAM) 'refs/tags/*:refs/tags/*'; \
	fi

$(CONFIG_STAMP):
	$(MAKE) tags
	$(WAF) configure --prefix=$(PREFIX) $(CONFIG_FLAGS)

configure: $(CONFIG_STAMP)

reconfigure: tags
	$(WAF) configure --prefix=$(PREFIX) $(CONFIG_FLAGS)

build: $(CONFIG_STAMP)
	$(WAF) build -j$(JOBS)

deps:
	sudo apt install $(APT_DEPS)

realtime:
	@bash tools/realtime-check.sh

check-realtime:
	@bash tools/realtime-check.sh --check

run: build
	cd gtk2_ardour && $(FORCE) $(LAUNCH) ./ardev

jack: check-jack
	$(MAKE) run JACK=pipewire

debug: build
	cd gtk2_ardour && $(FORCE) $(LAUNCH) ./ardbg

check-jack:
	@test -n "$(PW_JACK)" || { echo "pw-jack not found: sudo apt install pipewire-jack"; exit 1; }

# A launcher that runs the installed Ardour through PipeWire's JACK.
# $(1) = root to write into ('' for the live system, or the staging folder).
define write_jack_launcher
	printf '%s\n' '#!/bin/sh' \
		'# Run Ardour with PipeWire as the JACK server. Override the buffer' \
		'# and sample rate, forced while Ardour runs, e.g.' \
		'#   ARDOUR_JACK_PERIOD=256 $(JACK_LAUNCHER)' \
		'q=$${ARDOUR_JACK_PERIOD:-$(JACK_PERIOD)}' \
		'r=$${ARDOUR_JACK_RATE:-$(JACK_RATE)}' \
		"trap '$(PW_RELEASE)' EXIT INT TERM" \
		'$(PW_SETTINGS) clock.force-quantum "$$q" >/dev/null' \
		'$(PW_SETTINGS) clock.force-rate "$$r" >/dev/null' \
		'PIPEWIRE_QUANTUM="$$q/$$r" pw-jack "$(CFG_PREFIX)/bin/ardour$(MAJOR)" "$$@"' \
		> build/$(JACK_LAUNCHER)
	$(2) install -D -m 755 build/$(JACK_LAUNCHER) $(1)$(CFG_PREFIX)/bin/$(JACK_LAUNCHER)
endef

# Build as the normal user first, so sudo never compiles or owns build files.
# waf rewrites its state under build/ while installing; under sudo that
# leaves root-owned files, so hand them back afterwards.
RECLAIM = $(if $(SUDO),$(SUDO) chown -R $$(id -u):$$(id -g) build $$(ls -d .lock-waf* 2>/dev/null))

install: build
	$(SUDO) $(WAF) install
	$(RECLAIM)
	$(call write_jack_launcher,,$(SUDO))

uninstall: $(CONFIG_STAMP)
	$(SUDO) $(WAF) uninstall
	$(RECLAIM)
	$(SUDO) rm -f $(CFG_PREFIX)/bin/$(JACK_LAUNCHER)

# Installs into a staging folder and packs it. The package depends on this
# machine's system libraries (it is not Ardour's self-contained bundle,
# which needs Ardour's private GTK stack, see tools/linux_packaging).
package: build
	rm -rf $(STAGE)
	$(WAF) install --destdir=$(CURDIR)/$(STAGE)
	$(call write_jack_launcher,$(STAGE),)
	mkdir -p $(DIST) $(STAGE)/DEBIAN
	printf '%s\n' \
		'Package: $(PKGNAME)' \
		'Version: $(VERSION)' \
		'Architecture: $(ARCH)' \
		'Maintainer: local build <root@localhost>' \
		'Section: sound' \
		'Priority: optional' \
		'Recommends: pipewire-jack' \
		'Description: Ardour $(VERSION) digital audio workstation (local build)' \
		' Built from git $(shell git describe --always HEAD) and installed under $(CFG_PREFIX).' \
		> $(STAGE)/DEBIAN/control
	fakeroot dpkg-deb --build -Zxz $(STAGE) $(DIST)/$(PKGBASE).deb
	tar -C $(STAGE) --exclude=./DEBIAN --owner=0 --group=0 -cJf $(DIST)/$(PKGBASE).tar.xz .
	@echo "Packages written to $(DIST)/:"; ls -lh $(DIST)/$(PKGBASE).*

clean:
	-$(WAF) clean

distclean:
	rm -rf build $(DIST)
