#include "phone_link.h"

#include "board.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED

#include <esp_log.h>
#include <esp_timer.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#include <sys/time.h>

#include <algorithm>
#include <cstring>
#include <ctime>

#define TAG "PhoneLink"

namespace {

// Servicio tipo "UART" de Nordic que usa Chronos: 6e400001-b5a3-f393-e0a9-e50e24dcca9e
const ble_uuid128_t kService =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
const ble_uuid128_t kRx =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
const ble_uuid128_t kTx =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

uint16_t g_tx_handle = 0;

const ble_gatt_chr_def kCharacteristics[] = {
    {
        .uuid = &kRx.u,
        .access_cb = PhoneLink::Access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &kTx.u,
        .access_cb = PhoneLink::Access,
        .flags = BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &g_tx_handle,
    },
    {},
};

const ble_gatt_svc_def kServices[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kService.u,
        .characteristics = kCharacteristics,
    },
    {},
};

// Lee una cadena terminada en 0 a partir de i y deja i después del 0
std::string Cut(const uint8_t* data, int& i, int length) {
    std::string out;
    while (i < length && data[i] != 0) out.push_back(static_cast<char>(data[i++]));
    ++i;
    return out;
}

const char* AppName(int id) {
    switch (id) {
        case 0x03: return "SMS";
        case 0x04: return "Correo";
        case 0x08: return "Skype";
        case 0x0A: return "WhatsApp";
        case 0x0B: return "Gmail";
        case 0x0F: return "X";
        case 0x10: return "Facebook";
        case 0x11: return "Messenger";
        case 0x12: return "Instagram";
        case 0x16: return "Viber";
        case 0x18: return "Telegram";
        case 0x20: return "WhatsApp Business";
        default: return "Mensaje";
    }
}

}  // namespace

PhoneLink& PhoneLink::Get() {
    static PhoneLink instance;
    return instance;
}

bool PhoneLink::Start(const char* name) {
    if (started_) return true;
    if (name != nullptr && name[0] != '\0') name_ = name;

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return false;
    }
    ble_hs_cfg.sync_cb = &PhoneLink::OnSync;
    ble_hs_cfg.reset_cb = &PhoneLink::OnReset;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(kServices);
    if (rc == 0) rc = ble_gatts_add_svcs(kServices);
    if (rc != 0) {
        ESP_LOGE(TAG, "No se pudo crear el servicio GATT (%d)", rc);
        return false;
    }
    ble_svc_gap_device_name_set(name_.c_str());

    esp_timer_create_args_t args = {};
    args.callback = &PhoneLink::InfoTimer;
    args.arg = this;
    args.name = "phone_info";
    esp_timer_handle_t timer = nullptr;
    if (esp_timer_create(&args, &timer) == ESP_OK) info_timer_ = timer;

    nimble_port_freertos_init(&PhoneLink::HostTask);
    started_ = true;
    ESP_LOGI(TAG, "Bluetooth listo: busca \"%s\" en la app Chronos", name_.c_str());
    return true;
}

