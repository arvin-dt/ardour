# Convenience wrapper around Ardour's waf build.
#
#   make deps        install build dependencies (Debian/Ubuntu, needs sudo)
#   make             fetch version tags if missing, configure, and build
#   make run         run the freshly built Ardour from the build tree
#   make install     install to PREFIX (default /usr/local)
#   make clean       remove build objects (keeps configuration)
#   make distclean   remove the whole build directory
#
# Variables:
#   PYTHON           interpreter used to run waf (default: python3)
#   JOBS             parallel compile jobs (default: number of CPUs)
#   PREFIX           install prefix (default: /usr/local)
#   CONFIG_FLAGS     extra flags for `waf configure` (default: --optimize)
#   UPSTREAM         repository used to fetch release tags

PYTHON       ?= python3
WAF          := $(PYTHON) ./waf
JOBS         ?= $(shell nproc 2>/dev/null || echo 4)
PREFIX       ?= /usr/local
CONFIG_FLAGS ?= --optimize
UPSTREAM     ?= https://github.com/Ardour/ardour.git

# waf writes this file at the end of a successful configure.
CONFIG_STAMP := build/c4che/_cache.py

APT_DEPS := \
	python-is-python3 libboost-dev libglibmm-2.4-dev libgtk2.0-dev \
	libcairomm-1.0-dev libpangomm-1.4-dev libpango1.0-dev libfontconfig-dev \
	libjack-jackd2-dev libsndfile1-dev libsamplerate0-dev libarchive-dev \
	libcurl4-openssl-dev liblo-dev libtag1-dev libfftw3-dev libaubio-dev \
	libxml2-dev liblrdf0-dev librubberband-dev vamp-plugin-sdk lv2-dev \
	libserd-dev libsord-dev libsratom-dev liblilv-dev libsuil-dev \
	libusb-1.0-0-dev libhidapi-dev libwebsockets-dev libfluidsynth-dev \
	libcppunit-dev

.PHONY: all build configure reconfigure tags deps run install uninstall clean distclean

all: build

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

run: build
	cd gtk2_ardour && ./ardev

install: build
	$(WAF) install

uninstall:
	$(WAF) uninstall

clean:
	-$(WAF) clean

distclean:
	rm -rf build
