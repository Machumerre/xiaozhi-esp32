// Modo coche: pantalla completa con las indicaciones de Google Maps (flecha, distancia, calle,
// llegada), la música del móvil y las notificaciones, todo llegado por Bluetooth (app Chronos).
// También registra las herramientas "self.phone" para que Jarvis controle la música, lea los
// mensajes, haga sonar el móvil o active el modo coche.
#ifndef CAR_SCREEN_H
#define CAR_SCREEN_H

#include <lvgl.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

class Display;

class CarScreen {
public:
    explicit CarScreen(Display* display);

    void RegisterTools();
    void StartBluetooth();  // prepara los eventos; la radio se enciende con el modo coche

    bool car_mode() const { return car_mode_; }
    // 0 nada, 1 giro cerca (<150 m), 2 giro inminente (<50 m)
    int turn_alert() const { return turn_alert_; }

    // Enganches con el resto del robot
    std::function<void(bool)> on_car_mode;               // cuello quieto, etc.
    std::function<void(uint32_t rgb, int ms)> flash_leds;  // destello en las luces

private:
    Display* display_;
    std::atomic<bool> car_mode_{false};
    std::atomic<int> turn_alert_{0};
    bool auto_mode_ = false;     // lo encendió la navegación, no el usuario
    bool user_off_ = false;      // el usuario lo apagó: no volver a encender solo en este viaje
    std::string last_song_;
    bool bluetooth_starting_ = false;
    bool keep_bluetooth_ = false;

    // Objetos LVGL
    lv_obj_t* root_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    lv_obj_t* state_dot_ = nullptr;
    lv_obj_t* phone_ = nullptr;
    lv_obj_t* card_ = nullptr;
    lv_obj_t* icon_ = nullptr;
    lv_obj_t* distance_ = nullptr;
    lv_obj_t* directions_ = nullptr;
    lv_obj_t* idle_ = nullptr;
    lv_obj_t* idle_clock_ = nullptr;
    lv_obj_t* idle_date_ = nullptr;
    lv_obj_t* idle_hint_ = nullptr;
    lv_obj_t* trip_ = nullptr;
    lv_obj_t* music_ = nullptr;
    lv_obj_t* music_dot_ = nullptr;
    lv_obj_t* music_label_ = nullptr;
    lv_obj_t* toast_ = nullptr;
    lv_obj_t* toast_label_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    uint32_t toast_until_ = 0;

    // Icono de la flecha (48x48 del móvil ampliado a 96x96), doble búfer
    uint32_t* icon_buf_[2] = {};
    lv_image_dsc_t icon_dsc_[2] = {};
    int icon_index_ = 0;

    void Build();
    void SetCarMode(bool on, bool automatic);
    void EnableBluetooth();
    void RefreshAll();
    void RefreshNavigation();
    void RefreshIcon();
    void RefreshMusic();
    void RefreshPhone();
    void ShowToast(const std::string& text);
    void OnPhoneEvent(int event);
    void Tick();
    static void TimerCallback(lv_timer_t* timer);
};

#endif  // CAR_SCREEN_H
