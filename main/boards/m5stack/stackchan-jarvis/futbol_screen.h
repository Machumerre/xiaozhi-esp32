// Fútbol: resultados, directos, próximos partidos y clasificación.
// LaLiga y Premier salen de ESPN (gratis y sin clave). La Primera RFEF (la del Real Zaragoza)
// no está en ningún servicio gratuito completo, así que se pregunta a Gemini con búsqueda en
// Google (y a Groq con búsqueda web si falla). Pantalla estilo Instinct; tocar = página siguiente.
#ifndef FUTBOL_SCREEN_H
#define FUTBOL_SCREEN_H

#include <lvgl.h>

#include <cstdint>
#include <ctime>
#include <expected>
#include <string>
#include <vector>

class Display;
class ExpertAi;

class FutbolScreen {
public:
    FutbolScreen(Display* display, ExpertAi* expert);
    void RegisterTools();
    bool HandleTap();  // si está a la vista: siguiente página (o cerrar)

    struct League {
        const char* id;      // laliga, premier
        const char* espn;    // esp.1, eng.1
        const char* title;   // en pantalla
        const char* spoken;  // en voz
    };

private:
    struct Match {
        std::string home, away;            // nombre corto (pantalla)
        std::string home_full, away_full;  // nombre completo (voz)
        int home_score = -1, away_score = -1;
        char state = 'p';                  // p = por jugar, i = en juego, f = terminado
        std::string clock;                 // "67'", "Descanso"...
        time_t utc = 0;
    };
    struct Row {
        int rank = 0;
        std::string team;
        int played = 0, points = 0, goal_diff = 0;
    };

    enum class View { kMatches, kTable, kText };

    Display* display_;
    ExpertAi* expert_;

    // Lo que se enseña
    View view_ = View::kMatches;
    std::string title_text_, subtitle_text_, body_text_;
    std::vector<Match> matches_;
    std::vector<Row> table_;
    int page_ = 0;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* subtitle_ = nullptr;
    lv_obj_t* match_row_[4] = {};
    lv_obj_t* home_[4] = {};
    lv_obj_t* away_[4] = {};
    lv_obj_t* score_box_[4] = {};
    lv_obj_t* score_[4] = {};
    lv_obj_t* status_[4] = {};
    lv_obj_t* table_box_ = nullptr;
    lv_obj_t* table_line_[10] = {};
    lv_obj_t* body_ = nullptr;
    lv_obj_t* footer_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    uint32_t visible_until_ = 0;

    static const League* FindLeague(const std::string& text);
    static std::expected<std::string, std::string> HttpGet(const std::string& url);
    std::expected<std::vector<Match>, std::string> FetchMatches(const League& league, int from_day, int to_day);
    std::expected<std::vector<Row>, std::string> FetchTable(const League& league);
    std::string AskWeb(const std::string& question);

    void ShowMatches(const std::string& title, const std::string& subtitle, std::vector<Match> matches);
    void ShowTable(const std::string& title, std::vector<Row> rows);
    void ShowText(const std::string& title, const std::string& text);
    void Present();  // con la pantalla bloqueada
    void Render();   // con la pantalla bloqueada
    int Pages() const;
    void Build();
    static void TimerCallback(lv_timer_t* timer);
};

#endif  // FUTBOL_SCREEN_H
