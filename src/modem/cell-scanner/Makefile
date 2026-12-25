TARGET ?= aarch64-unknown-linux-musl
SELF_CONTAINED := $(shell rustc --print sysroot)/lib/rustlib/$(TARGET)/lib/self-contained

.PHONY: all build clean install

all: build

build:
	RUSTFLAGS="-C target-feature=-crt-static -C link-arg=$(SELF_CONTAINED)/Scrt1.o -C link-arg=$(SELF_CONTAINED)/crti.o -C link-arg=$(SELF_CONTAINED)/crtn.o -C link-arg=--dynamic-linker=/lib/ld-musl-aarch64.so.1 -C link-arg=-L/tmp/alpine_libs" cargo build --release --target $(TARGET) --config 'target.$(TARGET).linker = "ld.lld-21"'

install: build
	install -Dm755 target/$(TARGET)/release/cell-scanner $(DESTDIR)/usr/local/bin/cell-scanner

clean:
	cargo clean
