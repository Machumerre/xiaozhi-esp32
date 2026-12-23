#include "futbol_screen.h"

#include "board.h"
#include "display/display.h"
#include "expert_ai.h"
#include "mcp_server.h"
#include "screen_kit.h"
#include "tool_group.h"
#include "web_search_format.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

LV_FONT_DECLARE(font_bar_26);

#define TAG "Futbol"

namespace {

constexpr uint32_t kShowMs = 30000;
constexpr size_t kMaxResponse = 640 * 1024;  // ESPN manda mucho; va a la PSRAM
constexpr int kMatchesPerPage = 4;
constexpr int kRowsPerPage = 10;
constexpr uint32_t kWhite = 0xF2F2EE;
constexpr const char* kFavorite = "Real Zaragoza";

constexpr const char* kRfefPrompt =
    "Eres un experto en fútbol español que responde a un asistente de voz. Busca en Google datos "
    "actualizados y responde en español, en un máximo de 70 palabras, sin markdown, listas ni enlaces: "
    "el texto se leerá en voz alta. Da resultados con el marcador y la fecha (y goleadores si salen), "
    "horarios en hora de España y posiciones con puntos. Si no encuentras el dato, dilo claramente. ";

// --- cJSON en la PSRAM ---------------------------------------------------------------------
// Las respuestas de ESPN ocupan cientos de KB y cJSON pide miles de trocitos pequeños, que
// por defecto irían a la RAM interna (la que necesita el oído del robot). Mientras se
// analizan, se le dice a cJSON que use la PSRAM. free() libera de las dos memorias, así que
// cambiarlo un momento es seguro aunque otra tarea use cJSON a la vez.
std::mutex g_json_mutex;

void* PsramMalloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p != nullptr ? p : malloc(size);
}

