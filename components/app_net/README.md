# app_net

Station Wi‑Fi for the pet, built on the credentials Vibe Mode already owns.

## Responsibilities

- Reads `wifi_ssid` / `wifi_password` through `app_config_load_wifi()` (Vibe Mode's
  shared information) and brings the driver up in station mode.
- Reconnects forever after drops; nothing else in the app has to care.
- Publishes the link state (`app_net_online()`), the station address
  (`app_net_ip()`) and whether provisioning existed at all
  (`app_net_configured()`).
- Points the resolver at public servers (223.5.5.5 primary, 1.1.1.1 backup)
  after DHCP. Some access points hand the PC a working resolver but never answer
  the device's queries, which shows up much later as `getaddrinfo() failed`.
- Keeps the driver's copy of the credentials in RAM (`WIFI_STORAGE_RAM`) so
  shared information is not duplicated into a second persistent store.
- Can raise an access point (`app_net_set_ap_enabled`) for tools that need one.

## Dependencies

`app_config` (shared information), `esp_wifi`, `esp_netif`, `esp_event`,
`mbedtls` (zeroization), `freertos`, `log`.

## Minimal usage

```c
if (app_net_start() != ESP_OK) {
    ESP_LOGW(TAG, "no shared Wi-Fi; the pet stays offline");
}
/* later, from any task */
if (app_net_online()) {
    ESP_LOGI(TAG, "at %s", app_net_ip());
}
```

## Contracts

- `app_net_start()` is idempotent and never fatal: without credentials the
  driver still starts and the device simply stays offline.
- All getters are safe from any task; the IP string is `"-"` while offline.
- Nothing here writes NVS, logs credentials or caches them on disk.
- The access point is opt-in; normal play never touches it.
