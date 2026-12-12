# app_haptics

Vibration feedback on the board's motor (GPIO8, LEDC PWM), a port of the
upstream "Soft Haptic Engine".

## Responsibilities

- Own the motor through `bsp/motor.h`.
- Turn the six upstream patterns into non-blocking strength/duration segments.
- Apply the segment that belongs to the current time when serviced.

## Behavior

| pattern | segments (strength %, ms) | upstream trigger |
|---|---|---|
| `TICK` | 55 / 12 | key click, HUD change |
| `SLING` | 70 / 18 | device picked up or thrown |
| `SPLAT` | 100 / 8, 80 / 10, 40 / 10 | body slammed into a wall |
| `JOLT_DOUBLE` | 80 / 14, 0 / 18, 65 / 16 | poked |
| `SWALLOW` | 75 / 32 | bug swallowed |
| `LONG_PULSE` | 100 / 85 | long press |

- `app_haptics_service()` must be called every frame; it never blocks. The
  motor is only written when the target strength changes.
- A new trigger replaces a running pattern, matching upstream.
- `app_haptics_init()` returning an error is not fatal: the pet keeps running
  without feedback.

Upstream drove the motor through `ledcWrite(..., 0..255)`. This API takes
percent, so the long pulse saturates at 100 instead of 115/255.

## Dependencies

`esp-mosaico-bsp` (motor driver and pin map), `esp_timer`, `log`.