struct JsonDeleter {
    void operator()(cJSON* json) const { cJSON_Delete(json); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

JsonPtr ParseBig(const std::string& text) {
    std::lock_guard<std::mutex> guard(g_json_mutex);
    cJSON_Hooks hooks = {PsramMalloc, free};
    cJSON_InitHooks(&hooks);
    cJSON* json = cJSON_ParseWithLength(text.data(), text.size());
    cJSON_InitHooks(nullptr);
    return JsonPtr(json);
}

const cJSON* Get(const cJSON* obj, const char* key) { return obj ? cJSON_GetObjectItem(obj, key) : nullptr; }

std::string Str(const cJSON* obj, const char* key) {
    const cJSON* item = Get(obj, key);
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : "";
}

int Int(const cJSON* item, int fallback = -1) {
    if (cJSON_IsNumber(item)) return item->valueint;
    if (cJSON_IsString(item) && item->valuestring && item->valuestring[0]) return atoi(item->valuestring);
    return fallback;
}

// --- Hora ----------------------------------------------------------------------------------
// El reloj del robot guarda la hora de España como si fuera UTC (así lo pone el servidor de
// xiaozhi), y ESPN da las horas en UTC: se convierte con las reglas del horario de verano.

int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

time_t LastSundayUtc1am(int year, int month) {
    const int days_in[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int last = days_in[month - 1];
    const int64_t day = DaysFromCivil(year, month, last);
    const int weekday = static_cast<int>(((day % 7) + 7 + 4) % 7);  // 0 = domingo
    return static_cast<time_t>((day - weekday) * 86400 + 3600);
}

int MadridOffset(time_t utc) {
    struct tm t = {};
    gmtime_r(&utc, &t);
    const int year = t.tm_year + 1900;
    const bool summer = utc >= LastSundayUtc1am(year, 3) && utc < LastSundayUtc1am(year, 10);
    return summer ? 7200 : 3600;
}

time_t NowUtc() {
    const time_t local_as_utc = time(nullptr);
    return local_as_utc - MadridOffset(local_as_utc - 3600);
}

struct tm LocalTm(time_t utc) {
    const time_t local = utc + MadridOffset(utc);
    struct tm t = {};
    gmtime_r(&local, &t);
    return t;
}

bool ClockValid() { return time(nullptr) > 1700000000; }

time_t ParseIsoUtc(const std::string& iso) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (sscanf(iso.c_str(), "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) < 5) return 0;
    return static_cast<time_t>(DaysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60);
}

std::string EspnDate(time_t utc) {
    struct tm t = {};
    gmtime_r(&utc, &t);
    char out[40];
    snprintf(out, sizeof(out), "%04d%02d%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return out;
}

const char* kWeekShort[] = {"DOM", "LUN", "MAR", "MIÉ", "JUE", "VIE", "SÁB"};
const char* kWeekSpoken[] = {"domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"};

std::string Today() {
    struct tm t = LocalTm(NowUtc());
    char out[48];
    snprintf(out, sizeof(out), "%s %d/%d/%d", kWeekSpoken[t.tm_wday], t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
    return out;
}

// --- Texto ---------------------------------------------------------------------------------

std::string Fold(const std::string& text) {
    // minúsculas y sin tildes, para comparar nombres de equipos
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == 0xC3 && i + 1 < text.size()) {
            unsigned char n = static_cast<unsigned char>(text[++i]) | 0x20;
            if (n >= 0xA0 && n <= 0xA5) out += 'a';
            else if (n >= 0xA8 && n <= 0xAB) out += 'e';
            else if (n >= 0xAC && n <= 0xAF) out += 'i';
            else if (n >= 0xB2 && n <= 0xB6) out += 'o';
            else if (n >= 0xB9 && n <= 0xBC) out += 'u';
            else if (n == 0xB1) out += 'n';
            continue;
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

bool Mentions(const std::string& team, const std::string& wanted) {
    if (wanted.empty()) return true;
    const std::string a = Fold(team), b = Fold(wanted);
    if (a.find(b) != std::string::npos || b.find(a) != std::string::npos) return true;
    // "el madrid" → cualquier palabra larga del nombre buscado
    size_t start = 0;
    while (start < b.size()) {
        size_t end = b.find(' ', start);
        if (end == std::string::npos) end = b.size();
        const std::string word = b.substr(start, end - start);
        if (word.size() >= 4 && word != "real" && word != "club" && a.find(word) != std::string::npos) return true;
        start = end + 1;
    }
    return false;
}

std::string Upper(const std::string& text) {
    std::string out = text;
    for (size_t i = 0; i < out.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(out[i]);
        if (c == 0xC3 && i + 1 < out.size()) {
            unsigned char n = static_cast<unsigned char>(out[i + 1]);
            if (n >= 0xA0 && n <= 0xBE && n != 0xB7) out[i + 1] = static_cast<char>(n - 0x20);
            ++i;
        } else {
            out[i] = static_cast<char>(std::toupper(c));
        }
    }
    return out;
}

constexpr FutbolScreen::League kLeagues[] = {
    {"laliga", "esp.1", "LALIGA", "LaLiga"},
    {"premier", "eng.1", "PREMIER", "la Premier League"},
};

bool IsRfef(const std::string& text) {
    const std::string t = Fold(text);
    return t.find("rfef") != std::string::npos || t.find("federacion") != std::string::npos ||
           t.find("primera_r") != std::string::npos || t.find("zaragoza") != std::string::npos ||
           t.find("tercera") != std::string::npos || t.find("bronce") != std::string::npos;
}

}  // namespace

FutbolScreen::FutbolScreen(Display* display, ExpertAi* expert) : display_(display), expert_(expert) {}

const FutbolScreen::League* FutbolScreen::FindLeague(const std::string& text) {
    const std::string t = Fold(text);
    if (t.find("premier") != std::string::npos || t.find("ingla") != std::string::npos ||
        t.find("eng") != std::string::npos) {
        return &kLeagues[1];
    }
    if (t.empty() || t.find("liga") != std::string::npos || t.find("primera") != std::string::npos ||
        t.find("espa") != std::string::npos || t.find("esp") != std::string::npos) {
        return &kLeagues[0];
    }
    return nullptr;
}

// --- Datos ---------------------------------------------------------------------------------

std::expected<std::string, std::string> FutbolScreen::HttpGet(const std::string& url) {
    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(4) : nullptr;
    if (!http) return std::unexpected(std::string("sin conexión a internet"));
    http->SetTimeout(10000);
    http->SetHeader("User-Agent", "Mozilla/5.0 (Jarvis StackChan)");
    if (auto opened = http->Open("GET", url); !opened) {
        return std::unexpected("no se pudo conectar con ESPN (" + opened.error().ToString() + ")");
    }
    auto status = http->GetStatusCode();
    if (!status) {
        http->Close();
        return std::unexpected("ESPN no respondió bien (" + status.error().ToString() + ")");
    }
    if (*status != 200) {
        http->Close();
        return std::unexpected("ESPN respondió " + std::to_string(*status));
    }
    auto body = ReadBounded(*http, kMaxResponse);
    http->Close();
    return body;
}

std::expected<std::vector<FutbolScreen::Match>, std::string> FutbolScreen::FetchMatches(const League& league,
                                                                                       int from_day, int to_day) {
    const time_t now = NowUtc();
    std::string url = std::string("https://site.api.espn.com/apis/site/v2/sports/soccer/") + league.espn +
                      "/scoreboard?limit=100&dates=" + EspnDate(now + from_day * 86400) + "-" +
                      EspnDate(now + to_day * 86400);
    auto body = HttpGet(url);
    if (!body) return std::unexpected(body.error());
    ESP_LOGI(TAG, "%s: %u bytes", league.espn, static_cast<unsigned>(body->size()));
    JsonPtr json = ParseBig(*body);
    body->clear();
    body->shrink_to_fit();
    if (!json) return std::unexpected(std::string("respuesta de ESPN no válida"));

    std::vector<Match> out;
    const cJSON* event = nullptr;
    cJSON_ArrayForEach(event, Get(json.get(), "events")) {
        Match m;
        m.utc = ParseIsoUtc(Str(event, "date"));
        const cJSON* status = Get(event, "status");
        const cJSON* type = Get(status, "type");
        const std::string state = Str(type, "state");
        m.state = state == "in" ? 'i' : state == "post" ? 'f' : 'p';
        const std::string detail = Str(type, "shortDetail");
        if (m.state == 'i') {
            const std::string clock = Str(status, "displayClock");
            m.clock = (detail == "HT" || Fold(detail).find("half") != std::string::npos) ? "DESC" : clock;
        }
        if (Fold(detail).find("postp") != std::string::npos) m.clock = "APLAZ";
        const cJSON* competition = cJSON_GetArrayItem(Get(event, "competitions"), 0);
        const cJSON* competitor = nullptr;
        cJSON_ArrayForEach(competitor, Get(competition, "competitors")) {
            const cJSON* team = Get(competitor, "team");
            std::string name = Str(team, "shortDisplayName");
            if (name.empty()) name = Str(team, "displayName");
            const std::string full = Str(team, "displayName");
            const int score = m.state == 'p' ? -1 : Int(Get(competitor, "score"));
            if (Str(competitor, "homeAway") == "away") {
                m.away = name, m.away_full = full, m.away_score = score;
            } else {
                m.home = name, m.home_full = full, m.home_score = score;
            }
        }
        if (!m.home.empty() && !m.away.empty()) out.push_back(std::move(m));
    }
    std::sort(out.begin(), out.end(), [](const Match& a, const Match& b) { return a.utc < b.utc; });
    return out;
}

std::expected<std::vector<FutbolScreen::Row>, std::string> FutbolScreen::FetchTable(const League& league) {
    auto body = HttpGet(std::string("https://site.api.espn.com/apis/v2/sports/soccer/") + league.espn + "/standings");
    if (!body) return std::unexpected(body.error());
    JsonPtr json = ParseBig(*body);
    body->clear();
    body->shrink_to_fit();
    if (!json) return std::unexpected(std::string("respuesta de ESPN no válida"));
    const cJSON* standings = Get(json.get(), "standings");
    if (standings == nullptr) standings = Get(cJSON_GetArrayItem(Get(json.get(), "children"), 0), "standings");
    std::vector<Row> rows;
    const cJSON* entry = nullptr;
    cJSON_ArrayForEach(entry, Get(standings, "entries")) {
        Row row;
        const cJSON* team = Get(entry, "team");
        row.team = Str(team, "shortDisplayName");
        if (row.team.empty()) row.team = Str(team, "displayName");
        const cJSON* stat = nullptr;
        cJSON_ArrayForEach(stat, Get(entry, "stats")) {
            const std::string name = Str(stat, "name");
            const int value = Int(Get(stat, "value"), 0);
            if (name == "rank") row.rank = value;
            else if (name == "points") row.points = value;
            else if (name == "gamesPlayed") row.played = value;
            else if (name == "pointDifferential") row.goal_diff = value;
        }
        rows.push_back(std::move(row));
    }
    if (rows.empty()) return std::unexpected(std::string("ESPN no tiene la clasificación ahora"));
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.rank != b.rank) return a.rank > 0 && (b.rank == 0 || a.rank < b.rank);
        return a.points > b.points;
    });
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].rank == 0) rows[i].rank = static_cast<int>(i + 1);
    }
    return rows;
}