void PhoneLink::HostTask(void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void PhoneLink::OnReset(int reason) { ESP_LOGW(TAG, "Reinicio de la pila BLE (%d)", reason); }

void PhoneLink::OnSync() {
    auto& self = Get();
    ble_hs_util_ensure_addr(0);
    if (ble_hs_id_infer_auto(0, &self.own_addr_type_) != 0) self.own_addr_type_ = BLE_OWN_ADDR_PUBLIC;
    Advertise();
}

void PhoneLink::SetEnabled(bool on) {
    enabled_ = on;
    if (!started_) return;
    if (on) {
        if (conn_handle_ == 0xFFFF) Advertise();
    } else {
        ble_gap_adv_stop();
        const uint16_t conn = conn_handle_;
        if (conn != 0xFFFF) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void PhoneLink::Advertise() {
    auto& self = Get();
    if (!self.enabled_) return;
    ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &kService;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) ESP_LOGW(TAG, "adv_set_fields %d", rc);

    ble_hs_adv_fields response = {};
    response.name = reinterpret_cast<const uint8_t*>(self.name_.c_str());
    response.name_len = static_cast<uint8_t>(std::min<size_t>(self.name_.size(), 20));
    response.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&response);

    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(self.own_addr_type_, nullptr, BLE_HS_FOREVER, &params, &PhoneLink::GapEvent, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "adv_start %d", rc);
}

int PhoneLink::GapEvent(ble_gap_event* event, void*) {
    auto& self = Get();
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                self.conn_handle_ = event->connect.conn_handle;
                ESP_LOGI(TAG, "Móvil conectado");
                // Conexión "lenta" (cada 100-200 ms): Chronos manda pocos datos y así el wifi tiene
                // la antena casi siempre para él
                ble_gap_upd_params params = {};
                params.itvl_min = 80;
                params.itvl_max = 160;
                params.latency = 4;
                params.supervision_timeout = 600;
                ble_gap_update_params(event->connect.conn_handle, &params);
                self.Emit(Event::kConnection);
            } else {
                Advertise();
            }
            break;
        case BLE_GAP_EVENT_DISCONNECT: {
            self.conn_handle_ = 0xFFFF;
            bool was_navigating = false;
            {
                std::lock_guard<std::mutex> guard(self.mutex_);
                was_navigating = self.nav_.active;
                self.nav_.active = false;
                self.music_.playing = false;
            }
            ESP_LOGI(TAG, "Móvil desconectado");
            self.Emit(Event::kConnection);
            if (was_navigating) self.Emit(Event::kNavigation);
            Advertise();
            break;
        }
        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == g_tx_handle && event->subscribe.cur_notify && self.info_timer_) {
                // Como hace la librería original: a los 3 s se presenta y pide la batería del móvil
                esp_timer_stop(static_cast<esp_timer_handle_t>(self.info_timer_));
                esp_timer_start_once(static_cast<esp_timer_handle_t>(self.info_timer_), 3000 * 1000);
            }
            break;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            Advertise();
            break;
        default:
            break;
    }
    return 0;
}

int PhoneLink::Access(uint16_t, uint16_t attr_handle, ble_gatt_access_ctxt* ctxt, void*) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR || attr_handle == g_tx_handle) {
        return 0;
    }
    uint8_t buffer[520];
    uint16_t length = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buffer, sizeof(buffer), &length) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    Get().OnWrite(buffer, length);
    return 0;
}

void PhoneLink::InfoTimer(void* arg) { static_cast<PhoneLink*>(arg)->SendInfo(); }

void PhoneLink::SendInfo() {
    // Versión de "reloj" compatible (1.9.1) y pantalla genérica
    const uint8_t info[] = {0xab, 0x00, 0x11, 0xff, 0x92, 0xc0, 1, 91, 0x00, 0xfb,
                            0x1e, 0x40, 0xc0, 0x0e, 0x32, 0x28, 0x00, 0xe2, 0x07, 0x80};  // 0x07: pantalla por defecto de la librería
    Notify(info, sizeof(info));
    int level = 100;
    bool charging = false, discharging = false;
    Board::GetInstance().GetBatteryLevel(level, charging, discharging);
    const uint8_t battery[] = {0xAB, 0x00, 0x05, 0xFF, 0x91, 0x80, static_cast<uint8_t>(charging ? 1 : 0),
                               static_cast<uint8_t>(std::clamp(level, 0, 100))};
    Notify(battery, sizeof(battery));
    const uint8_t phone_battery[] = {0xAB, 0x00, 0x04, 0xFE, 0x91, 0x80, 0x01};
    Notify(phone_battery, sizeof(phone_battery));
}

bool PhoneLink::Notify(const uint8_t* data, size_t length) {
    const uint16_t conn = conn_handle_;
    if (!started_ || conn == 0xFFFF) return false;
    os_mbuf* om = ble_hs_mbuf_from_flat(data, length);
    if (om == nullptr) return false;
    return ble_gatts_notify_custom(conn, g_tx_handle, om) == 0;
}

bool PhoneLink::SendMusic(MusicCommand command) {
    uint16_t code = 0x9900;
    switch (command) {
        case MusicCommand::kPlay: code = 0x9D00; break;
        case MusicCommand::kPause: code = 0x9D01; break;
        case MusicCommand::kPrevious: code = 0x9D02; break;
        case MusicCommand::kNext: code = 0x9D03; break;
        case MusicCommand::kToggle: code = 0x9900; break;
    }
    const uint8_t cmd[] = {0xAB, 0x00, 0x04, 0xFF, static_cast<uint8_t>(code >> 8), 0x80, static_cast<uint8_t>(code)};
    return Notify(cmd, sizeof(cmd));
}

