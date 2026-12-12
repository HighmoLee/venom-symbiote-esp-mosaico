# app_control

Iris RPC control surface: lets a PC drive the pet and read its state without a
serial console.

## Responsibilities

- Registers service `0x2010` / method `1` and routes an ASCII action string:
  - `demo:crawl|creep|swing|ball_play|peek|sleep` — force a behaviour
  - `bug` — spawn a prey bug
  - `hunt:0|1|2` — tongue / tentacle / mucus
  - `hud` — cycle the renderer HUD, `theme` — next background theme
  - `symbol:<name>` — make the head spit a symbol, `stim` — inject a touch jolt
  - `echo:<text>` — inject an inner-voice line
  - `mind:now` / `mind:stat` / `mind:raw` — force and inspect a model request
  - `llm:probe` — prove the stored key against the endpoint
  - `prof:0|1` — render-section profiling
  - `status` — one-line state summary
- Simulation actions are only queued (`venom_post_action`); the render task owns
  the engine state, so an RPC can never race the 26 fps loop.

## Dependencies

`venom_core` (action queue + state), `esp_iris` (RPC registration), `app_llm`
(probe + counters), `app_net` (link state).

## Minimal usage

```powershell
python mosaico.py iris rpc 8208 1 --payload "status"   --project projects/pet
python mosaico.py iris rpc 8208 1 --payload "demo:crawl" --project projects/pet
```

## Contracts

- Handlers run on the Iris service task: they must stay short. `llm:probe` is the
  one blocking call (a few seconds); pass `--deadline-ms 15000`.
- Registration is additive and non-fatal; without Iris the pet runs normally.