std::string FutbolScreen::AskWeb(const std::string& question) {
    if (expert_ == nullptr) return "";
    auto answer = expert_->AskWeb(std::string(kRfefPrompt) + "Hoy es " + Today() + ".", question);
    if (!answer) {
        ESP_LOGW(TAG, "Búsqueda: %s", answer.error().c_str());
        return "";
    }
    return *answer;
}

// --- Pantalla ------------------------------------------------------------------------------

void FutbolScreen::Build() {
    if (root_ != nullptr) return;
    root_ = kit::Overlay();
    lv_obj_set_style_pad_all(root_, 0, 0);
    title_ = kit::Text(root_, 12, 6, 180, &font_mono_20, kWhite, LV_TEXT_ALIGN_LEFT);
    subtitle_ = kit::Text(root_, 150, 8, 158, &font_mono_14, kit::kHudDim, LV_TEXT_ALIGN_RIGHT);
    kit::HLine(root_, 0, 32, 320, kit::kHudLine);

    // Partidos: local | marcador | visitante
    for (int i = 0; i < kMatchesPerPage; ++i) {
        const int y = 38 + i * 48;
        match_row_[i] = kit::Group(root_, 0, y, 320, 46);
        lv_obj_t* line = kit::HLine(match_row_[i], 8, 45, 304, 0x2A2A28);
        (void)line;
        home_[i] = kit::Text(match_row_[i], 6, 13, 112, &font_mono_18, kWhite, LV_TEXT_ALIGN_RIGHT);
        away_[i] = kit::Text(match_row_[i], 202, 13, 112, &font_mono_18, kWhite, LV_TEXT_ALIGN_LEFT);
        score_box_[i] = kit::Box(match_row_[i], 124, 4, 72, 32, 3, 0x000000);
        lv_obj_set_style_border_width(score_box_[i], 1, 0);
        lv_obj_set_style_border_color(score_box_[i], lv_color_hex(0x5A5A58), 0);
        score_[i] = kit::Text(score_box_[i], 0, 1, 72, &font_bar_26, kWhite, LV_TEXT_ALIGN_CENTER);
        status_[i] = kit::Text(match_row_[i], 124, 36, 72, &font_mono_14, kit::kHudDim, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_style_text_line_space(status_[i], 0, 0);
    }

    // Clasificación
    table_box_ = kit::Group(root_, 0, 36, 320, 196);
    for (int i = 0; i < kRowsPerPage; ++i) {
        table_line_[i] = kit::Text(table_box_, 10, i * 19, 300, &font_mono_18, kWhite, LV_TEXT_ALIGN_LEFT,
                                   LV_LABEL_LONG_MODE_CLIP);
    }

    // Texto (Primera RFEF)
    body_ = lv_label_create(root_);
    lv_obj_set_pos(body_, 12, 42);
    lv_obj_set_size(body_, 296, 170);
    lv_obj_set_style_text_font(body_, &font_mono_18, 0);
    lv_obj_set_style_text_color(body_, lv_color_hex(kWhite), 0);
    lv_obj_set_style_text_line_space(body_, 2, 0);
    lv_label_set_long_mode(body_, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(body_, "");

    footer_ = kit::Text(root_, 0, 222, 320, &font_mono_14, kit::kHudDim, LV_TEXT_ALIGN_CENTER);
    timer_ = lv_timer_create(&FutbolScreen::TimerCallback, 500, this);
}

void FutbolScreen::TimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<FutbolScreen*>(lv_timer_get_user_data(timer));
    if (self->root_ != nullptr && !lv_obj_has_flag(self->root_, LV_OBJ_FLAG_HIDDEN) &&
        static_cast<int32_t>(lv_tick_get() - self->visible_until_) >= 0) {
        lv_obj_add_flag(self->root_, LV_OBJ_FLAG_HIDDEN);
    }
}

int FutbolScreen::Pages() const {
    if (view_ == View::kMatches) {
        return std::max(1, (static_cast<int>(matches_.size()) + kMatchesPerPage - 1) / kMatchesPerPage);
    }
    if (view_ == View::kTable) {
        return std::max(1, (static_cast<int>(table_.size()) + kRowsPerPage - 1) / kRowsPerPage);
    }
    return 1;
}

void FutbolScreen::Render() {
    const int pages = Pages();
    page_ = std::min(page_, pages - 1);
    lv_label_set_text(title_, title_text_.c_str());
    lv_label_set_text(subtitle_, subtitle_text_.c_str());

    const bool matches = view_ == View::kMatches;
    const bool table = view_ == View::kTable;
    for (int i = 0; i < kMatchesPerPage; ++i) {
        const int index = page_ * kMatchesPerPage + i;
        if (!matches || index >= static_cast<int>(matches_.size())) {
            lv_obj_add_flag(match_row_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const Match& m = matches_[index];
        const std::string home = kit::ScreenText(m.home, 14);
        const std::string away = kit::ScreenText(m.away, 14);
        lv_label_set_text(home_[i], home.c_str());
        lv_label_set_text(away_[i], away.c_str());
        char score[32], status[48];
        const struct tm t = LocalTm(m.utc);
        if (m.state == 'p') {
            snprintf(score, sizeof(score), "%02d:%02d", t.tm_hour, t.tm_min);
            snprintf(status, sizeof(status), "%s %d/%d", kWeekShort[t.tm_wday], t.tm_mday, t.tm_mon + 1);
        } else {
            snprintf(score, sizeof(score), "%d-%d", std::max(0, m.home_score), std::max(0, m.away_score));
            if (m.state == 'i') {
                snprintf(status, sizeof(status), "%s", m.clock.empty() ? "EN JUEGO" : m.clock.c_str());
            } else {
                snprintf(status, sizeof(status), "FINAL %d/%d", t.tm_mday, t.tm_mon + 1);
            }
        }
        if (!m.clock.empty() && m.clock == "APLAZ") {
            snprintf(score, sizeof(score), "--");
            snprintf(status, sizeof(status), "APLAZADO");
        }
        lv_label_set_text(score_[i], score);
        lv_label_set_text(status_[i], status);
        // En directo: marcador invertido (blanco sobre negro → negro sobre blanco)
        const bool live = m.state == 'i';
        lv_obj_set_style_bg_color(score_box_[i], lv_color_hex(live ? kWhite : 0x000000), 0);
        kit::SetColor(score_[i], live ? 0x000000 : kWhite);
        kit::SetColor(status_[i], live ? kWhite : kit::kHudDim);
        // El que ganó, en blanco; el que perdió, más apagado
        const bool done = m.state == 'f';
        kit::SetColor(home_[i], done && m.home_score < m.away_score ? kit::kHudDim : kWhite);
        kit::SetColor(away_[i], done && m.away_score < m.home_score ? kit::kHudDim : kWhite);
        lv_obj_remove_flag(match_row_[i], LV_OBJ_FLAG_HIDDEN);
    }

    if (table) {
        lv_obj_remove_flag(table_box_, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < kRowsPerPage; ++i) {
            const int index = page_ * kRowsPerPage + i;
            if (index >= static_cast<int>(table_.size())) {
                lv_label_set_text(table_line_[i], "");
                continue;
            }
            const Row& r = table_[index];
            std::string team = kit::ScreenText(r.team, 13);
            // Relleno a mano (fuente de ancho fijo) contando caracteres, no bytes
            size_t chars = 0;
            for (unsigned char c : team) chars += (c & 0xC0) != 0x80;
            while (chars < 13) team += ' ', ++chars;
            char line[96];
            snprintf(line, sizeof(line), "%2d %s %2d %+3d %3d", r.rank, team.c_str(), r.played, r.goal_diff,
                     r.points);
            lv_label_set_text(table_line_[i], line);
            kit::SetColor(table_line_[i], (index < 4 || index >= static_cast<int>(table_.size()) - 3)
                                              ? kWhite : 0xB8B8B4);
        }
    } else {
        lv_obj_add_flag(table_box_, LV_OBJ_FLAG_HIDDEN);
    }

    if (view_ == View::kText) {
        const std::string body = kit::ScreenText(body_text_, 420);
        lv_label_set_text(body_, body.c_str());
        lv_obj_remove_flag(body_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(body_, LV_OBJ_FLAG_HIDDEN);
    }

    char footer[96] = "";
    if (table) {
        // la clasificación ocupa toda la pantalla: la página va arriba
        char sub[48];
        snprintf(sub, sizeof(sub), "PJ DIF PTS \u00B7 %d/%d", page_ + 1, pages);
        lv_label_set_text(subtitle_, sub);
    } else if (pages > 1) {
        snprintf(footer, sizeof(footer), "P\u00C1G %d/%d \u00B7 TOCA PARA SEGUIR", page_ + 1, pages);
    }
    lv_label_set_text(footer_, footer);
}

void FutbolScreen::Present() {
    Build();
    page_ = 0;
    Render();
    visible_until_ = lv_tick_get() + kShowMs;
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
}

void FutbolScreen::ShowMatches(const std::string& title, const std::string& subtitle, std::vector<Match> matches) {
    DisplayLockGuard lock(display_);
    view_ = View::kMatches;
    title_text_ = title;
    subtitle_text_ = subtitle;
    matches_ = std::move(matches);
    Present();
}

void FutbolScreen::ShowTable(const std::string& title, std::vector<Row> rows) {
    DisplayLockGuard lock(display_);
    view_ = View::kTable;
    title_text_ = title;
    subtitle_text_ = "";
    table_ = std::move(rows);
    Present();
}

void FutbolScreen::ShowText(const std::string& title, const std::string& text) {
    DisplayLockGuard lock(display_);
    view_ = View::kText;
    title_text_ = title;
    subtitle_text_ = "V\u00CDA GOOGLE";
    body_text_ = text;
    Present();
}

bool FutbolScreen::HandleTap() {
    DisplayLockGuard lock(display_);
    if (root_ == nullptr || lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN)) return false;
    const int pages = Pages();
    if (pages <= 1 || page_ + 1 >= pages) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);  // última página: tocar la cierra
        return true;
    }
    ++page_;
    Render();
    visible_until_ = lv_tick_get() + kShowMs;
    return true;
}

// --- Herramientas --------------------------------------------------------------------------

namespace {

std::string SpokenMatch(const std::string& home, const std::string& away,
                        int hs, int as, char state, const std::string& clock, time_t utc) {
    char text[200];
    const struct tm t = LocalTm(utc);
    if (state == 'p') {
        snprintf(text, sizeof(text), "%s contra %s, el %s %d a las %d:%02d", home.c_str(), away.c_str(),
                 kWeekSpoken[t.tm_wday], t.tm_mday, t.tm_hour, t.tm_min);
    } else if (state == 'i') {
        snprintf(text, sizeof(text), "EN JUEGO (%s): %s %d, %s %d", clock.c_str(), home.c_str(), hs, away.c_str(), as);
    } else {
        snprintf(text, sizeof(text), "%s %d, %s %d (%s %d)", home.c_str(), hs, away.c_str(), as,
                 kWeekSpoken[t.tm_wday], t.tm_mday);
    }
    return text;
}

}  // namespace

void FutbolScreen::RegisterTools() {
    ToolGroup mcp("self.futbol",
                  "Fútbol en tiempo real: resultados, partidos en directo, próximos partidos y clasificación de "
                  "LaLiga, la Premier League y la Primera RFEF. El usuario es del Real Zaragoza, que juega en "
                  "Primera RFEF (grupo 2): si pregunta por 'el Zaragoza' o 'mi equipo' usa liga=primera_rfef. "
                  "Usa SIEMPRE esta herramienta para datos de fútbol (no te los inventes). Enseña el resultado "
                  "en pantalla; resume en voz lo importante.");

    mcp.AddTool("self.futbol.resultados",
                "Resultados de la última jornada (y partidos en juego ahora). liga = laliga, premier o "
                "primera_rfef; equipo = opcional, para un solo equipo (p. ej. 'Real Madrid'). Results.",
                PropertyList({Property("liga", kPropertyTypeString, std::string("laliga")),
                              Property("equipo", kPropertyTypeString, std::string(""))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string liga = p["liga"].value<std::string>();
                    std::string equipo = p["equipo"].value<std::string>();
                    if (IsRfef(liga) || IsRfef(equipo)) {
                        if (equipo.empty() || Fold(equipo).find("mi equipo") != std::string::npos) equipo = kFavorite;
                        std::string answer = AskWeb("Resultado del último partido del " + equipo +
                                                    " en Primera Federación (Primera RFEF) temporada 2026-27, y "
                                                    "si está jugando ahora mismo, el marcador en directo.");
                        if (answer.empty()) return std::unexpected(std::string("No he podido buscar el resultado ahora; prueba en un rato"));
                        ShowText(Upper(kit::ScreenText(equipo, 18)), answer);
                        return answer;
                    }
                    const League* league = FindLeague(liga);
                    if (league == nullptr) return std::unexpected("No tengo la liga '" + liga + "'. Tengo laliga, premier y primera_rfef");
                    if (!ClockValid()) return std::unexpected(std::string("El robot aún no sabe la fecha"));
                    auto all = FetchMatches(*league, -12, 0);
                    if (!all) return std::unexpected("No he podido ver los resultados: " + all.error());
                    // Última jornada: lo jugado en los 4 días anteriores al último partido terminado
                    std::vector<Match> shown;
                    time_t last = 0;
                    for (const auto& m : *all) {
                        if (m.state != 'p' && (equipo.empty() || Mentions(m.home_full + " " + m.home, equipo) ||
                                               Mentions(m.away_full + " " + m.away, equipo))) {
                            last = std::max(last, m.utc);
                        }
                    }
                    for (const auto& m : *all) {
                        if (m.state == 'p') continue;
                        const bool team_ok = equipo.empty() || Mentions(m.home_full + " " + m.home, equipo) ||
                                             Mentions(m.away_full + " " + m.away, equipo);
                        if (!team_ok) continue;
                        if (m.state == 'i' || m.utc + 4 * 86400 >= last) shown.push_back(m);
                    }
                    if (shown.empty()) {
                        return std::string("No hay resultados recientes de ") + league->spoken +
                               (equipo.empty() ? "" : " para " + equipo) + " en los últimos 12 días.";
                    }
                    if (!equipo.empty() && shown.size() > 1) shown.erase(shown.begin(), shown.end() - 1);
                    std::string out = std::string("Resultados de ") + league->spoken + ":\n";
                    for (const auto& m : shown) {
                        out += SpokenMatch(m.home_full, m.away_full, m.home_score, m.away_score, m.state,
                                           m.clock, m.utc) + "\n";
                    }
                    bool live = std::any_of(shown.begin(), shown.end(), [](const Match& m) { return m.state == 'i'; });
                    ShowMatches(league->title, live ? "EN DIRECTO" : "RESULTADOS", std::move(shown));
                    return out;
                });

    mcp.AddTool("self.futbol.proximos",
                "Próximos partidos (con día y hora de España). liga = laliga, premier o primera_rfef; "
                "equipo = opcional. Next matches.",
                PropertyList({Property("liga", kPropertyTypeString, std::string("laliga")),
                              Property("equipo", kPropertyTypeString, std::string(""))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string liga = p["liga"].value<std::string>();
                    std::string equipo = p["equipo"].value<std::string>();
                    if (IsRfef(liga) || IsRfef(equipo)) {
                        if (equipo.empty() || Fold(equipo).find("mi equipo") != std::string::npos) equipo = kFavorite;
                        std::string answer = AskWeb("Próximo partido del " + equipo + " en Primera Federación "
                                                    "(Primera RFEF): rival, día, hora de España y dónde se puede ver.");
                        if (answer.empty()) return std::unexpected(std::string("No he podido buscarlo ahora; prueba en un rato"));
                        ShowText(Upper(kit::ScreenText(equipo, 18)), answer);
                        return answer;
                    }
                    const League* league = FindLeague(liga);
                    if (league == nullptr) return std::unexpected("No tengo la liga '" + liga + "'");
                    if (!ClockValid()) return std::unexpected(std::string("El robot aún no sabe la fecha"));
                    auto all = FetchMatches(*league, 0, equipo.empty() ? 16 : 30);
                    if (!all) return std::unexpected("No he podido ver el calendario: " + all.error());
                    std::vector<Match> shown;
                    time_t first = 0;
                    for (const auto& m : *all) {
                        if (m.state == 'f') continue;
                        const bool team_ok = equipo.empty() || Mentions(m.home_full + " " + m.home, equipo) ||
                                             Mentions(m.away_full + " " + m.away, equipo);
                        if (!team_ok) continue;
                        if (first == 0) first = m.utc;
                        if (m.utc <= first + 4 * 86400) shown.push_back(m);
                    }
                    if (shown.empty()) {
                        return std::string("No hay partidos de ") + league->spoken +
                               (equipo.empty() ? "" : " para " + equipo) + " en las próximas semanas (puede ser un parón).";
                    }
                    if (!equipo.empty()) shown.resize(1);
                    std::string out = std::string("Próximos partidos de ") + league->spoken + ":\n";
                    for (const auto& m : shown) {
                        out += SpokenMatch(m.home_full, m.away_full, m.home_score, m.away_score, m.state,
                                           m.clock, m.utc) + "\n";
                    }
                    ShowMatches(league->title, "PR\u00D3XIMOS", std::move(shown));
                    return out;
                });

    mcp.AddTool("self.futbol.clasificacion",
                "Clasificación de la liga. liga = laliga, premier o primera_rfef (grupo del Zaragoza). Table.",
                PropertyList({Property("liga", kPropertyTypeString, std::string("laliga"))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string liga = p["liga"].value<std::string>();
                    if (IsRfef(liga)) {
                        std::string answer = AskWeb("Clasificación actual del grupo 2 de Primera Federación "
                                                    "(Primera RFEF) 2026-27: los cinco primeros con sus puntos y "
                                                    "la posición y puntos del Real Zaragoza.");
                        if (answer.empty()) return std::unexpected(std::string("No he podido buscar la clasificación ahora"));
                        ShowText("1\u00AA RFEF \u00B7 G2", answer);
                        return answer;
                    }
                    const League* league = FindLeague(liga);
                    if (league == nullptr) return std::unexpected("No tengo la liga '" + liga + "'");
                    auto rows = FetchTable(*league);
                    if (!rows) return std::unexpected("No he podido ver la clasificación: " + rows.error());
                    std::string out = std::string("Clasificación de ") + league->spoken + " (puesto, equipo, puntos, partidos):\n";
                    for (size_t i = 0; i < rows->size(); ++i) {
                        const Row& r = (*rows)[i];
                        out += std::to_string(r.rank) + ". " + r.team + " " + std::to_string(r.points) + " pts (" +
                               std::to_string(r.played) + " PJ)\n";
                    }
                    ShowTable(league->title, std::move(*rows));
                    return out;
                });
}
