# app_motion

Accelerometer input for the symbiote: a verbatim port of the upstream IMU
chain, so tilting behaves exactly as the original author intended.

## The upstream chain

`venom_esp32/src/main.cpp`, once per loop:

```cpp
if (M5.Imu.isEnabled()) M5.Imu.getAccel(&raw_ax, &raw_ay, &raw_az);
float cur_gx = -raw_ax * 9.8f;
float cur_gy =  raw_ay * 9.8f;
imu_lpf_x = imu_lpf_x * 0.82f + cur_gx * 0.18f;   // init 0
imu_lpf_y = imu_lpf_y * 0.82f + cur_gy * 0.18f;   // init 0.35
float gx = |imu_lpf_x| > 0.8f ? imu_lpf_x * 0.45f : 0.0f;
float gy = |imu_lpf_y| > 0.8f ? imu_lpf_y * 0.45f : 0.0f;
bool is_upside_down = imu_lpf_y < -3.5f;
```

Everything is kept: the 9.8 scale, the per-frame low pass, the 0.8 dead band,
the 0.45 gain and the upside-down test. **Nothing else is added** — no
zero-offset calibration, no clamp, no resting baseline. The author explicitly
wants gravity to fall to zero when the device lies flat ("平放桌面时自然归零，
彻底消灭右下角假引力"), and the 0.35 initial value of the Y filter is below the
dead band, so a device at rest really does produce `g = 0,0`.

## Behavior

- `app_motion_start()` — `bsp_imu_init()` + `bsp_imu_start()` with
  `BSP_IMU_CONFIG_DEFAULT()`. Failure is non-fatal: the caller keeps whatever
  gravity it had.
- `app_motion_read(&ax, &ay, &az)` — samples once per frame (upstream rate; the
  filter coefficients assume that) and returns the raw sample in g, which is
  what `venom_set_sensors()` expects.
- `app_motion_gravity(&gx, &gy)` — the filtered tilt for `venom_update()`.
- `app_motion_upside_down()` — the filtered test, handed to the engine through
  `venom_set_orientation()`; deriving it from the raw sample would never fire
  because the threshold lives on the m/s² scale.

## Axis mapping

Upstream aligns to the landscape rotation: screen X is `-accel.x`, screen Y is
`+accel.y` (`MOTION_AXIS_*_SIGN`). Confirmed on hardware: standing the device on
its left edge reads `acc.x = +1.00 g`, and the resulting negative `gx` pulls the
body towards that edge, which matches gravity.

## Observation

The 2 s status line carries `acc=x,y,z`, `g=gx,gy`, `imu=<ok>/<fail>` and
`av=<accel change count>`. `av` growing means the sensor is live; a frozen
`av` means the data registers stopped updating.

## Dependencies

`esp-mosaico-bsp` (BMI270 driver and shared I2C), `log`.
