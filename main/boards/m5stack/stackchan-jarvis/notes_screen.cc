#include "notes_screen.h"

#include "display/display.h"
#include "mcp_server.h"
#include "screen_kit.h"
#include "settings.h"
#include "tool_group.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <sstream>

LV_FONT_DECLARE(font_bar_26);

namespace {

constexpr size_t kMaxNotes = 40;
constexpr size_t kMaxText = 160;      // la memoria del robot guarda unos 3,5 KB de notas
constexpr size_t kMaxStored = 3600;
constexpr uint32_t kShowMs = 25000;
constexpr int kPerPage = 3;

std::string Clean(std::string text) {
    for (auto& c : text) {
        if (c == '\n' || c == '\r' || c == '|') c = ' ';
    }
    while (!text.empty() && text.back() == ' ') text.pop_back();
    while (!text.empty() && text.front() == ' ') text.erase(0, 1);
    if (text.size() > kMaxText) {
        text.resize(kMaxText);
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
        if (!text.empty() && (static_cast<unsigned char>(text.back()) & 0x80)) text.pop_back();  // no cortar una tilde
    }
    return text;
}

std::string Lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

}  // namespace

NotesScreen::NotesScreen(Display* display) : display_(display) { Load(); }

// --- Memoria -------------------------------------------------------------------------------

void NotesScreen::Load() {
    Settings settings("notes", false);
    std::istringstream lines(settings.GetString("list", ""));
    std::string line;
    while (std::getline(lines, line)) {
        const size_t a = line.find('|');
        const size_t b = a == std::string::npos ? std::string::npos : line.find('|', a + 1);
        if (b == std::string::npos) continue;
        notes_.push_back({line.substr(0, a), line.substr(a + 1, b - a - 1), line.substr(b + 1)});
    }
}

void NotesScreen::Save() {
    // Si no cabe, se van borrando las más antiguas
    std::string out;
    while (true) {
        out.clear();
        for (const auto& n : notes_) out += n.category + "|" + n.date + "|" + n.text + "\n";
        if (out.size() <= kMaxStored || notes_.empty()) break;
        notes_.erase(notes_.begin());
    }
    Settings settings("notes", true);
    settings.SetString("list", out);
}

std::string NotesScreen::NormalizeCategory(const std::string& text) {
    const std::string t = Lower(text);
    if (t.find("apunte") != std::string::npos || t.find("clase") != std::string::npos ||
        t.find("estudi") != std::string::npos) return "apuntes";
    if (t.find("record") != std::string::npos || t.find("tarea") != std::string::npos) return "recordatorio";
    if (t.find("fut") != std::string::npos || t.find("fút") != std::string::npos || t.find("partido") != std::string::npos ||
        t.find("liga") != std::string::npos) return "futbol";
    if (t.empty() || t == "todas" || t == "todo") return "";
    return "otro";
}

const char* NotesScreen::CategoryLabel(const std::string& category) {
    if (category == "apuntes") return "APUNTES";
    if (category == "recordatorio") return "RECORDAR";
    if (category == "futbol") return "F\u00DATBOL";
    return "NOTA";
}

std::vector<NotesScreen::Note> NotesScreen::Filter(const std::string& category) {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<Note> out;
    for (auto it = notes_.rbegin(); it != notes_.rend(); ++it) {  // la más nueva primero
        if (category.empty() || it->category == category) out.push_back(*it);
    }
    return out;
}

// --- Pantalla ------------------------------------------------------------------------------

