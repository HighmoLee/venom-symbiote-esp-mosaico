# app_mic

Microphone analysis for the symbiote, a verbatim port of the upstream
`processAudioBands()` in `venom_esp32/src/main.cpp`.

## Responsibilities

- Open the ES8311 capture path at 8 kHz mono and read 128-sample blocks.
- Analyse each block: DC removal, AC RMS, adaptive noise floor, dB mapping with
  attack/release smoothing, and a 5-band Goertzel spectrum.
- Publish the latest block for the render task; the engine consumes it through
  `venom_set_audio()`.

## Analysis (identical to upstream)

1. `dc_mean` and peak-to-peak over the block.
2. `ac_rms` of the DC-free signal, `p2p_ratio = p2p / 32768`.
3. Adaptive floor: fast down (`0.95/0.05`), very slow up (`0.998/0.002`),
   clamped to `0.005 .. 0.080`.
4. `net_rms = max(0, ac_rms - floor * 0.92)`.
5. dB mapping: blast (`p2p > 0.35` or `net_rms > 0.12`) → 80..95; speech/music
   (`net_rms > 0.003`) → 38 + log2 slope; silence → 31..35. Clamped to 30..96.
6. Attack 0.40/0.60, release 0.75/0.25.
7. 5 Goertzel bins (k = 2, 6, 18, 36, 54 at 62.5 Hz resolution) scaled by
   `{28, 24, 20, 18, 16}` and by the block energy term, plus a treble boost when
   the signal is blast-like.

Upstream also counted zero crossings but never used the value; it is omitted.

## Behavior

- `app_mic_start()` — `bsp_audio_init()` (idempotent) plus one capture task.
  A failure is not fatal: the caller keeps feeding the engine zeros.
- `app_mic_latest(&block)` — copy of the newest block, `false` until the first
  block has been analysed. `block.sequence` lets the caller feed the engine once
  per analysed block (upstream feeds once per block, not once per frame).

## Dependencies

`esp-mosaico-bsp` (ES8311 + I2S), `esp_codec_dev`, `freertos`, `log`.
