#include "car_screen.h"

#include "application.h"
#include "display/display.h"
#include "mcp_server.h"
#include "phone_link.h"
#include "screen_kit.h"
#include "tool_group.h"
#include "sdkconfig.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

LV_FONT_DECLARE(font_console_13);
LV_FONT_DECLARE(font_console_16);
LV_FONT_DECLARE(font_console_40);
LV_FONT_DECLARE(font_console_48);

#define TAG "CarScreen"

namespace {

constexpr int kIcon = 96;
constexpr uint32_t kBg = 0x000000;
constexpr uint32_t kBg2 = 0x000000;
constexpr uint32_t kSoft = 0x8A8A86;
constexpr uint32_t kAmber = 0x000000;  // aviso de giro: tarjeta en negativo (blanca con letras negras)

lv_obj_t* Glass(lv_obj_t* parent, int x, int y, int w, int h, int radius) {
    // Estilo Instinct: marco fino, sin transparencias (más barato de dibujar)
    lv_obj_t* obj = kit::Box(parent, x, y, w, h, radius, 0x000000);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(0x6E6E6A), 0);
    return obj;
}

// "300 m" -> 300; "1,2 km" -> 1200; -1 si no es una distancia
int Meters(const std::string& text) {
    const char* s = text.c_str();
    while (*s == ' ') ++s;
    if (*s < '0' || *s > '9') return -1;
    char* end = nullptr;
    std::string number;
    for (const char* p = s; *p && ((*p >= '0' && *p <= '9') || *p == ',' || *p == '.'); ++p) {
        number.push_back(*p == ',' ? '.' : *p);
    }
    const double value = strtod(number.c_str(), &end);
    const size_t unit_at = text.find_first_not_of("0123456789,. ");
    if (unit_at == std::string::npos) return -1;
    const std::string rest = text.substr(unit_at);
    if (rest.rfind("km", 0) == 0) return static_cast<int>(value * 1000);
    if (rest.rfind("m", 0) == 0) return static_cast<int>(value);
    return -1;
}

// Solo caracteres que tiene la fuente grande de la distancia
bool FitsBigFont(const std::string& text) {
    if (text.empty() || text.size() > 8) return false;
    for (char c : text) {
        if (!strchr("0123456789,.:- kmh", c)) return false;
    }
    return true;
}

}  // namespace

CarScreen::CarScreen(Display* display) : display_(display) {}

// ---------------------------------------------------------------------------
// Pantalla
// ---------------------------------------------------------------------------