bool PhoneLink::SetVolume(int percent) {
    const uint8_t cmd[] = {0xAB, 0x00, 0x05, 0xFF, 0x99, 0x80, 0xA0, static_cast<uint8_t>(std::clamp(percent, 0, 100))};
    return Notify(cmd, sizeof(cmd));
}

bool PhoneLink::FindPhone(bool on) {
    const uint8_t cmd[] = {0xAB, 0x00, 0x04, 0xFF, 0x7D, 0x80, static_cast<uint8_t>(on ? 1 : 0)};
    return Notify(cmd, sizeof(cmd));
}

PhoneLink::Navigation PhoneLink::GetNavigation() {
    std::lock_guard<std::mutex> guard(mutex_);
    return nav_;
}

PhoneLink::Music PhoneLink::GetMusic() {
    std::lock_guard<std::mutex> guard(mutex_);
    return music_;
}

std::vector<PhoneLink::Notice> PhoneLink::GetNotices(size_t max) {
    std::lock_guard<std::mutex> guard(mutex_);
    const size_t from = notices_.size() > max ? notices_.size() - max : 0;
    return std::vector<Notice>(notices_.begin() + from, notices_.end());
}

void PhoneLink::ClearNotices() {
    std::lock_guard<std::mutex> guard(mutex_);
    notices_.clear();
}

// Reensamblado igual que chronos-esp32: el primer trozo lleva cabecera AB/EA y longitud;
// los siguientes empiezan por un número de secuencia y llevan 19 bytes útiles.
void PhoneLink::OnWrite(const uint8_t* data, size_t length) {
    if (length == 0) return;
    if ((data[0] == 0xAB || data[0] == 0xEA) && length >= 4 && (data[3] == 0xFE || data[3] == 0xFF)) {
        rx_expected_ = data[1] * 256 + data[2] + 3;
        if (rx_expected_ > static_cast<int>(sizeof(rx_))) {
            rx_expected_ = 0;
            return;
        }
        memcpy(rx_, data, std::min(length, sizeof(rx_)));
        if (rx_expected_ <= static_cast<int>(length)) OnPacket(rx_, rx_expected_);
        return;
    }
    if (rx_expected_ == 0) return;
    const int at = 20 + data[0] * 19;
    const int n = static_cast<int>(length) - 1;
    if (at < 0 || at + n > static_cast<int>(sizeof(rx_))) return;
    memcpy(rx_ + at, data + 1, n);
    if (rx_expected_ <= at + n) {
        OnPacket(rx_, rx_expected_);
        rx_expected_ = 0;
    }
}

