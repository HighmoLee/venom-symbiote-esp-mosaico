# app_persona

Application-owned personality that survives reboots.

## Responsibilities

- Compiles in a default personality (intent, impulse strength, social openness,
  curiosity/attachment bias, one inner-voice line).
- Loads a saved record from the application's NVS namespace and validates it
  (version + CRC); any failure falls back to the compiled default silently.
- The composition root applies the result with `venom_apply_persona()` before the
  renderer starts, so the first frames already use it.

## Dependencies

`nvs_flash`.

## Minimal usage

```c
app_persona_t persona;
app_persona_load(&persona);   /* defaults are filled in on any failure */
venom_apply_persona(persona.primary_intent, persona.impulse_strength,
                    persona.social_openness, persona.curiosity_bias,
                    persona.attachment_bias, persona.notes);
```

## Contracts

- `app_persona_load()` always leaves `out` usable: defaults on
  `ESP_ERR_NVS_NOT_FOUND`, `ESP_ERR_INVALID_CRC` or `ESP_ERR_INVALID_VERSION`.
- The record lives in the application's own namespace; Vibe Mode's shared
  information is never written.
- `notes` is displayed by the mind-echo panel, so keep it short and Chinese.