void CarScreen::Build() {
    if (root_ != nullptr) return;
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_grad_color(root_, lv_color_hex(kBg2), 0);
    lv_obj_set_style_bg_grad_dir(root_, LV_GRAD_DIR_VER, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    // Barra de arriba
    clock_ = kit::Text(root_, 16, 9, 80, &font_console_16, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_t* title = kit::Text(root_, 96, 11, 128, &font_console_13, kSoft);
    lv_label_set_text(title, "MODO COCHE");
    state_dot_ = kit::Box(root_, 206, 15, 8, 8, LV_RADIUS_CIRCLE, 0x3B4270);
    phone_ = kit::Text(root_, 214, 11, 94, &font_console_13, kSoft, LV_TEXT_ALIGN_RIGHT);

    // Tarjeta de navegación
    card_ = Glass(root_, 12, 34, 296, 130, 18);
    for (int i = 0; i < 2; ++i) {
        icon_buf_[i] = static_cast<uint32_t*>(heap_caps_calloc(kIcon * kIcon, 4, MALLOC_CAP_SPIRAM));
        icon_dsc_[i].header.magic = LV_IMAGE_HEADER_MAGIC;
        icon_dsc_[i].header.cf = LV_COLOR_FORMAT_ARGB8888;
        icon_dsc_[i].header.w = kIcon;
        icon_dsc_[i].header.h = kIcon;
        icon_dsc_[i].header.stride = kIcon * 4;
        icon_dsc_[i].data_size = kIcon * kIcon * 4;
        icon_dsc_[i].data = reinterpret_cast<const uint8_t*>(icon_buf_[i]);
    }
    icon_ = lv_image_create(card_);
    lv_obj_set_pos(icon_, 12, 16);
    lv_obj_add_flag(icon_, LV_OBJ_FLAG_HIDDEN);
    distance_ = kit::Text(card_, 118, 10, 170, &font_console_48, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    directions_ = lv_label_create(card_);
    lv_obj_set_pos(directions_, 118, 70);
    lv_obj_set_size(directions_, 168, 44);
    lv_obj_set_style_text_font(directions_, &font_console_16, 0);
    lv_obj_set_style_text_color(directions_, lv_color_hex(0xDDE3FF), 0);
    lv_label_set_long_mode(directions_, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(directions_, "");

    // Sin navegación: reloj grande dentro de la tarjeta
    idle_ = kit::Group(card_, 0, 0, 294, 128);
    idle_clock_ = kit::Text(idle_, 0, 14, 294, &font_console_40, 0xFFFFFF);
    idle_date_ = kit::Text(idle_, 0, 64, 294, &font_console_13, kSoft);
    idle_hint_ = kit::Text(idle_, 10, 92, 274, &font_console_13, 0x7F88C0);

    trip_ = kit::Text(root_, 12, 170, 296, &font_console_13, kSoft);

    // Música
    music_ = kit::Box(root_, 0, 200, 320, 40, 0, 0xF2F2EE);  // barra blanca abajo, como el Instinct
    music_dot_ = kit::Box(music_, 14, 15, 10, 10, LV_RADIUS_CIRCLE, 0x000000);
    music_label_ = kit::Text(music_, 32, 10, 276, &font_console_16, 0x000000, LV_TEXT_ALIGN_LEFT,
                             LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);

    // Aviso de notificación
    toast_ = kit::Box(root_, 20, 40, 280, 56, 14, 0x0F1630);
    lv_obj_set_style_bg_opa(toast_, 240, 0);
    lv_obj_set_style_border_width(toast_, 1, 0);
    lv_obj_set_style_border_color(toast_, lv_color_hex(0x34D399), 0);
    toast_label_ = lv_label_create(toast_);
    lv_obj_set_pos(toast_label_, 12, 6);
    lv_obj_set_size(toast_label_, 256, 44);
    lv_obj_set_style_text_font(toast_label_, &font_console_13, 0);
    lv_obj_set_style_text_color(toast_label_, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_long_mode(toast_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_add_flag(toast_, LV_OBJ_FLAG_HIDDEN);

    timer_ = lv_timer_create(&CarScreen::TimerCallback, 500, this);
}

void CarScreen::TimerCallback(lv_timer_t* timer) {
    static_cast<CarScreen*>(lv_timer_get_user_data(timer))->Tick();
}

// Cada medio segundo (dentro de LVGL): reloj, estado de la conversación y avisos
void CarScreen::Tick() {
    if (root_ == nullptr || lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN)) return;
    time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    char text[48];
    snprintf(text, sizeof(text), "%02d:%02d", lt.tm_hour, lt.tm_min);
    lv_label_set_text(clock_, text);
    lv_label_set_text(idle_clock_, text);
    static const char* kDays[7] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes",
                                   "sábado"};
    static const char* kMonths[12] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio",
                                      "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
    snprintf(text, sizeof(text), "%s, %d de %s", kDays[lt.tm_wday], lt.tm_mday, kMonths[lt.tm_mon]);
    lv_label_set_text(idle_date_, text);

    // Punto de estado: verde escuchando, cian hablando, violeta pensando
    const DeviceState state = Application::GetInstance().GetDeviceState();
    uint32_t color = 0x3B4270;
    if (state == kDeviceStateListening) color = 0x34D399;
    else if (state == kDeviceStateSpeaking) color = 0x5FE3FF;
    else if (state == kDeviceStateConnecting) color = 0xA78BFA;
    lv_obj_set_style_bg_color(state_dot_, lv_color_hex(color), 0);

    if (!lv_obj_has_flag(toast_, LV_OBJ_FLAG_HIDDEN) && static_cast<int32_t>(lv_tick_get() - toast_until_) >= 0) {
        lv_obj_add_flag(toast_, LV_OBJ_FLAG_HIDDEN);
    }
    RefreshPhone();
    if (!lv_obj_has_flag(idle_, LV_OBJ_FLAG_HIDDEN)) RefreshNavigation();
}

void CarScreen::RefreshPhone() {
    auto& link = PhoneLink::Get();
    char text[32];
    if (!link.connected()) {
        snprintf(text, sizeof(text), "SIN MÓVIL");
    } else if (link.phone_battery() >= 0) {
        snprintf(text, sizeof(text), "MÓVIL %d%%", link.phone_battery());
    } else {
        snprintf(text, sizeof(text), "MÓVIL OK");
    }
    lv_label_set_text(phone_, text);
}

void CarScreen::RefreshNavigation() {
    const PhoneLink::Navigation nav = PhoneLink::Get().GetNavigation();
    const bool active = nav.active && (!nav.title.empty() || !nav.directions.empty());
    if (active) {
        lv_obj_add_flag(idle_, LV_OBJ_FLAG_HIDDEN);
        const bool big = FitsBigFont(nav.title);
        lv_label_set_text(distance_, big ? nav.title.c_str() : "");
        std::string directions = big ? nav.directions : nav.title + (nav.directions.empty() ? "" : ". " + nav.directions);
        directions = kit::ScreenText(directions, 70);
        lv_label_set_text(directions_, directions.c_str());
        std::string trip;
        if (!nav.eta.empty()) trip += "Llegada " + nav.eta;
        if (!nav.duration.empty()) trip += (trip.empty() ? "" : "  ·  ") + nav.duration;
        if (!nav.distance.empty()) trip += (trip.empty() ? "" : "  ·  ") + nav.distance;
        trip = kit::ScreenText(trip, 46);
        lv_label_set_text(trip_, trip.c_str());

        const int meters = Meters(nav.title);
        turn_alert_ = meters < 0 ? 0 : (meters <= 50 ? 2 : (meters <= 150 ? 1 : 0));
        // Giro cerca: la tarjeta se pone en negativo (blanca) para que se vea de reojo
        const bool alert = turn_alert_ > 0;
        lv_obj_set_style_bg_color(card_, lv_color_hex(alert ? 0xF2F2EE : 0x000000), 0);
        kit::SetColor(distance_, alert ? 0x000000 : 0xFFFFFF);
        kit::SetColor(directions_, alert ? 0x000000 : 0xDDDDDA);
        static bool last_alert = false;
        if (alert != last_alert) {
            last_alert = alert;
            RefreshIcon();  // la flecha cambia de color con la tarjeta
        }
        if (!nav.has_icon) lv_obj_add_flag(icon_, LV_OBJ_FLAG_HIDDEN);
    } else {
        turn_alert_ = 0;
        lv_obj_remove_flag(idle_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(icon_, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(distance_, "");
        lv_label_set_text(directions_, "");
        lv_label_set_text(trip_, "");
        lv_obj_set_style_bg_color(card_, lv_color_hex(0x000000), 0);
        const char* hint = PhoneLink::Get().connected()
                               ? "Abre Google Maps y empieza una ruta"
                               : "Conecta el móvil: app Chronos > Jarvis";
        std::string hint_text = hint;
        if (!nav.directions.empty() && PhoneLink::Get().connected()) hint_text = nav.directions;
        if (PhoneLink::Get().connected()) {
            // Diagnóstico: cuántos datos llegan del móvil y cuántos son de Maps
            char counts[48];
            snprintf(counts, sizeof(counts), " (datos %d, Maps %d)", PhoneLink::Get().packets(),
                     PhoneLink::Get().nav_packets());
            hint_text = kit::ScreenText(hint_text, 26) + counts;
        }
        hint_text = kit::ScreenText(hint_text, 46);
        lv_label_set_text(idle_hint_, hint_text.c_str());
    }
}

void CarScreen::RefreshIcon() {
    const PhoneLink::Navigation nav = PhoneLink::Get().GetNavigation();
    const int next = icon_index_ ^ 1;
    uint32_t* buf = icon_buf_[next];
    if (buf == nullptr || !nav.active || !nav.has_icon) {
        lv_obj_add_flag(icon_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const uint32_t on = 0xFF000000u | (turn_alert_ > 0 ? 0x000000 : 0xFFFFFF);
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 48; ++x) {
            const int bit = y * 48 + x;
            const bool lit = (nav.icon[bit / 8] >> (7 - bit % 8)) & 1;
            const uint32_t c = lit ? on : 0;
            uint32_t* p = buf + (y * 2) * kIcon + x * 2;
            p[0] = p[1] = p[kIcon] = p[kIcon + 1] = c;
        }
    }
    icon_index_ = next;
    lv_image_set_src(icon_, &icon_dsc_[next]);  // otro búfer: LVGL no reutiliza nada viejo
    lv_obj_remove_flag(icon_, LV_OBJ_FLAG_HIDDEN);
}

void CarScreen::RefreshMusic() {
    const PhoneLink::Music music = PhoneLink::Get().GetMusic();
    std::string text = music.title;
    if (!music.artist.empty()) text += (text.empty() ? "" : "  ·  ") + music.artist;
    if (text.empty()) text = PhoneLink::Get().connected() ? "Nada sonando" : "Sin música";
    text = kit::ScreenText(text, 80);
    lv_label_set_text(music_label_, text.c_str());
    lv_obj_set_style_bg_opa(music_dot_, music.playing ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(music_dot_, 2, 0);
    lv_obj_set_style_border_color(music_dot_, lv_color_hex(0x000000), 0);
}

void CarScreen::RefreshAll() {
    Build();
    RefreshNavigation();
    RefreshIcon();
    RefreshMusic();
    RefreshPhone();
    Tick();
}

void CarScreen::ShowToast(const std::string& text) {
    const std::string clean = kit::ScreenText(text, 110);
    lv_label_set_text(toast_label_, clean.c_str());
    lv_obj_remove_flag(toast_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(toast_);
    toast_until_ = lv_tick_get() + 6000;
}

void CarScreen::SetCarMode(bool on, bool automatic) {
    {
        DisplayLockGuard lock(display_);
        Build();
        if (on) {
            RefreshAll();
            lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(root_);
        } else {
            lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    // El Bluetooth solo está encendido en el modo coche: así no le quita antena al wifi en casa
    if (on) {
        EnableBluetooth();
    } else if (!keep_bluetooth_) {
        PhoneLink::Get().SetEnabled(false);
    }
    if (car_mode_ != on && on_car_mode) on_car_mode(on);
    car_mode_ = on;
    auto_mode_ = on && automatic;
    if (!on) turn_alert_ = 0;
}

// ---------------------------------------------------------------------------
// Eventos del móvil (llegan por Application::Schedule, en el bucle principal)
// ---------------------------------------------------------------------------

void CarScreen::OnPhoneEvent(int event) {
    using E = PhoneLink::Event;
    switch (static_cast<E>(event)) {
        case E::kNavigation: {
            const bool active = PhoneLink::Get().GetNavigation().active;
            if (active && !car_mode_ && !user_off_) {
                SetCarMode(true, true);  // empieza una ruta: modo coche solo
            } else if (!active && car_mode_ && auto_mode_) {
                SetCarMode(false, false);
            }
            if (!active) user_off_ = false;  // la próxima ruta vuelve a encenderlo
            if (car_mode_) {
                DisplayLockGuard lock(display_);
                RefreshNavigation();
            }
            break;
        }
        case E::kNavigationIcon:
            if (car_mode_) {
                DisplayLockGuard lock(display_);
                RefreshIcon();
            }
            break;
        case E::kMusic: {
            const PhoneLink::Music music = PhoneLink::Get().GetMusic();
            if (car_mode_) {
                DisplayLockGuard lock(display_);
                RefreshMusic();
            } else if (music.playing && !music.title.empty() && music.title != last_song_) {
                std::string text = "Suena: " + music.title + (music.artist.empty() ? "" : " - " + music.artist);
                display_->ShowNotification(kit::ScreenText(text, 60), 5000);
            }
            if (!music.title.empty()) last_song_ = music.title;
            break;
        }
        case E::kNotification: {
            auto notices = PhoneLink::Get().GetNotices(1);
            if (notices.empty()) break;
            const auto& n = notices.back();
            std::string text = n.app + (n.title.empty() ? "" : " · " + n.title) + ": " + n.message;
            if (car_mode_) {
                DisplayLockGuard lock(display_);
                ShowToast(text);
            } else {
                display_->ShowNotification(kit::ScreenText(text, 60), 6000);
            }
            if (flash_leds) flash_leds(0x34D399, 1500);
            break;
        }
        case E::kConnection:
            if (flash_leds) flash_leds(PhoneLink::Get().connected() ? 0x5FE3FF : 0x6B7280, 1200);
            if (car_mode_) {
                DisplayLockGuard lock(display_);
                RefreshAll();
            }
            break;
        case E::kPhoneBattery:
            break;
    }
}

void CarScreen::StartBluetooth() {
    auto& link = PhoneLink::Get();
    link.on_event = [this](PhoneLink::Event event) {
        Application::GetInstance().Schedule([this, event]() { OnPhoneEvent(static_cast<int>(event)); });
    };
}

void CarScreen::EnableBluetooth() {
    auto& link = PhoneLink::Get();
    if (link.started()) {
        link.SetEnabled(true);
        return;
    }
    if (bluetooth_starting_) return;
    bluetooth_starting_ = true;
    // NimBLE se arranca en su propia tarea para no frenar al robot
    xTaskCreate(
        [](void*) {
            PhoneLink::Get().SetEnabled(true);
            if (!PhoneLink::Get().Start("Jarvis")) ESP_LOGE(TAG, "No se pudo arrancar el Bluetooth");
            vTaskDelete(nullptr);
        },
        "phone_start", 4096, nullptr, 2, nullptr);
}

// ---------------------------------------------------------------------------
// Herramientas para la IA
// ---------------------------------------------------------------------------

void CarScreen::RegisterTools() {
    ToolGroup mcp("self.phone",
                  "Móvil del usuario conectado por Bluetooth (app Chronos): música (Spotify u otra app), "
                  "notificaciones, buscar el móvil, navegación de Google Maps y modo coche.");

    mcp.AddTool("self.phone.status",
                "Estado del móvil: si está conectado, su batería, la canción que suena y la ruta de Google Maps "
                "en curso (próximo giro, llegada). Úsalo cuando pregunte qué suena, cuánto falta o a qué hora "
                "llega. Phone status.",
                PropertyList(), [](const PropertyList&) -> ToolResult {
                    auto& link = PhoneLink::Get();
#if !CONFIG_BT_NIMBLE_ENABLED
                    return std::string("Esta versión del firmware no lleva Bluetooth (se quitó para que vaya "
                                       "fluido), así que no puede conectar con el móvil.");
#endif
                    if (!link.started() || !link.enabled()) {
                        return std::string("El Bluetooth del robot está apagado para que el wifi vaya fluido. "
                                           "Se enciende con el modo coche (acción car_mode).");
                    }
                    if (!link.connected()) {
                        return std::string("El móvil no está conectado. Debe abrir la app Chronos en Android y "
                                           "vincular el reloj llamado Jarvis.");
                    }
                    const auto music = link.GetMusic();
                    const auto nav = link.GetNavigation();
                    std::string out = "Móvil conectado";
                    if (link.phone_battery() >= 0) {
                        out += ", batería " + std::to_string(link.phone_battery()) + "%" +
                               (link.phone_charging() ? " (cargando)" : "");
                    }
                    out += ". Música: ";
                    out += music.title.empty() ? "nada" : (music.playing ? "sonando " : "en pausa ") + music.title +
                                                              (music.artist.empty() ? "" : " de " + music.artist);
                    out += ". Navegación: ";
                    if (nav.active && !nav.title.empty()) {
                        out += "próxima indicación " + nav.title + " " + nav.directions + "; queda " + nav.duration +
                               " y " + nav.distance + ", llegada " + nav.eta + ".";
                    } else {
                        out += "ninguna ruta activa.";
                    }
                    return out;
                });

    mcp.AddTool("self.phone.music",
                "Controla la música del móvil (Spotify, YouTube Music...): action = play, pause, toggle, next, "
                "previous; volume = 0..100 para cambiar el volumen del móvil (-1 no lo toca). Control phone music.",
                PropertyList({Property("action", kPropertyTypeString, std::string("toggle")),
                              Property("volume", kPropertyTypeInteger, -1, -1, 100)}),
                [](const PropertyList& p) -> ToolResult {
                    auto& link = PhoneLink::Get();
                    if (!link.connected()) return std::unexpected(std::string("El móvil no está conectado por Bluetooth"));
                    const std::string action = p["action"].value<std::string>();
                    using C = PhoneLink::MusicCommand;
                    bool ok = true;
                    if (action == "play") ok = link.SendMusic(C::kPlay);
                    else if (action == "pause" || action == "stop") ok = link.SendMusic(C::kPause);
                    else if (action == "next") ok = link.SendMusic(C::kNext);
                    else if (action == "previous" || action == "prev") ok = link.SendMusic(C::kPrevious);
                    else if (action == "toggle") ok = link.SendMusic(C::kToggle);
                    const int volume = p["volume"].value<int>();
                    if (volume >= 0) ok = link.SetVolume(volume) && ok;
                    if (!ok) return std::unexpected(std::string("No se pudo enviar la orden al móvil"));
                    return std::string("Hecho.");
                });

    mcp.AddTool("self.phone.notifications",
                "Lee las últimas notificaciones del móvil (WhatsApp, Telegram, correo...). count = cuántas "
                "(1..10). clear = true para borrarlas después. Read phone notifications.",
                PropertyList({Property("count", kPropertyTypeInteger, 5, 1, 10),
                              Property("clear", kPropertyTypeBoolean, false)}),
                [](const PropertyList& p) -> ToolResult {
                    auto& link = PhoneLink::Get();
                    auto notices = link.GetNotices(p["count"].value<int>());
                    if (p["clear"].value<bool>()) link.ClearNotices();
                    if (notices.empty()) return std::string("No hay notificaciones nuevas.");
                    std::string out;
                    for (const auto& n : notices) {
                        out += "[" + n.time + "] " + n.app + (n.title.empty() ? "" : " de " + n.title) + ": " +
                               n.message.substr(0, 300) + "\n";
                    }
                    return out;
                });

    mcp.AddTool("self.phone.find",
                "Hace sonar el móvil para encontrarlo (on=true) o lo para (on=false). Find my phone.",
                PropertyList({Property("on", kPropertyTypeBoolean, true)}), [](const PropertyList& p) -> ToolResult {
                    if (!PhoneLink::Get().FindPhone(p["on"].value<bool>())) {
                        return std::unexpected(std::string("El móvil no está conectado por Bluetooth"));
                    }
                    return std::string(p["on"].value<bool>() ? "El móvil está sonando." : "Parado.");
                });

    mcp.AddTool("self.phone.car_mode",
                "Activa o quita el modo coche: enciende el Bluetooth para conectar el móvil (Google Maps, "
                "música, notificaciones), pone la pantalla del coche y deja el cuello quieto. Fuera del modo "
                "coche el Bluetooth se apaga. Car mode on/off.",
                PropertyList({Property("on", kPropertyTypeBoolean, true)}), [this](const PropertyList& p) -> ToolResult {
                    const bool on = p["on"].value<bool>();
                    user_off_ = !on;
                    SetCarMode(on, false);
                    return std::string(on ? "Modo coche activado." : "Modo coche desactivado.");
                });
}
