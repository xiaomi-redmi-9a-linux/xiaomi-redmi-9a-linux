# Display (`src/display/`)

Provides low-level MediaTek framebuffer blanking control for Sxmo screen-off/wake hooks.

## Component

- **`mtk-fb-blank.c`** → `/usr/local/bin/mtk-fb-blank`
  Opens `/dev/fb0` and issues `ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK)` (`on`) or `FB_BLANK_POWERDOWN` (`off`) to synchronize the MTK LCM display panel state with Sxmo's lock/screenoff hooks.

See [`../../docs/display-power.md`](../../docs/display-power.md) for DPMS and panel suspend details.
