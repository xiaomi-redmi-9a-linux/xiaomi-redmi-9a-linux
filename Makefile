# Xiaomi Redmi 9A Linux — User-Friendly Build Entrypoints

.DEFAULT_GOAL := help

IMAGE_OUT ?= out/linux-rootfs.ext4
IMAGE_SIZE ?= 14G

.PHONY: help rootfs rootfs-8g verify clean

help:
	@echo "Xiaomi Redmi 9A Linux (blossom / dandelion)"
	@echo ""
	@echo "Targets:"
	@echo "  make rootfs      Build $(IMAGE_OUT) ($(IMAGE_SIZE) sparse ext4) from Alpine + overlay/"
	@echo "  make rootfs-8g   Build an 8G rootfs image (IMAGE_SIZE=8G)"
	@echo "  make verify      Verify GPU/Wayland/firmware staging in $(IMAGE_OUT)"
	@echo "  make clean       Remove out/ build artifacts and cached downloads"
	@echo ""
	@echo "Optional env vars:"
	@echo "  WIFI_SSID=... WIFI_PSK=...        Pre-configure Wi-Fi in wpa_supplicant.conf"
	@echo "  WIFI_IP=192.168.1.81              Use static IP on wlan0 (default: DHCP)"
	@echo "  WIFI_GATEWAY=192.168.1.1          Static IP gateway (default: 192.168.1.1)"
	@echo "  WIFI_NETMASK=255.255.255.0        Static IP netmask (default: 255.255.255.0)"
	@echo "  SSH_PUBKEY_FILE=...               Pre-authorize an SSH public key"
	@echo "  IMAGE_SIZE=8G                     Override ext4 image size"

rootfs:
	IMAGE_SIZE=$(IMAGE_SIZE) ./scripts/build-alpine-rootfs.sh $(IMAGE_OUT)

rootfs-8g:
	IMAGE_SIZE=8G ./scripts/build-alpine-rootfs.sh $(IMAGE_OUT)

verify:
	./scripts/verify-gpu-image.sh $(IMAGE_OUT)

clean:
	rm -rf out /tmp/alpine_blossom_cache
