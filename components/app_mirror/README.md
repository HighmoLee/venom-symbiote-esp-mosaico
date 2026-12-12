# app_mirror

ESP-Iris screen backend for the pet's private canvas, so `mosaico.py iris
screenshot` works on this device.

## Responsibilities

- Own a PSRAM shadow frame (480x480 RGB565, 450 KB) holding the last completed
  render loop frame.
- Serve `esp_iris_screen_backend_t` captures: one capture = one full frame,
  delivered in chunks as little-endian RGB565 (`ESP_IRIS_PIXEL_FORMAT_RGB565`).
- Keep the cost on the render path near zero when nothing is capturing.

## Why not `esp_mosaico_gsp_iris`

That component observes GSP presenter submissions and needs an `esp_gsp_handle_t`.
The pet renders with `venom_core` into its own canvas and calls
`esp_lcd_panel_draw_bitmap()` directly, so there is no GSP pipeline to wrap. Both
components use the same public backend contract (`esp_iris_screen_register()`).

## Behavior

- `app_mirror_start(width, height)` — allocates the shadow, creates the
  synchronization primitives and registers the backend. Call once after the
  canvas exists. Failure is not fatal: log a warning and keep rendering.
- `app_mirror_publish(canvas)` — call once per frame after the engine has
  finished drawing. When no capture is pending this is a single boolean read.
  When a capture is pending it byte-swaps the frame into the shadow and wakes
  the waiting ESP-Iris worker. Never blocks: a busy lock skips the frame and the
  next one (about 33 ms later) satisfies the request.
- A capture request waits up to 1 s for a published frame and fails with
  `ESP_ERR_TIMEOUT` when the render loop has stopped.

Panel byte order differs from the wire format: `m5gfx_shim.h` stores
byte-swapped RGB565 (the CO5300 wants big-endian), while ESP-Iris documents
little-endian RGB565, so the publish step swaps back.

## Dependencies

`esp_iris` (backend registration and media descriptors), `heap` (PSRAM
allocation), `freertos`, `log`.