void NotesScreen::Build() {
    if (root_ != nullptr) return;
    root_ = kit::Overlay();
    lv_obj_set_style_pad_all(root_, 0, 0);
    title_ = kit::Text(root_, 12, 6, 220, &font_mono_20, 0xF2F2EE, LV_TEXT_ALIGN_LEFT);
    count_ = kit::Text(root_, 220, 8, 88, &font_mono_14, kit::kHudDim, LV_TEXT_ALIGN_RIGHT);
    kit::HLine(root_, 0, 32, 320, 0x3A3A38);
    for (int i = 0; i < kPerPage; ++i) {
        const int y = 38 + i * 66;
        rows_[i] = kit::Box(root_, 6, y, 308, 62, 0, 0x000000);
        lv_obj_set_style_border_side(rows_[i], LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(rows_[i], 1, 0);
        lv_obj_set_style_border_color(rows_[i], lv_color_hex(0x2A2A28), 0);
        row_tag_[i] = kit::Text(rows_[i], 6, 4, 296, &font_mono_14, kit::kHudDim, LV_TEXT_ALIGN_LEFT);
        row_text_[i] = lv_label_create(rows_[i]);
        lv_obj_set_pos(row_text_[i], 6, 20);
        lv_obj_set_size(row_text_[i], 296, 40);
        lv_obj_set_style_text_font(row_text_[i], &font_mono_18, 0);
        lv_obj_set_style_text_color(row_text_[i], lv_color_hex(0xF2F2EE), 0);
        lv_label_set_long_mode(row_text_[i], LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(row_text_[i], "");
    }
    empty_ = kit::Text(root_, 0, 108, 320, &font_mono_20, kit::kHudDim);
    lv_label_set_text(empty_, "No hay notas");
    timer_ = lv_timer_create(&NotesScreen::TimerCallback, 500, this);
}

void NotesScreen::TimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<NotesScreen*>(lv_timer_get_user_data(timer));
    if (self->root_ != nullptr && !lv_obj_has_flag(self->root_, LV_OBJ_FLAG_HIDDEN) &&
        static_cast<int32_t>(lv_tick_get() - self->visible_until_) >= 0) {
        lv_obj_add_flag(self->root_, LV_OBJ_FLAG_HIDDEN);
    }
}

// Llamar con la pantalla bloqueada
void NotesScreen::RenderPage() {
    const int total = static_cast<int>(shown_.size());
    const int pages = std::max(1, (total + kPerPage - 1) / kPerPage);
    page_ = std::min(page_, pages - 1);
    lv_label_set_text(title_, shown_title_.c_str());
    char text[64];
    if (pages > 1) {
        snprintf(text, sizeof(text), "%d \u00B7 P\u00C1G %d/%d", total, page_ + 1, pages);
    } else {
        snprintf(text, sizeof(text), "%d", total);
    }
    lv_label_set_text(count_, total > 0 ? text : "");
    for (int i = 0; i < kPerPage; ++i) {
        const int index = page_ * kPerPage + i;
        if (index >= total) {
            lv_obj_add_flag(rows_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const Note& n = shown_[index];
        snprintf(text, sizeof(text), "%s \u00B7 %s", CategoryLabel(n.category), n.date.c_str());
        lv_label_set_text(row_tag_[i], text);
        const std::string body = kit::ScreenText(n.text, kMaxText);
        lv_label_set_text(row_text_[i], body.c_str());
        lv_obj_remove_flag(rows_[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (total == 0) {
        lv_obj_remove_flag(empty_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(empty_, LV_OBJ_FLAG_HIDDEN);
    }
}

void NotesScreen::Show(const std::vector<Note>& notes, const std::string& title) {
    DisplayLockGuard lock(display_);
    Build();
    shown_ = notes;
    shown_title_ = title;
    page_ = 0;
    RenderPage();
    visible_until_ = lv_tick_get() + kShowMs;
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
}

bool NotesScreen::HandleTap() {
    DisplayLockGuard lock(display_);
    if (root_ == nullptr || lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN)) return false;
    const int pages = std::max<int>(1, (static_cast<int>(shown_.size()) + kPerPage - 1) / kPerPage);
    if (pages <= 1) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);  // una sola página: tocar la cierra
        return true;
    }
    page_ = (page_ + 1) % pages;
    RenderPage();
    visible_until_ = lv_tick_get() + kShowMs;
    return true;
}

// --- Herramientas --------------------------------------------------------------------------

void NotesScreen::RegisterTools() {
    ToolGroup mcp("self.notes",
                  "Notas del usuario guardadas en el robot: apuntes de clase, recordatorios, cosas del fútbol u "
                  "otras. Para avisos con hora usa la agenda o las alarmas.");

    mcp.AddTool("self.notes.add",
                "Guarda una nota. 'text' es la nota tal cual (resúmela si es muy larga, máx. 160 caracteres); "
                "'category' = apuntes, recordatorio, futbol u otro. Después la enseña en pantalla. Add a note.",
                PropertyList({Property("text", kPropertyTypeString),
                              Property("category", kPropertyTypeString, std::string("otro"))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string text = Clean(p["text"].value<std::string>());
                    if (text.empty()) return std::unexpected(std::string("La nota está vacía"));
                    std::string category = NormalizeCategory(p["category"].value<std::string>());
                    if (category.empty()) category = "otro";
                    time_t now = time(nullptr);
                    struct tm lt = {};
                    localtime_r(&now, &lt);
                    char date[24];
                    snprintf(date, sizeof(date), "%02d/%02d", lt.tm_mday, lt.tm_mon + 1);
                    {
                        std::lock_guard<std::mutex> guard(mutex_);
                        notes_.push_back({category, lt.tm_year >= 124 ? date : "", text});
                        if (notes_.size() > kMaxNotes) notes_.erase(notes_.begin());
                        Save();
                    }
                    Show(Filter(category), std::string("NOTAS \u00B7 ") + CategoryLabel(category));
                    return std::string("Nota guardada en ") + category + ".";
                });

    mcp.AddTool("self.notes.list",
                "Lee y enseña las notas. 'category' = apuntes, recordatorio, futbol, otro o vacío para todas. "
                "Devuelve el texto para leerlo en voz alta. List notes.",
                PropertyList({Property("category", kPropertyTypeString, std::string(""))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string category = NormalizeCategory(p["category"].value<std::string>());
                    auto notes = Filter(category);
                    Show(notes, category.empty() ? std::string("NOTAS") : std::string("NOTAS \u00B7 ") + CategoryLabel(category));
                    if (notes.empty()) return std::string("No hay notas.");
                    std::string out;
                    int i = 1;
                    for (const auto& n : notes) {
                        out += std::to_string(i++) + ". [" + n.category + (n.date.empty() ? "" : ", " + n.date) + "] " +
                               n.text + "\n";
                        if (out.size() > 1800) break;
                    }
                    return out;
                });

    mcp.AddTool("self.notes.delete",
                "Borra notas. 'number' = número de la nota según self.notes.list con la misma categoría (1 = la "
                "más nueva); number = 0 borra todas las de 'category' (o todas si category está vacío; pide "
                "confirmación al usuario antes). Delete notes.",
                PropertyList({Property("number", kPropertyTypeInteger, 1, 0, 100),
                              Property("category", kPropertyTypeString, std::string(""))}),
                [this](const PropertyList& p) -> ToolResult {
                    const std::string category = NormalizeCategory(p["category"].value<std::string>());
                    const int number = p["number"].value<int>();
                    std::lock_guard<std::mutex> guard(mutex_);
                    int seen = 0, removed = 0;
                    for (int i = static_cast<int>(notes_.size()) - 1; i >= 0; --i) {
                        if (!category.empty() && notes_[i].category != category) continue;
                        ++seen;
                        if (number == 0 || seen == number) {
                            notes_.erase(notes_.begin() + i);
                            ++removed;
                            if (number != 0) break;
                        }
                    }
                    if (removed == 0) return std::unexpected(std::string("No existe esa nota"));
                    Save();
                    return std::string("Borradas ") + std::to_string(removed) + " notas.";
                });
}
