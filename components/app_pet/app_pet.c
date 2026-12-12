// SPDX-License-Identifier: Apache-2.0
/* Device entry for the ported symbiote.
 *
 * Runs the same engine as the host simulator and adds the panel-side policy:
 *   - touch tap        : poke the creature (disabled while locked)
 *   - AI key single    : show the status HUD for a few seconds
 *   - AI key double    : cycle brightness (persisted)
 *   - AI key long press: lock / unlock (locked = half brightness, touch ignored)
 *   - 30 s idle        : lock automatically to protect the AMOLED
 */
#include "app_pet.h"

#include <math.h>
#include <stdio.h>

#include "app_mirror.h"
#include "app_motion.h"
#include "app_haptics.h"
#include "app_mic.h"
#include "app_net.h"
#include "app_llm.h"
#include "app_portal.h"
#include <stdint.h>
#include <string.h>

#include "bsp/button.h"
#include "bsp/display.h"
#include "bsp/esp_mosaico.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "venom_bridge.h"

static const char *TAG = "app_pet";

#define OUT_RES 480
#define FPS_TARGET 30
#define IDLE_LOCK_US (30 * 1000000LL)
#define HUD_SECONDS 3.0f
/* Fallback access point for the on-device debug portal. */
#define PORTAL_AP_PASSWORD "venompet"
#define LOCKED_MIN_BRIGHTNESS 20

/* Same ladder as the secondary-display firmware: default 50, capped at 80. */
static const int k_brightness_levels[] = {80, 65, 50, 35, 20};
#define BRIGHTNESS_LEVEL_COUNT ((int)(sizeof(k_brightness_levels) / sizeof(int)))

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static SemaphoreHandle_t s_flush_done;
static volatile uint32_t s_tap_pending;
static volatile int s_tap_x;
static volatile int s_tap_y;
static volatile int s_tap_click;
static volatile uint32_t s_tap_count;

static int s_brightness = 50;
static bool s_locked;
/* Read by the debug portal; written by the render task only. */
static volatile float s_fps_report;
/* Set once a frame has reached the panel: the boot guard in main waits for it. */
static volatile bool s_first_frame_done;
static int64_t s_last_activity_us;
static int s_pressed_level = 0;

/* Input liveness: the 2 s status line carries the raw key level and the last
 * touch read, so a dead button/touch path is visible without re-flashing. */
static volatile int s_btn_raw = -1;
static volatile int s_touch_count;
static volatile int s_touch_err = -1;
static volatile uint32_t s_btn_polls;
static volatile uint32_t s_touch_reads;
/* Waking is requested by the input tasks and carried out by the render task,
 * which owns the display, the canvas and the flash budget. */
static volatile int s_wake_request;
/* A wake by level (not by edge) must not fight an input that is stuck active
 * when the panel dims: require the input to read idle at least once per lock. */
static bool s_lock_saw_idle_input = true;

static bool on_flush_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata,
                          void *ctx)
{
    (void)io;
    (void)edata;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    if (s_flush_done) {
        xSemaphoreGiveFromISR(s_flush_done, &woken);
    }
    return woken == pdTRUE;
}

static esp_err_t display_init(void)
{
    ESP_RETURN_ON_ERROR(bsp_power_set_vcc_3v3(true), TAG, "3V3 rail failed");
    const bsp_display_config_t config = BSP_DISPLAY_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(bsp_display_new(&config, &s_panel), TAG, "panel init failed");

    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = on_flush_done};
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_register_event_callbacks(bsp_display_get_panel_io(),
                                                                  &cbs, NULL),
                        TAG, "register flush callback failed");
    return ESP_OK;
}

/* ------------------------------------------------------------ brightness */

static void brightness_load(void)
{
    nvs_handle_t handle;
    int32_t stored = 0;
    if (nvs_open("pet_ui", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_i32(handle, "bright", &stored) == ESP_OK && stored >= 5 && stored <= 80) {
            s_brightness = (int)stored;
        }
        nvs_close(handle);
    }
}

