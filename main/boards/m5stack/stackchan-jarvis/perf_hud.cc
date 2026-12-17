#include "perf_hud.h"

#include <esp_heap_caps.h>
#include <esp_lvgl_port.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>

LV_FONT_DECLARE(font_console_13);

namespace {

lv_obj_t* g_label = nullptr;
uint32_t g_frames = 0;
int64_t g_last_us = 0;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
configRUN_TIME_COUNTER_TYPE g_idle_last[2] = {0, 0};
#endif

void OnFlush(lv_event_t*) { ++g_frames; }

void Update(lv_timer_t*) {
    if (lv_obj_has_flag(g_label, LV_OBJ_FLAG_HIDDEN)) {
        g_frames = 0;
        g_last_us = 0;
        return;  // oculto: no gasta nada
    }
    const int64_t now = esp_timer_get_time();
    const float seconds = g_last_us ? (now - g_last_us) / 1e6f : 1.0f;
    char cpu[32] = "CPU ?";
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    int busy[2] = {0, 0};
    // Tiempo de las tareas IDLE0/IDLE1 (lo que le sobra a cada núcleo)
    configRUN_TIME_COUNTER_TYPE idle_now[2] = {0, 0};
    static TaskStatus_t tasks[48];
    const UBaseType_t count = uxTaskGetSystemState(tasks, 48, nullptr);
    for (UBaseType_t i = 0; i < count; ++i) {
        const char* name = tasks[i].pcTaskName;
        if (name[0] == 'I' && name[1] == 'D' && name[2] == 'L' && name[3] == 'E') {
            const int core = name[4] == '1' ? 1 : 0;
            idle_now[core] = tasks[i].ulRunTimeCounter;
        }
    }
    for (int core = 0; core < 2; ++core) {
        const configRUN_TIME_COUNTER_TYPE idle = idle_now[core];
        if (g_last_us) {
            const float idle_us = static_cast<float>(idle - g_idle_last[core]);
            busy[core] = 100 - static_cast<int>(100.0f * idle_us / (seconds * 1e6f));
            if (busy[core] < 0) busy[core] = 0;
            if (busy[core] > 100) busy[core] = 100;
        }
        g_idle_last[core] = idle;
    }
    snprintf(cpu, sizeof(cpu), "CPU %d/%d%%", busy[0], busy[1]);
#endif
    const int fps = static_cast<int>(g_frames / seconds + 0.5f);
    g_frames = 0;
    g_last_us = now;

    wifi_ap_record_t ap = {};
    const int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    char text[160];
    snprintf(text, sizeof(text), "RAM %uK (min %uK) PSRAM %uK\n%s  %d fps  wifi %d dBm",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), cpu, fps, rssi);
    lv_label_set_text(g_label, text);
}

}  // namespace

void PerfHud::Start(bool visible) {
    if (!lvgl_port_lock(0)) return;
    g_label = lv_label_create(lv_layer_sys());
    lv_obj_set_width(g_label, LV_PCT(100));
    lv_obj_align(g_label, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_text_font(g_label, &font_console_13, 0);
    lv_obj_set_style_text_color(g_label, lv_color_hex(0xFFFF66), 0);
    lv_obj_set_style_bg_color(g_label, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(g_label, 190, 0);
    lv_label_set_long_mode(g_label, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(g_label, "midiendo...");
    if (!visible) lv_obj_add_flag(g_label, LV_OBJ_FLAG_HIDDEN);
    lv_display_add_event_cb(lv_display_get_default(), OnFlush, LV_EVENT_REFR_READY, nullptr);
    lv_timer_create(Update, 1000, nullptr);
    lvgl_port_unlock();
}

void PerfHud::Toggle() {
    if (g_label == nullptr || !lvgl_port_lock(100)) return;
    if (lv_obj_has_flag(g_label, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(g_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(g_label, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_unlock();
}
