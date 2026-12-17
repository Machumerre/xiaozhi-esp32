// Notas del usuario: apuntes, recordatorios, fútbol u otras. Se dictan por voz, se guardan en la
// memoria del robot (sobreviven al apagado) y se enseñan en una lista estilo Instinct. Tocar la
// pantalla con la lista abierta pasa a la página siguiente.
#ifndef NOTES_SCREEN_H
#define NOTES_SCREEN_H

#include <lvgl.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class Display;

class NotesScreen {
public:
    explicit NotesScreen(Display* display);
    void RegisterTools();
    bool HandleTap();  // si la lista está a la vista: siguiente página

private:
    struct Note {
        std::string category;  // apuntes, recordatorio, futbol, otro
        std::string date;      // "17/12"
        std::string text;
    };

    Display* display_;
    std::mutex mutex_;
    std::vector<Note> notes_;  // la más nueva al final

    // Lo que se está enseñando
    std::vector<Note> shown_;
    std::string shown_title_;
    int page_ = 0;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* count_ = nullptr;
    lv_obj_t* rows_[3] = {};
    lv_obj_t* row_tag_[3] = {};
    lv_obj_t* row_text_[3] = {};
    lv_obj_t* empty_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    uint32_t visible_until_ = 0;

    void Load();
    void Save();
    static std::string NormalizeCategory(const std::string& text);
    static const char* CategoryLabel(const std::string& category);
    std::vector<Note> Filter(const std::string& category);
    void Show(const std::vector<Note>& notes, const std::string& title);
    void RenderPage();
    void Build();
    static void TimerCallback(lv_timer_t* timer);
};

#endif  // NOTES_SCREEN_H
