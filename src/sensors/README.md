# Sensors (`src/sensors/`)

Exposes MediaTek kernel sensor drivers to Linux userspace via the FreeDesktop `net.hadess.SensorProxy` D-Bus interface.

## Architecture

```text
Kernel Sensor Ioctls (GSENSOR_IOCTL_*, ALSPS_SET_*, ALSPS_GET_*)
  └── mtk-sensor-proxy (Rust + zbus daemon)
        └── D-Bus: net.hadess.SensorProxy
              └── Accelerometer, Ambient Light (lux), Proximity (near/far)
```

## Component

- **`mtk-sensor-proxy/`** → `/usr/local/bin/mtk-sensor-proxy`
  Rust daemon using `zbus` to implement `net.hadess.SensorProxy`. Tracks per-sensor claim counts (`accel_claims`, `light_claims`, `proximity_claims`) and only enables hardware polling via MediaTek ioctls while at least one client holds a claim.

See [`../../docs/sensors.md`](../../docs/sensors.md) for D-Bus and Sxmo auto-rotate integration.
