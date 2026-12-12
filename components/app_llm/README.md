# app_llm

The symbiote's link to a large model: it performs the consciousness request the
engine schedules and reports the inner JSON back.

## Responsibilities

- Reads configuration from Vibe Mode's shared information (no key in the image):
  `llm_api_key` (required), `llm_url` (default
  `https://api.deepseek.com/chat/completions`), `llm_model` (default
  `deepseek-chat`).
- Registers an async transport with the engine: the render task hands over a JSON
  payload and returns immediately; a worker task performs the HTTPS POST and
  reports `choices[0].message.content` back through
  `venom_llm_apply_response()`.
- Falls back to the engine's local heuristics whenever the key, the network or the
  reply is missing, so the pet never stalls on the network.
- Exposes diagnostics for the debug RPCs: request/failure counters, the last HTTP
  status and the last reply body (see `mind:stat`, `mind:raw`, `llm:probe`).

## Dependencies

`app_net` (link state), `venom_core` (transport hooks), `esp_http_client`,
`mbedtls` (certificate bundle, zeroization), `esp_mosaico_app_recovery`
(shared information).

## Minimal usage

```c
/* optional at boot: the engine keeps working without it */
if (app_llm_start() != ESP_OK) {
    ESP_LOGW(TAG, "no llm_api_key; inner voice stays local");
}
```

## Contracts

- `app_llm_start()` never blocks the caller for longer than a shared-information
  read; it may be called from a background task (the composition root does).
- The worker owns the HTTP client; nothing here runs on the render task.
- The API key is never logged, never returned by a getter and never written to
  source. `app_llm_last_content()` returns the model's reply body only.
- The worker must not block: a full request takes ~1.5 s on a healthy link.
