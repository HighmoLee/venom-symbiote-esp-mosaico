# app_pet

The device composition of the pet: panel, touch, haptics, microphone, network and
the render loop that drives the ported engine.

## Responsibilities

- Brings up the CO5300 panel (`esp-mosaico-bsp`), the touch controller, haptics,
  the microphone, the mirror backend and station Wi-Fi.
- Owns the render task: one `venom_update()` per frame, then a full-frame push to
  the panel; publishes the frame to `app_mirror` for screenshots.
- Owns input: the AI key is polled on GPIO7 (active low, pull-up) because
  `iot_button` never delivered events for it. Input tasks only enqueue; the render
  task handles them, which keeps NVS/HUD work off a 3 KB stack.
- Gestures: single click cycles the original HUD, double click changes brightness
  (or wakes a locked screen), long press 1.2–2.5 s toggles the lock.
- Locked screen: 60 % brightness and any input wakes it (`venom_demo("idle")` when
  the pet was asleep, plus an `AWAKE` overlay so the change is visible).
- Reports a 2 s status line with fps, state, input counters, IMU and microphone
  figures — the primary field diagnostic.

## Dependencies

`venom_core` (engine), `app_mirror`, `app_motion`, `app_haptics`, `app_mic`,
`app_net`, `app_llm`, `esp-mosaico-bsp`, `esp_lcd`, `esp_lcd_touch`.

## Minimal usage

```c
ESP_ERROR_CHECK(app_pet_start());   /* never returns; the render task takes over */
```

## Contracts

- `app_pet_start()` must run after NVS and `iris_ota_support_start()`; it returns an
  error when the panel cannot start so recovery stays reachable.
- The render task is the single writer of engine state; other tasks must use
  `venom_post_action()`.
- `app_pet_first_frame_done()` lets the boot guard restart a wedged start.
