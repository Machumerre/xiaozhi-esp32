// Enlace con el móvil Android por Bluetooth (BLE) usando la app gratuita "Chronos".
// El robot se presenta como un reloj inteligente y el móvil le manda:
//   - las indicaciones de Google Maps (texto + icono de la flecha),
//   - la canción que suena (Spotify, YouTube Music...) y le deja controlarla,
//   - las notificaciones (WhatsApp, Telegram...), la hora y la batería del móvil.
// Protocolo basado en la librería chronos-esp32 de Felix Biego (licencia MIT),
// reescrito para NimBLE de ESP-IDF.
#ifndef PHONE_LINK_H
#define PHONE_LINK_H

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct ble_gap_event;
struct ble_gatt_access_ctxt;

class PhoneLink {
public:
    struct Navigation {
        bool active = false;      // hay navegación (o al menos datos de Maps)
        bool is_navigation = false;
        bool has_icon = false;
        std::string title;        // distancia al próximo giro ("300 m")
        std::string duration;     // tiempo restante
        std::string distance;     // distancia restante
        std::string eta;          // hora de llegada
        std::string directions;   // instrucción / calle
        std::string speed;
        uint8_t icon[288] = {};   // 48x48, 1 bit por píxel
        uint32_t icon_crc = 0xFFFFFFFF;
    };
    struct Music {
        bool playing = false;
        std::string title;
        std::string artist;
        std::string app;
    };
    struct Notice {
        std::string app;
        std::string title;
        std::string message;
        std::string time;  // "18:42"
    };
    enum class Event { kConnection, kNavigation, kNavigationIcon, kMusic, kNotification, kPhoneBattery };
    enum class MusicCommand { kPlay, kPause, kToggle, kPrevious, kNext };

    static PhoneLink& Get();

    bool Start(const char* name);
    // Encender/apagar la radio Bluetooth (comparte antena con el wifi: apagado, el wifi va mejor)
    void SetEnabled(bool on);
    bool enabled() const { return enabled_; }
    bool started() const { return started_; }
    bool connected() const { return conn_handle_ != 0xFFFF; }

    // Copias seguras del estado (se llaman desde cualquier tarea)
    Navigation GetNavigation();
    Music GetMusic();
    std::vector<Notice> GetNotices(size_t max);
    void ClearNotices();
    int phone_battery() const { return phone_battery_; }
    int packets() const { return packets_; }        // paquetes recibidos (diagnóstico)
    int nav_packets() const { return nav_packets_; }
    bool phone_charging() const { return phone_charging_; }

    // Órdenes al móvil
    bool SendMusic(MusicCommand command);
    bool SetVolume(int percent);
    bool FindPhone(bool on);

    // Se llama desde la tarea de Bluetooth: no tocar la pantalla dentro, usar Application::Schedule
    std::function<void(Event)> on_event;

    // Callbacks de NimBLE (públicos para poder ponerlos en la tabla GATT)
    static int GapEvent(struct ble_gap_event* event, void* arg);
    static int Access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt* ctxt, void* arg);

private:
    PhoneLink() = default;
    bool Notify(const uint8_t* data, size_t length);
    void OnWrite(const uint8_t* data, size_t length);
    void OnPacket(const uint8_t* data, size_t length);
    void SendInfo();
    void Emit(Event event) {
        if (on_event) on_event(event);
    }

    static void OnSync();
    static void OnReset(int reason);
    static void HostTask(void* param);
    static void Advertise();
    static void InfoTimer(void* arg);

    bool started_ = false;
    volatile bool enabled_ = true;
    volatile uint16_t conn_handle_ = 0xFFFF;
    std::string name_ = "Jarvis";
    uint8_t own_addr_type_ = 0;
    void* info_timer_ = nullptr;

    std::mutex mutex_;
    Navigation nav_;
    Music music_;
    std::vector<Notice> notices_;  // la más reciente al final
    int phone_battery_ = -1;
    int packets_ = 0;
    int nav_packets_ = 0;
    bool phone_charging_ = false;

    // Reensamblado de paquetes troceados (protocolo Chronos)
    uint8_t rx_[640] = {};
    int rx_expected_ = 0;
};

#endif  // PHONE_LINK_H
