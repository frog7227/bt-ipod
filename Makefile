# Runs the scripts of this repository, on Linux. See docs/BUILDING.md.

VERSION := $(shell cat VERSION)
PICO_VERSION := $(shell cat pico/VERSION)

help:
	@echo "make setup      install what the builds need (asks for sudo)"
	@echo "make test       checks that need no hardware"
	@echo "make pico       dist/ipod-bt-pico-w-$(PICO_VERSION).uf2"
	@echo "make images     dist/ipod-bt-$(VERSION)-{zerow,zero2w}.img.xz"
	@echo "make raspbian   dist/ipod-bt-$(VERSION)-raspbian.tar.gz, after the image for the Zero W"
	@echo "make release    all of them, tested, with checksums"

setup:
	sudo ./setup-build-host.sh

test:
	cd ipod-bt && test -z "$$(gofmt -l *.go bt config iap iapsrv player)"
	cd ipod-bt && go vet ./... && go test ./...
	pico/test/compare.sh

pico:
	pico/build.sh

images:
	./build-image.sh

raspbian:
	raspbian/cross-build.sh
	raspbian/package.sh

# One after the other, even with -j: raspbian needs the compiler of images.
release:
	$(MAKE) test
	$(MAKE) pico
	$(MAKE) images
	$(MAKE) raspbian
	cd dist && sha256sum ipod-bt-$(VERSION)-* ipod-bt-pico-w-$(PICO_VERSION).uf2 > SHA256SUMS
	cat dist/SHA256SUMS

.PHONY: help setup test pico images raspbian release