static void brightness_save(void)
{
    nvs_handle_t handle;
    if (nvs_open("pet_ui", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_i32(handle, "bright", s_brightness);
    nvs_commit(handle);
    nvs_close(handle);
}

/* Dimming to half looked like "the screen went off" on a mostly black scene,
 * so the locked level keeps 60% and the wake below is made visible. */
#define LOCKED_BRIGHTNESS_NUM 6
#define LOCKED_BRIGHTNESS_DEN 10

static void brightness_apply(void)
{
    int target = s_brightness;
    if (s_locked) {
        target = s_brightness * LOCKED_BRIGHTNESS_NUM / LOCKED_BRIGHTNESS_DEN;
        if (target < LOCKED_MIN_BRIGHTNESS) {
            target = LOCKED_MIN_BRIGHTNESS;
        }
    }
    bsp_display_brightness_set(target);
}

static bool input_active_now(void)
{
    return (s_btn_raw == s_pressed_level) || (s_touch_count > 0);
}

static void touch_activity(void)
{
    s_last_activity_us = esp_timer_get_time();
}

static void ui_lock(void)
{
    if (s_locked) {
        return;
    }
    s_locked = true;
    s_lock_saw_idle_input = !input_active_now();
    brightness_apply();
    ESP_LOGI(TAG, "locked (brightness %d)", s_brightness * LOCKED_BRIGHTNESS_NUM /
                                               LOCKED_BRIGHTNESS_DEN);
}

static void ui_unlock(void)
{
    if (!s_locked) {
        return;
    }
    s_locked = false;
    brightness_apply();
    touch_activity();
    /* A sleeping pet is a nearly black scene: waking it is what makes the
     * unlock visible, not the brightness step. */
    if (venom_sleeping()) {
        venom_demo("idle");
    }
    venom_hud("AWAKE", HUD_SECONDS);
    ESP_LOGI(TAG, "unlocked (brightness %d)", s_brightness);
}

static void ui_cycle_brightness(void)
{
    int idx = 0;
    for (int i = 0; i < BRIGHTNESS_LEVEL_COUNT; ++i) {
        if (k_brightness_levels[i] == s_brightness) {
            idx = i;
            break;
        }
    }
    s_brightness = k_brightness_levels[(idx + 1) % BRIGHTNESS_LEVEL_COUNT];
    brightness_apply();
    brightness_save();
    char buf[48];
    snprintf(buf, sizeof(buf), "BRIGHTNESS %d", s_brightness);
    venom_hud(buf, HUD_SECONDS);
    ESP_LOGI(TAG, "brightness %d", s_brightness);
}

/* ---------------------------------------------------------------- button */

static void on_button_event(void *handle, void *usr_data);

/* Read-only view for the portal's status page (called from its HTTP task). */
static void pet_status_source(app_portal_status_t *out)
{
    if (out == NULL) {
        return;
    }
    out->state = venom_state_name();
    out->fps = s_fps_report;
    out->locked = s_locked;
    out->brightness = s_brightness;
}


/* Input tasks must stay tiny: the double-click path used to run an NVS commit
 * and a HUD draw on the 3 KB button stack and the task never came back (poll
 * counter froze at 475). Events are queued and handled by the render task,
 * which owns the canvas and has room for flash writes. */
static QueueHandle_t s_button_events;
#define BUTTON_EVENT_QUEUE_DEPTH 4

static void button_task(void *arg)
{
    (void)arg;
    int last_level = 1;
    int last_raw = -1;
    int64_t press_start_us = 0;
    int64_t last_release_us = 0;
    int click_count = 0;
    bool long_fired = false;
    bool wake_consumed = false;

    while (true) {
        const int raw = gpio_get_level(BSP_BUTTON_AI_GPIO);
        const int level = (raw == s_pressed_level) ? 0 : 1; /* 1 = released */
        const int64_t now = esp_timer_get_time();
        s_btn_polls++;
        static bool reported = false;
        if (!reported) {
            reported = true;
            ESP_LOGI(TAG, "AI button raw=%d pressed_level=%d", raw, s_pressed_level);
        }
        s_btn_raw = raw;
        if (raw != last_raw) {
            /* Raw transitions are logged even when they do not map to a press,
             * which separates "wrong polarity" from "pin never moves". */
            ESP_LOGI(TAG, "AI raw %d -> %d", last_raw, raw);
            last_raw = raw;
        }

        if (level != last_level) {
            ESP_LOGI(TAG, "AI key %s (locked=%d)", level ? "released" : "pressed",
                     (int)s_locked);
            last_level = level;
            if (level == 0) {
                /* Waking must not depend on click classification: the very first
                 * press after dimming unlocks and is consumed. */
                if (s_locked) {
                    s_wake_request = 1;
                    wake_consumed = true;
                }
                press_start_us = now;
                long_fired = false;
            } else if (press_start_us > 0) {
                const int64_t held = now - press_start_us;
                ESP_LOGI(TAG, "AI key held %d ms", (int)(held / 1000));
                if (wake_consumed) {
                    wake_consumed = false;
                    click_count = 0;
                } else if (!long_fired && held < 1200000) {
                    if (click_count > 0 && (now - last_release_us) < 350000) {
                        click_count = 0;
                        const int ev = 1;
                        xQueueSend(s_button_events, &ev, 0); /* double */
                    } else {
                        click_count = 1;
                    }
                } else if (!long_fired && held >= 1200000) {
                    /* Long press toggles the lock; the very long press that runs
                     * past 2.5 s opens the portal instead (fired while held). */
                    const int ev = 2;
                    xQueueSend(s_button_events, &ev, 0);
                }
                last_release_us = now;
                press_start_us = 0;
            }
        }

        if (click_count == 1 && last_release_us > 0 &&
            (now - last_release_us) >= 350000) {
            click_count = 0;
            const int ev = 0;
            xQueueSend(s_button_events, &ev, 0); /* single */
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void on_button_event(void *handle, void *usr_data)
{
    (void)handle;
    const int event = (int)(intptr_t)usr_data;
    touch_activity();

    switch (event) {
    case 0: /* single click: original HUD cycle, as upstream's B button */
        ESP_LOGI(TAG, "single click (locked=%d)", (int)s_locked);
        app_haptics_trigger(APP_HAPTIC_TICK);
        if (!s_locked) {
            ESP_LOGI(TAG, "renderer HUD mode %d", venom_toggle_hud());
        }
        break;
    case 1: /* double click: wake when locked, brightness when awake */
        ESP_LOGI(TAG, "double click (locked=%d)", (int)s_locked);
        app_haptics_trigger(APP_HAPTIC_TICK);
        if (s_locked) {
            ui_unlock();
        } else {
            ui_cycle_brightness();
        }
        break;
    case 2: /* long press */
        ESP_LOGI(TAG, "long press (locked=%d)", (int)s_locked);
        app_haptics_trigger(APP_HAPTIC_LONG_PULSE);
        if (s_locked) {
            ui_unlock();
        } else {
            ui_lock();
        }
        break;
    default:
        break;
    }
}

static void button_start(void)
{
    /* iot_button never delivered events for GPIO7, so the key is polled here.
     * The board defines the key as active-low (BSP_BUTTON_ACTIVE_LEVEL == 0)
     * with the internal pull-up doing the idle bias. Enabling the pull-down
     * instead pins the line at 0, which makes a real press indistinguishable
     * from idle: that was the "key does nothing" bug. */
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << BSP_BUTTON_AI_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "AI button GPIO init failed");
        return;
    }
    s_pressed_level = BSP_BUTTON_ACTIVE_LEVEL;
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "AI button GPIO%d idle=%d pressed=%d", (int)BSP_BUTTON_AI_GPIO,
             gpio_get_level(BSP_BUTTON_AI_GPIO), s_pressed_level);
    if (xTaskCreate(button_task, "pet_button", 3072, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot start AI button task");
    }
}

/* ----------------------------------------------------------------- touch */

static void touch_task(void *arg)
{
    (void)arg;
    bool pressed = false;
    int release_ticks = 0;
    int64_t s_prev_touch_us = 0;
    int s_tap_clicks = 0;

    while (true) {
        esp_lcd_touch_point_data_t points[CONFIG_ESP_LCD_TOUCH_MAX_POINTS] = {0};
        uint8_t count = 0;
        const esp_err_t read_err = esp_lcd_touch_read_data(s_touch);
        s_touch_err = (int)read_err;
        s_touch_reads++;
        if (read_err == ESP_OK &&
            esp_lcd_touch_get_data(s_touch, points, &count,
                                   CONFIG_ESP_LCD_TOUCH_MAX_POINTS) != ESP_OK) {
            count = 0;
        }
        s_touch_count = (int)count;
        if (count > 0 && !pressed) {
            pressed = true;
            release_ticks = 0;
            ESP_LOGI(TAG, "touch down count=%u at %d,%d", (unsigned)count, (int)points[0].x,
                     (int)points[0].y);
            if (s_locked) {
                /* First touch only wakes the panel; the render task performs the
                 * wake (canvas, HUD and possibly a state change). */
                s_wake_request = 1;
            } else {
                const int64_t now_us = esp_timer_get_time();
                if (s_prev_touch_us != 0 && (now_us - s_prev_touch_us) < 380 * 1000) {
                    s_tap_clicks = (s_tap_clicks >= 3) ? 3 : (s_tap_clicks + 1);
                } else {
                    s_tap_clicks = 1;
                }
                s_prev_touch_us = now_us;
                s_tap_x = (int)points[0].x;
                s_tap_y = (int)points[0].y;
                s_tap_click = s_tap_clicks;
                s_tap_pending = 1;
                s_tap_count++;
                touch_activity();
            }
        } else if (count == 0 && pressed) {
            if (++release_ticks >= 2) {
                pressed = false;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* ------------------------------------------------------------- main loop */

static void pet_task(void *arg)
{
    (void)arg;
    int64_t last = esp_timer_get_time();
    uint32_t frames = 0;
    int64_t fps_mark = last;
    float fps = (float)FPS_TARGET;

    /* Head-node step statistics: the crawl twitch was a per-frame teleport, so
     * the 2 s summary reports the mean and worst step to keep it observable. */
    float step_sum = 0.0f;
    float step_max = 0.0f;
    uint32_t step_frames = 0;
    float head_x = 0.0f;
    float head_y = 0.0f;
    bool have_head = false;
    float acc_x = 0.0f;
    float acc_y = 0.0f;
    float acc_z = 1.0f;
    float gravity_x = 0.0f;
    float gravity_y = 0.0f;
    float prev_acc_x = 0.0f;
    float prev_acc_y = 0.0f;
    float prev_acc_z = 1.0f;
    bool have_prev_acc = false;
    float last_log_gx = 0.0f;
    float last_log_gy = 0.0f;
    uint32_t acc_changes = 0;
    float mic_db = 0.0f;
    uint32_t mic_seq = 0;

    while (true) {
        const int64_t now = esp_timer_get_time();
        float dt = (now - last) / 1000000.0f;
        last = now;
        if (dt > 0.1f) {
            dt = 0.1f;
        }

        /* Wake by level, not only by edge. A press or touch that started before
         * the dim (or an edge the poller missed) would otherwise never wake the
         * panel; the idle-input latch keeps a stuck signal from fighting the
         * lock. */
        int button_event = 0;
        while (s_button_events != NULL &&
               xQueueReceive(s_button_events, &button_event, 0) == pdTRUE) {
            on_button_event(NULL, (void *)(intptr_t)button_event);
        }
        if (s_wake_request) {
            s_wake_request = 0;
            ui_unlock();
        }
        if (s_locked) {
            if (!input_active_now()) {
                s_lock_saw_idle_input = true;
            } else if (s_lock_saw_idle_input) {
                ui_unlock();
            }
        } else if (input_active_now()) {
            touch_activity();
        }

        if (!s_locked && (now - s_last_activity_us) > IDLE_LOCK_US) {
            ui_lock();
        }

        /* A screen poke is not the upstream A-button jolt: hand the position and
         * the tap count to the engine so it answers where the finger landed. */
        if (s_tap_pending) {
            s_tap_pending = 0;
            venom_tap_at(s_tap_x, s_tap_y, s_tap_click);
            app_haptics_trigger(APP_HAPTIC_TICK);
        }

        /* Upstream chain: the filter output *is* the gravity vector, zero when
         * the device lies flat, and the filtered Y drives the upside-down test. */
        if (app_motion_read(&acc_x, &acc_y, &acc_z)) {
            app_motion_gravity(&gravity_x, &gravity_y);
            venom_set_orientation(app_motion_upside_down() ? 1 : 0);
        }
        venom_set_sensors(acc_x, acc_y, acc_z, 0.0f, 0.0f, 0);
        app_mic_block_t mic_block;
        if (app_mic_latest(&mic_block)) {
            mic_db = mic_block.db;
            mic_seq = mic_block.sequence;
            venom_set_audio(mic_block.sequence, mic_block.db, mic_block.bands[0],
                            mic_block.bands[1], mic_block.bands[2], mic_block.bands[3],
                            mic_block.bands[4]);
        }
        /* The upstream A-button jolt has no device equivalent: the touch panel
         * runs its own poke reaction (venom_tap_at) and the AI key is the HUD
         * and lock control, so the jolt input stays at zero. */
        venom_update(dt, gravity_x, gravity_y, 0.0f, fps);

        /* Haptics mirror the engine's own interaction events (upstream fires
         * them from the same places in the loop). */
        const unsigned events = venom_take_events();
        if (events & VENOM_EVENT_IMPACT) {
            app_haptics_trigger(APP_HAPTIC_SPLAT);
        }
        if (events & VENOM_EVENT_SWALLOW) {
            app_haptics_trigger(APP_HAPTIC_SWALLOW);
        }
        if (events & VENOM_EVENT_SLING) {
            ESP_LOGI(TAG, "event sling (shake throw)");
            app_haptics_trigger(APP_HAPTIC_SLING);
        }
        if (events & VENOM_EVENT_TAP) {
            ESP_LOGI(TAG, "event tap");
        }
        if (events & VENOM_EVENT_DIZZY) {
            ESP_LOGI(TAG, "event dizzy (shake limit)");
        }
        if (events & (VENOM_EVENT_TAP | VENOM_EVENT_DIZZY | VENOM_EVENT_NOTE)) {
            app_haptics_trigger(APP_HAPTIC_TICK);
        }

        /* Tilt changes are logged sparsely: the retained log rotates the 2 s
         * status lines away within seconds, and this is the only way to check
         * the axis mapping without a live stream. */
        if (fabsf(gravity_x - last_log_gx) > 0.2f || fabsf(gravity_y - last_log_gy) > 0.2f) {
            last_log_gx = gravity_x;
            last_log_gy = gravity_y;
            ESP_LOGI(TAG, "tilt acc=%.2f,%.2f,%.2f g=%.2f,%.2f", acc_x, acc_y, acc_z,
                     gravity_x, gravity_y);
        }

        if (have_prev_acc) {
            const float jerk = fabsf(acc_x - prev_acc_x) + fabsf(acc_y - prev_acc_y) +
                               fabsf(acc_z - prev_acc_z);
            if (jerk > 0.002f) {
                ++acc_changes;
            }
        }
        prev_acc_x = acc_x;
        prev_acc_y = acc_y;
        prev_acc_z = acc_z;
        have_prev_acc = true;
        app_haptics_service();

        if (have_head) {
            float nx = 0.0f;
            float ny = 0.0f;
            venom_node(0, &nx, &ny, NULL, NULL);
            const float step = sqrtf((nx - head_x) * (nx - head_x) +
                                     (ny - head_y) * (ny - head_y));
            step_sum += step;
            if (step > step_max) {
                step_max = step;
            }
            step_frames++;
            head_x = nx;
            head_y = ny;
        } else {
            venom_node(0, &head_x, &head_y, NULL, NULL);
            have_head = true;
        }

        uint16_t *canvas = venom_canvas_buffer();
        if (canvas) {
            app_mirror_publish(canvas);
            if (s_flush_done) {
                xSemaphoreTake(s_flush_done, 0);
            }
            const esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, OUT_RES, OUT_RES,
                                                            canvas);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "draw failed: %s", esp_err_to_name(err));
            } else {
                xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(100));
            }
        }

        frames++;
        if (now - fps_mark > 2000000) {
            fps = frames * 1000000.0f / (now - fps_mark);
            s_fps_report = fps;
            const float step_avg = step_frames ? step_sum / (float)step_frames : 0.0f;
            unsigned imu_ok = 0;
            unsigned imu_fail = 0;
            app_motion_stats(&imu_ok, &imu_fail);
            ESP_LOGI(TAG,
                     "fps %.1f state=%s taps=%lu locked=%d bri=%d move %.1f/%.1f "
                     "btn=%d/%lu touch=%d/%d/%lu acc=%.2f,%.2f,%.2f g=%.2f,%.2f imu=%u/%u av=%lu "
                     "mic=%.0f/%lu",
                     fps, venom_state_name(), (unsigned long)s_tap_count, (int)s_locked,
                     s_brightness, step_avg, step_max, s_btn_raw,
                     (unsigned long)s_btn_polls, s_touch_count, s_touch_err,
                     (unsigned long)s_touch_reads, acc_x, acc_y, acc_z, gravity_x,
                     gravity_y, imu_ok, imu_fail, (unsigned long)acc_changes, mic_db,
                     (unsigned long)mic_seq);
            /* The panel HUD is the only on-device place that shows the console
             * address; feed it whenever the link state or address changes. */
            venom_set_net_info(app_net_online() ? app_net_ip() : "");

            frames = 0;
            fps_mark = now;
            step_sum = 0.0f;
            step_max = 0.0f;
            step_frames = 0;

        }

        const int64_t spent = esp_timer_get_time() - now;
        const int64_t budget = 1000000 / FPS_TARGET;
        if (spent < budget) {
            vTaskDelay(pdMS_TO_TICKS((budget - spent) / 1000));
        }
    }
}

esp_err_t app_pet_start(void)
{
    s_flush_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_flush_done, ESP_ERR_NO_MEM, TAG, "flush semaphore");
    s_button_events = xQueueCreate(BUTTON_EVENT_QUEUE_DEPTH, sizeof(int));
    ESP_RETURN_ON_FALSE(s_button_events, ESP_ERR_NO_MEM, TAG, "button event queue");

    ESP_RETURN_ON_ERROR(display_init(), TAG, "display init failed");

    brightness_load();
    if (s_brightness < 5 || s_brightness > 80) {
        s_brightness = 50;
    }
    brightness_apply();

    venom_init();
    uint16_t *canvas = venom_canvas_buffer();
    ESP_RETURN_ON_FALSE(canvas != NULL, ESP_ERR_NO_MEM, TAG, "canvas buffer");
    ESP_LOGI(TAG, "canvas %dx%d brightness %d", venom_canvas_width(), venom_canvas_height(),
             s_brightness);

    /* Diagnostics only: a failure here must not cost the animation. */
    if (app_mirror_start(venom_canvas_width(), venom_canvas_height()) != ESP_OK) {
        ESP_LOGW(TAG, "screen mirror unavailable; screenshots stay disabled");
    }
    if (app_motion_start() != ESP_OK) {
        ESP_LOGW(TAG, "accelerometer unavailable; gravity stays fixed");
    }
    if (app_haptics_init() != ESP_OK) {
        ESP_LOGW(TAG, "haptic motor unavailable; no vibration feedback");
    } else {
        /* Self test: a boot pulse makes a dead motor obvious without tools.
         * Remove once the motor is confirmed on hardware. */
        app_haptics_trigger(APP_HAPTIC_LONG_PULSE);
    }
    if (app_mic_start() != ESP_OK) {
        ESP_LOGW(TAG, "microphone unavailable; audio stays silent");
    }
    /* Network is optional: without Vibe credentials or an API key the engine
     * keeps answering consciousness requests from its local heuristics. */
    if (app_net_start() != ESP_OK) {
        ESP_LOGW(TAG, "no shared Wi-Fi; the pet stays offline");
    }
    /* app_llm_start() reads persisted configuration; it is started later from a
     * separate task so a slow or damaged NVS page can never block the boot. */

    touch_activity();
    venom_update(1.0f / FPS_TARGET, 0.0f, 0.0f, 0.0f, (float)FPS_TARGET);
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, OUT_RES, OUT_RES, canvas);
    xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(200));
    s_first_frame_done = true;

    button_start();

    BaseType_t ok = xTaskCreatePinnedToCore(pet_task, "pet", 8192, NULL, 6, NULL, 1);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "pet task");

    if (bsp_touch_new(bsp_display_get_rotation(), &s_touch) == ESP_OK) {
        xTaskCreate(touch_task, "pet_touch", 3072, NULL, 4, NULL);
        ESP_LOGI(TAG, "touch ready");
    } else {
        ESP_LOGW(TAG, "touch unavailable; pet still animates");
    }

    ESP_LOGI(TAG, "symbiote running at %dx%d", OUT_RES, OUT_RES);

    /* Debug page: reachable over the station link, and the access point is opt-in
     * (AI key held for 2.5 s). Starting it here keeps the HTTP server off the
     * boot path. */
    app_portal_set_status_source(pet_status_source);
    if (app_portal_start() != ESP_OK) {
        ESP_LOGW(TAG, "debug portal unavailable");
    }
    return ESP_OK;
}

float app_pet_fps(void)
{
    return s_fps_report;
}

bool app_pet_first_frame_done(void)
{
    return s_first_frame_done;
}

bool app_pet_locked(void)
{
    return s_locked;
}

int app_pet_brightness(void)
{
    return s_brightness;
}