void PhoneLink::OnPacket(const uint8_t* d, size_t size) {
    const int len = static_cast<int>(size);
    if (len < 6 || d[0] != 0xAB) return;
    ++packets_;
    if (d[4] == 0xEF || d[4] == 0xEE) ++nav_packets_;
    ESP_LOGI(TAG, "Paquete 0x%02X/0x%02X (%d bytes)", d[4], d[5], len);
    switch (d[4]) {
        case 0x91:  // batería del móvil
            if (d[3] == 0xFE && len >= 8) {
                phone_charging_ = d[6] == 1;
                phone_battery_ = d[7];
                Emit(Event::kPhoneBattery);
            }
            break;
        case 0x93: {  // hora del móvil: si el robot aún no tiene hora, la coge de aquí
            if (len < 14) break;
            time_t now = time(nullptr);
            struct tm lt;
            localtime_r(&now, &lt);
            if (lt.tm_year < 120) {
                struct tm t = {};
                t.tm_year = d[7] * 256 + d[8] - 1900;
                t.tm_mon = d[9] - 1;
                t.tm_mday = d[10];
                t.tm_hour = d[11];
                t.tm_min = d[12];
                t.tm_sec = d[13];
                t.tm_isdst = -1;
                timeval tv = {mktime(&t), 0};
                settimeofday(&tv, nullptr);
                ESP_LOGI(TAG, "Hora tomada del móvil");
            }
            break;
        }
        case 0x72: {  // notificación
            if (len < 8) break;
            const int icon = d[6], state = d[7];
            if (icon == 0x01 || icon == 0x02 || state != 0x02) break;  // llamadas y otros avisos
            std::string text(reinterpret_cast<const char*>(d + 8), len - 8);
            Notice notice;
            notice.app = AppName(icon);
            const size_t colon = text.find(':');
            const size_t newline = text.find('\n');
            if (colon != std::string::npos && colon < 30 && (newline == std::string::npos || newline > colon)) {
                notice.title = text.substr(0, colon);
                notice.message = text.substr(colon + 1);
            } else {
                notice.message = text;
            }
            while (!notice.message.empty() && (notice.message[0] == ' ' || notice.message[0] == '\n')) {
                notice.message.erase(0, 1);
            }
            time_t now = time(nullptr);
            struct tm lt;
            localtime_r(&now, &lt);
            char hhmm[8];
            snprintf(hhmm, sizeof(hhmm), "%02d:%02d", lt.tm_hour, lt.tm_min);
            notice.time = hhmm;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                notices_.push_back(std::move(notice));
                if (notices_.size() > 12) notices_.erase(notices_.begin());
            }
            Emit(Event::kNotification);
            break;
        }
        case 0x9D: {  // música
            if (d[3] != 0xFE) break;
            bool changed = true;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if (d[5] == 0x80 && len >= 14) {
                    music_.playing = d[6] != 0;
                    int i = 13;
                    music_.app = Cut(d, i, len);
                } else if (d[5] == 0x81) {
                    int i = 7;
                    music_.title = Cut(d, i, len);
                } else if (d[5] == 0x82) {
                    int i = 7;
                    music_.artist = Cut(d, i, len);
                } else {
                    changed = false;
                }
            }
            if (changed) Emit(Event::kMusic);
            break;
        }
        case 0xEE: {  // trozo del icono de la flecha (3 trozos de 96 bytes)
            if (d[3] != 0xFE || len < 11 + 96) break;
            const int pos = d[6];
            if (pos < 0 || pos > 2) break;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                memcpy(nav_.icon + 96 * pos, d + 11, 96);
                nav_.icon_crc = (uint32_t(d[7]) << 24) | (uint32_t(d[8]) << 16) | (uint32_t(d[9]) << 8) | d[10];
            }
            if (pos == 2) Emit(Event::kNavigationIcon);
            break;
        }
        case 0xEF: {  // datos de navegación de Google Maps
            if (d[3] != 0xFE) break;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if (d[5] == 0x00 || d[5] == 0xFF) {
                    nav_.active = false;
                    nav_.has_icon = false;
                    nav_.title.clear();
                    nav_.directions = d[5] == 0xFF ? "Activa la navegación en los ajustes de Chronos" : "";
                } else if (d[5] == 0x80 && len >= 12) {
                    nav_.active = true;
                    nav_.has_icon = d[6] == 1;
                    nav_.is_navigation = d[7] == 1;
                    int i = 12;
                    nav_.title = Cut(d, i, len);
                    nav_.duration = Cut(d, i, len);
                    nav_.distance = Cut(d, i, len);
                    nav_.eta = Cut(d, i, len);
                    nav_.directions = Cut(d, i, len);
                    nav_.speed = Cut(d, i, len);
                }
            }
            Emit(Event::kNavigation);
            break;
        }
        default:
            break;
    }
}

#else  // Firmware sin Bluetooth: el enlace con el móvil no está disponible

PhoneLink& PhoneLink::Get() {
    static PhoneLink instance;
    return instance;
}
bool PhoneLink::Start(const char*) { return false; }
void PhoneLink::SetEnabled(bool on) { enabled_ = on; }
bool PhoneLink::SendMusic(MusicCommand) { return false; }
bool PhoneLink::SetVolume(int) { return false; }
bool PhoneLink::FindPhone(bool) { return false; }
PhoneLink::Navigation PhoneLink::GetNavigation() { return {}; }
PhoneLink::Music PhoneLink::GetMusic() { return {}; }
std::vector<PhoneLink::Notice> PhoneLink::GetNotices(size_t) { return {}; }
void PhoneLink::ClearNotices() {}
int PhoneLink::GapEvent(ble_gap_event*, void*) { return 0; }
int PhoneLink::Access(uint16_t, uint16_t, ble_gatt_access_ctxt*, void*) { return 0; }

#endif  // CONFIG_BT_NIMBLE_ENABLED
