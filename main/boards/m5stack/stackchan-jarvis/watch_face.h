// Esfera de reloj estilo "Instinct": blanco y negro, hora en números de segmentos, círculo con el
// tiempo y una fila con la próxima alarma, el próximo evento y los días para el examen.
// Aparece sola tras un rato sin hablar (o deslizando el dedo) y se quita al hablarle.
// Pensada para gastar casi nada: solo cambia el texto cuando cambia el minuto.
#ifndef WATCH_FACE_H
#define WATCH_FACE_H

#include <lvgl.h>

#include <cstdint>
#include <functional>
#include <string>

class Display;

class WatchFace {
public:
    struct Cell {
        std::string label;  // "ALARMA"
        std::string value;  // "07:30"
    };

    explicit WatchFace(Display* display);

    // Datos que pone la placa (se llaman una vez por minuto, en el hilo de LVGL)
    std::function<Cell()> alarm_cell;
    std::function<Cell()> event_cell;
    std::function<Cell()> exam_cell;
    std::function<bool(int& temperature, std::string& place)> weather;

    void Start();                   // crea los objetos y el temporizador
    void Toggle();                  // deslizar el dedo: mostrar u ocultar
    void Hide();
    bool visible() const { return visible_; }
    void NoteActivity();            // toque o voz: retrasa la aparición automática

private:
    Display* display_;
    lv_obj_t* root_ = nullptr;
    lv_obj_t* time_ = nullptr;
    lv_obj_t* date_ = nullptr;
    lv_obj_t* ring_ = nullptr;
    lv_obj_t* temp_ = nullptr;
    lv_obj_t* place_ = nullptr;
    lv_obj_t* battery_ = nullptr;
    lv_obj_t* labels_[3] = {};
    lv_obj_t* values_[3] = {};
    lv_timer_t* timer_ = nullptr;
    bool visible_ = false;
    bool manual_ = false;           // el usuario la quitó deslizando: no volver a ponerla sola enseguida
    uint32_t last_activity_ms_ = 0;
    int last_minute_ = -1;

    void Build();
    void Show(bool on);
    void Refresh(bool force);
    void Tick();
    static void TimerCallback(lv_timer_t* timer);
};

#endif  // WATCH_FACE_H
