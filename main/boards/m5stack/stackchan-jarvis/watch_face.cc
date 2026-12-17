#include "watch_face.h"

#include "application.h"
#include "board.h"
#include "display/display.h"

#include <cstdio>
#include <ctime>

LV_FONT_DECLARE(font_seg_56);
LV_FONT_DECLARE(font_bar_26);
LV_FONT_DECLARE(font_mono_14);
LV_FONT_DECLARE(font_mono_20);

namespace {

constexpr uint32_t kFg = 0xF2F2EE;
constexpr uint32_t kDim = 0x7A7A76;
constexpr uint32_t kIdleMs = 45000;  // sin actividad tanto tiempo -> esfera

lv_obj_t* Label(lv_obj_t* parent, int x, int y, int w, const lv_font_t* font, uint32_t color,
                lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, w);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
    lv_label_set_text(label, "");
    return label;
}

lv_obj_t* Line(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(kDim), 0);
    return obj;
}

// Solo cambia el texto si es distinto: así LVGL no repinta nada sin motivo
void SetText(lv_obj_t* label, const std::string& text) {
    if (text != lv_label_get_text(label)) lv_label_set_text(label, text.c_str());
}

}  // namespace

WatchFace::WatchFace(Display* display) : display_(display) {}

void WatchFace::Build() {
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x000000), 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    // Barra de arriba
    lv_obj_t* name = Label(root_, 12, 6, 120, &font_mono_14, kDim);
    lv_label_set_text(name, "JARVIS");
    battery_ = Label(root_, 200, 6, 108, &font_mono_14, kDim, LV_TEXT_ALIGN_RIGHT);
    Line(root_, 0, 26, 320, 1);

    // Círculo con el tiempo (la "ventana" del Instinct)
    ring_ = lv_obj_create(root_);
    lv_obj_remove_style_all(ring_);
    lv_obj_set_pos(ring_, 232, 34);
    lv_obj_set_size(ring_, 76, 76);
    lv_obj_set_style_radius(ring_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring_, 3, 0);
    lv_obj_set_style_border_color(ring_, lv_color_hex(kFg), 0);
    temp_ = Label(ring_, 0, 14, 76, &font_bar_26, kFg, LV_TEXT_ALIGN_CENTER);
    place_ = Label(ring_, 4, 44, 68, &font_mono_14, kDim, LV_TEXT_ALIGN_CENTER);

    time_ = Label(root_, 10, 56, 230, &font_seg_56, kFg);
    date_ = Label(root_, 14, 126, 300, &font_mono_20, kFg);

    Line(root_, 10, 160, 300, 1);
    for (int i = 0; i < 3; ++i) {
        const int x = 14 + i * 101;
        labels_[i] = Label(root_, x, 170, 92, &font_mono_14, kDim);
        values_[i] = Label(root_, x, 192, 94, &font_bar_26, kFg);
        if (i > 0) Line(root_, x - 8, 170, 1, 56);
    }

    timer_ = lv_timer_create(&WatchFace::TimerCallback, 1000, this);
}

void WatchFace::Start() {
    DisplayLockGuard lock(display_);
    if (root_ == nullptr) Build();
    last_activity_ms_ = lv_tick_get();
}

void WatchFace::TimerCallback(lv_timer_t* timer) { static_cast<WatchFace*>(lv_timer_get_user_data(timer))->Tick(); }

void WatchFace::NoteActivity() { last_activity_ms_ = lv_tick_get(); }

void WatchFace::Show(bool on) {
    if (root_ == nullptr || on == visible_) return;
    visible_ = on;
    if (on) {
        Refresh(true);
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_background(root_);  // debajo de las demás pantallas (Pomodoro, alarma...)
    } else {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
}

void WatchFace::Toggle() {
    DisplayLockGuard lock(display_);
    NoteActivity();
    manual_ = visible_;  // si la quita a mano, no vuelve sola hasta el próximo rato de inactividad
    Show(!visible_);
}

void WatchFace::Hide() {
    DisplayLockGuard lock(display_);
    Show(false);
}

// Una vez por segundo, dentro de LVGL
void WatchFace::Tick() {
    const DeviceState state = Application::GetInstance().GetDeviceState();
    const bool idle = state == kDeviceStateIdle;
    if (!idle) {
        NoteActivity();
        manual_ = false;
        if (visible_) Show(false);  // al hablarle vuelve la cara
        return;
    }
    if (!visible_ && !manual_ && lv_tick_elaps(last_activity_ms_) > kIdleMs) Show(true);
    if (manual_ && lv_tick_elaps(last_activity_ms_) > kIdleMs) manual_ = false;
    if (visible_) Refresh(false);
}

void WatchFace::Refresh(bool force) {
    time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    if (!force && lt.tm_min == last_minute_) return;
    last_minute_ = lt.tm_min;

    char text[48];
    if (lt.tm_year + 1900 < 2024) {
        SetText(time_, "--:--");
    } else {
        snprintf(text, sizeof(text), "%02d:%02d", lt.tm_hour, lt.tm_min);
        SetText(time_, text);
    }
    static const char* kDays[7] = {"DOMINGO", "LUNES", "MARTES", "MI\u00C9RCOLES", "JUEVES", "VIERNES", "S\u00C1BADO"};
    static const char* kMonths[12] = {"ENE", "FEB", "MAR", "ABR", "MAY", "JUN", "JUL", "AGO", "SEP", "OCT", "NOV", "DIC"};
    snprintf(text, sizeof(text), "%s %d %s", kDays[lt.tm_wday], lt.tm_mday, kMonths[lt.tm_mon]);
    SetText(date_, text);

    int level = -1;
    bool charging = false, discharging = false;
    if (Board::GetInstance().GetBatteryLevel(level, charging, discharging) && level >= 0) {
        snprintf(text, sizeof(text), "%s%d%%", charging ? "CARGANDO " : "", level);
        SetText(battery_, text);
    }

    int temperature = 0;
    std::string place;
    if (weather && weather(temperature, place)) {
        snprintf(text, sizeof(text), "%d\u00B0", temperature);
        SetText(temp_, text);
        if (place.size() > 9) place.resize(9);
        for (auto& c : place) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        SetText(place_, place);
    } else {
        SetText(temp_, "--\u00B0");
        SetText(place_, "TIEMPO");
    }

    const std::function<Cell()>* cells[3] = {&alarm_cell, &event_cell, &exam_cell};
    static const char* kDefaults[3] = {"ALARMA", "PR\u00D3XIMO", "EXAMEN"};
    for (int i = 0; i < 3; ++i) {
        Cell cell = *cells[i] ? (*cells[i])() : Cell{};
        SetText(labels_[i], cell.label.empty() ? kDefaults[i] : cell.label);
        SetText(values_[i], cell.value.empty() ? "--" : cell.value);
    }
}
