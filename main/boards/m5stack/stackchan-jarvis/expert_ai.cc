// "Pregunta difícil": el robot consulta directamente a Gemini (y a Groq si falla).
// Las claves NO están en el código: GitHub las mete al compilar en secrets.h (desde los
// secretos del repositorio) o se pueden guardar en el robot (NVS, espacio "ai").
#include "expert_ai.h"

#include "board.h"
#include "mcp_server.h"
#include "settings.h"
#include "web_search_format.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <memory>

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef GEMINI_API_KEY
#define GEMINI_API_KEY ""
#endif
#ifndef GROQ_API_KEY
#define GROQ_API_KEY ""
#endif

#define TAG "ExpertAi"

namespace {

// Si un modelo está saturado (HTTP 503) se prueba el siguiente
constexpr const char* kGeminiModels[] = {"gemini-flash-lite-latest", "gemini-2.5-flash-lite", "gemini-flash-latest"};
std::string GeminiUrl(const char* model) {
    return std::string("https://generativelanguage.googleapis.com/v1beta/models/") + model + ":generateContent";
}
constexpr char kGroqUrl[] = "https://api.groq.com/openai/v1/chat/completions";
constexpr char kGroqModel[] = "openai/gpt-oss-120b";
constexpr char kGroqWebModel[] = "groq/compound-mini";  // trae búsqueda web incluida
constexpr int kWebTimeoutMs = 16000;
constexpr size_t kMaxResponse = 64 * 1024;
constexpr size_t kMaxAnswer = 2400;
constexpr size_t kHistoryTurns = 6;              // turnos que recuerda en modo Gemini
constexpr int64_t kHistoryTimeoutUs = 15LL * 60 * 1000000;  // olvida tras 15 min sin hablar

constexpr char kSystemPrompt[] =
    "Eres el cerebro experto de Jarvis, el asistente de un estudiante de tercero de Matemáticas en España. "
    "Piensa con cuidado y responde en español, correcto y riguroso. Tu respuesta se leerá en voz alta: "
    "nada de LaTeX, markdown, tablas ni símbolos raros; di las fórmulas con palabras (por ejemplo, "
    "'la integral de cero a uno de x al cuadrado'). Sé claro y directo, como máximo unas 90 palabras, "
    "salvo que te pidan una demostración completa paso a paso.";

struct JsonDeleter {
    void operator()(cJSON* json) const { cJSON_Delete(json); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

std::string Print(cJSON* json) {
    char* text = cJSON_PrintUnformatted(json);
    std::string out = text != nullptr ? text : "";
    cJSON_free(text);
    return out;
}

std::string Key(const char* nvs_key, const char* built_in) {
    Settings settings("ai", false);
    std::string key = settings.GetString(nvs_key, "");
    return key.empty() ? std::string(built_in) : key;
}

std::string Trim(std::string text) {
    if (text.size() > kMaxAnswer) {
        text = TruncateUtf8(text, kMaxAnswer) + "...";
    }
    return text;
}

}  // namespace

std::expected<ExpertAi::HttpReply, std::string> ExpertAi::Post(const std::string& url, const std::string& header,
                                                              const std::string& header_value, const std::string& body,
                                                              int timeout_ms) {
    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(5) : nullptr;
    if (!http) {
        return std::unexpected(std::string("sin conexión a internet"));
    }
    http->SetTimeout(timeout_ms);
    http->SetHeader("Content-Type", "application/json");
    if (!header.empty()) {
        http->SetHeader(header, header_value);
    }
    http->SetContent(std::string(body));
    if (auto opened = http->Open("POST", url); !opened) {
        return std::unexpected("no se pudo conectar (" + opened.error().ToString() + ")");
    }
    auto status = http->GetStatusCode();
    if (!status) {
        http->Close();
        return std::unexpected("tardó demasiado o la respuesta no es válida (" + status.error().ToString() + ")");
    }
    auto response = ReadBounded(*http, kMaxResponse);
    http->Close();
    HttpReply reply;
    reply.status = *status;
    reply.body = response ? *response : std::string();
    if (reply.status != 200) {
        ESP_LOGW(TAG, "HTTP %d: %.400s", reply.status, reply.body.c_str());
    }
    return reply;
}

// Error legible (se lo dice Jarvis en voz alta, así sabemos qué pasa)
std::string ExpertAi::Explain(const char* who, const HttpReply& reply) {
    std::string why;
    if (reply.status == 401 || reply.status == 403) {
        why = "la clave no es válida o no tiene permiso";
        if (reply.body.find("ACCESS_TOKEN_TYPE_UNSUPPORTED") != std::string::npos) {
            why = "Google no acepta este tipo de clave AQ; crea otra clave en AI Studio";
        }
    } else if (reply.status == 429) {
        why = "se ha gastado el límite gratuito por ahora; prueba en un rato";
    } else if (reply.status == 400) {
        why = "petición rechazada";
        if (reply.body.find("API key not valid") != std::string::npos) why = "la clave no es válida";
        if (reply.body.find("location is not supported") != std::string::npos) why = "no disponible en esta región";
    } else if (reply.status >= 500) {
        why = "su servidor está saturado; prueba otra vez";
    } else {
        why = "error " + std::to_string(reply.status);
    }
    return std::string(who) + ": " + why + " (HTTP " + std::to_string(reply.status) + ")";
}

std::string ExpertAi::GeminiBody(const std::string& question, bool with_thinking) const {
    JsonPtr root(cJSON_CreateObject());
    cJSON* system = cJSON_AddObjectToObject(root.get(), "system_instruction");
    cJSON* system_parts = cJSON_AddArrayToObject(system, "parts");
    cJSON* system_part = cJSON_CreateObject();
    cJSON_AddStringToObject(system_part, "text", kSystemPrompt);
    cJSON_AddItemToArray(system_parts, system_part);

    cJSON* contents = cJSON_AddArrayToObject(root.get(), "contents");
    auto add = [&](const char* role, const std::string& text) {
        cJSON* message = cJSON_CreateObject();
        cJSON_AddStringToObject(message, "role", role);
        cJSON* parts = cJSON_AddArrayToObject(message, "parts");
        cJSON* part = cJSON_CreateObject();
        cJSON_AddStringToObject(part, "text", text.c_str());
        cJSON_AddItemToArray(parts, part);
        cJSON_AddItemToArray(contents, message);
    };
    for (const auto& turn : history_) {
        add("user", turn.first);
        add("model", turn.second);
    }
    add("user", question);

    cJSON* config = cJSON_AddObjectToObject(root.get(), "generationConfig");
    cJSON_AddNumberToObject(config, "maxOutputTokens", 700);
    if (with_thinking) {
        // Sin razonamiento interno: contesta en uno o dos segundos (xiaozhi.me no espera mucho)
        cJSON* thinking = cJSON_AddObjectToObject(config, "thinkingConfig");
        cJSON_AddNumberToObject(thinking, "thinkingBudget", 0);
    }
    return Print(root.get());
}

std::expected<std::string, std::string> ExpertAi::AskGemini(const std::string& key, const std::string& question) {
    std::expected<HttpReply, std::string> response = std::unexpected(std::string("sin modelos"));
    bool key_in_url = false;
    for (const char* model : kGeminiModels) {
        const std::string url = GeminiUrl(model);
        auto send = [&](bool thinking) {
            return key_in_url ? Post(url + "?key=" + key, "", "", GeminiBody(question, thinking))
                              : Post(url, "x-goog-api-key", key, GeminiBody(question, thinking));
        };
        response = send(true);
        if (response && (response->status == 401 || response->status == 403) && !key_in_url) {
            // Algunas claves nuevas (AQ.) solo funcionan en la URL
            key_in_url = true;
            response = send(true);
        }
        if (response && response->status == 400 && response->body.find("hinking") != std::string::npos) {
            response = send(false);
        }
        const bool overloaded = response && (response->status == 503 || response->status == 500 ||
                                             response->status == 404);
        if (!overloaded) break;
        ESP_LOGW(TAG, "%s no disponible (HTTP %d), pruebo otro modelo", model, response->status);
    }
    if (!response) {
        return std::unexpected("Gemini: " + response.error());
    }
    if (response->status != 200) {
        return std::unexpected(Explain("Gemini", *response));
    }
    JsonPtr json(cJSON_Parse(response->body.c_str()));
    const cJSON* candidates = json ? cJSON_GetObjectItem(json.get(), "candidates") : nullptr;
    const cJSON* first = cJSON_GetArrayItem(candidates, 0);
    const cJSON* content = first ? cJSON_GetObjectItem(first, "content") : nullptr;
    const cJSON* answer_parts = content ? cJSON_GetObjectItem(content, "parts") : nullptr;
    std::string answer;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, answer_parts) {
        const cJSON* thought = cJSON_GetObjectItem(item, "thought");
        const cJSON* text = cJSON_GetObjectItem(item, "text");
        if (cJSON_IsTrue(thought) || !cJSON_IsString(text)) continue;
        answer += text->valuestring;
    }
    if (answer.empty()) {
        return std::unexpected(std::string("Gemini: no devolvió respuesta (quizá la bloqueó su filtro)"));
    }
    answer = Trim(answer);
    history_.emplace_back(question, answer);
    while (history_.size() > kHistoryTurns) history_.pop_front();
    return answer;
}

std::expected<std::string, std::string> ExpertAi::AskGroq(const std::string& key, const std::string& question) {
    JsonPtr root(cJSON_CreateObject());
    cJSON_AddStringToObject(root.get(), "model", kGroqModel);
    cJSON_AddNumberToObject(root.get(), "max_completion_tokens", 4000);
    cJSON* messages = cJSON_AddArrayToObject(root.get(), "messages");
    cJSON* system = cJSON_CreateObject();
    cJSON_AddStringToObject(system, "role", "system");
    cJSON_AddStringToObject(system, "content", kSystemPrompt);
    cJSON_AddItemToArray(messages, system);
    cJSON* user = cJSON_CreateObject();
    cJSON_AddStringToObject(user, "role", "user");
    cJSON_AddStringToObject(user, "content", question.c_str());
    cJSON_AddItemToArray(messages, user);

    auto response = Post(kGroqUrl, "Authorization", "Bearer " + key, Print(root.get()));
    if (!response) {
        return std::unexpected("Groq: " + response.error());
    }
    if (response->status != 200) {
        return std::unexpected(Explain("Groq", *response));
    }
    JsonPtr json(cJSON_Parse(response->body.c_str()));
    const cJSON* choices = json ? cJSON_GetObjectItem(json.get(), "choices") : nullptr;
    const cJSON* first = cJSON_GetArrayItem(choices, 0);
    const cJSON* message = first ? cJSON_GetObjectItem(first, "message") : nullptr;
    const cJSON* content = message ? cJSON_GetObjectItem(message, "content") : nullptr;
    if (!cJSON_IsString(content) || content->valuestring[0] == '\0') {
        return std::unexpected(std::string("Groq no devolvió respuesta"));
    }
    return Trim(content->valuestring);
}

namespace {
std::string GeminiText(const std::string& body) {
    JsonPtr json(cJSON_Parse(body.c_str()));
    const cJSON* candidates = json ? cJSON_GetObjectItem(json.get(), "candidates") : nullptr;
    const cJSON* first = cJSON_GetArrayItem(candidates, 0);
    const cJSON* content = first ? cJSON_GetObjectItem(first, "content") : nullptr;
    const cJSON* parts = content ? cJSON_GetObjectItem(content, "parts") : nullptr;
    std::string answer;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, parts) {
        const cJSON* thought = cJSON_GetObjectItem(item, "thought");
        const cJSON* text = cJSON_GetObjectItem(item, "text");
        if (cJSON_IsTrue(thought) || !cJSON_IsString(text)) continue;
        answer += text->valuestring;
    }
    return answer;
}
}  // namespace

std::expected<std::string, std::string> ExpertAi::AskWeb(const std::string& system, const std::string& question) {
    std::string errors;
    const std::string gemini_key = Key("gemini_key", GEMINI_API_KEY);
    if (!gemini_key.empty()) {
        JsonPtr root(cJSON_CreateObject());
        cJSON* sys = cJSON_AddObjectToObject(root.get(), "system_instruction");
        cJSON* sys_parts = cJSON_AddArrayToObject(sys, "parts");
        cJSON* sys_part = cJSON_CreateObject();
        cJSON_AddStringToObject(sys_part, "text", system.c_str());
        cJSON_AddItemToArray(sys_parts, sys_part);
        cJSON* contents = cJSON_AddArrayToObject(root.get(), "contents");
        cJSON* message = cJSON_CreateObject();
        cJSON_AddStringToObject(message, "role", "user");
        cJSON* parts = cJSON_AddArrayToObject(message, "parts");
        cJSON* part = cJSON_CreateObject();
        cJSON_AddStringToObject(part, "text", question.c_str());
        cJSON_AddItemToArray(parts, part);
        cJSON_AddItemToArray(contents, message);
        cJSON* tools = cJSON_AddArrayToObject(root.get(), "tools");
        cJSON* search = cJSON_CreateObject();
        cJSON_AddObjectToObject(search, "google_search");
        cJSON_AddItemToArray(tools, search);
        cJSON* config = cJSON_AddObjectToObject(root.get(), "generationConfig");
        cJSON_AddNumberToObject(config, "maxOutputTokens", 500);
        const std::string body = Print(root.get());

        // La búsqueda gratis funciona con los modelos 2.5; el último cae al alias "latest"
        static constexpr const char* kWebModels[] = {"gemini-2.5-flash-lite", "gemini-2.5-flash",
                                                     "gemini-flash-lite-latest"};
        std::expected<HttpReply, std::string> response = std::unexpected(std::string("sin modelos"));
        for (const char* model : kWebModels) {
            const std::string url = GeminiUrl(model);
            response = Post(url, "x-goog-api-key", gemini_key, body, kWebTimeoutMs);
            if (response && (response->status == 401 || response->status == 403)) {
                response = Post(url + "?key=" + gemini_key, "", "", body, kWebTimeoutMs);
            }
            const bool retry = response && (response->status >= 500 || response->status == 404 ||
                                            response->status == 429);
            if (!retry) break;
            ESP_LOGW(TAG, "Búsqueda con %s no disponible (HTTP %d)", model, response->status);
        }
        if (response && response->status == 200) {
            std::string answer = GeminiText(response->body);
            if (!answer.empty()) return Trim(answer);
            errors = "Gemini no devolvió respuesta";
        } else {
            errors = response ? Explain("Gemini", *response) : "Gemini: " + response.error();
        }
        ESP_LOGW(TAG, "%s", errors.c_str());
    }
    const std::string groq_key = Key("groq_key", GROQ_API_KEY);
    if (!groq_key.empty()) {
        JsonPtr root(cJSON_CreateObject());
        cJSON_AddStringToObject(root.get(), "model", kGroqWebModel);
        cJSON* messages = cJSON_AddArrayToObject(root.get(), "messages");
        cJSON* sys = cJSON_CreateObject();
        cJSON_AddStringToObject(sys, "role", "system");
        cJSON_AddStringToObject(sys, "content", system.c_str());
        cJSON_AddItemToArray(messages, sys);
        cJSON* user = cJSON_CreateObject();
        cJSON_AddStringToObject(user, "role", "user");
        cJSON_AddStringToObject(user, "content", question.c_str());
        cJSON_AddItemToArray(messages, user);
        auto response = Post(kGroqUrl, "Authorization", "Bearer " + groq_key, Print(root.get()), kWebTimeoutMs);
        if (response && response->status == 200) {
            JsonPtr json(cJSON_Parse(response->body.c_str()));
            const cJSON* choices = json ? cJSON_GetObjectItem(json.get(), "choices") : nullptr;
            const cJSON* first = cJSON_GetArrayItem(choices, 0);
            const cJSON* msg = first ? cJSON_GetObjectItem(first, "message") : nullptr;
            const cJSON* content = msg ? cJSON_GetObjectItem(msg, "content") : nullptr;
            if (cJSON_IsString(content) && content->valuestring[0] != '\0') return Trim(content->valuestring);
            errors += std::string(errors.empty() ? "" : "; ") + "Groq no devolvió respuesta";
        } else {
            errors += (errors.empty() ? "" : "; ") +
                      (response ? Explain("Groq", *response) : "Groq: " + response.error());
        }
    }
    if (errors.empty()) errors = "no hay claves de Gemini ni de Groq";
    return std::unexpected(errors);
}

void ExpertAi::RegisterTools() {
    const bool has_gemini = !Key("gemini_key", GEMINI_API_KEY).empty();
    const bool has_groq = !Key("groq_key", GROQ_API_KEY).empty();
    if (!has_gemini && !has_groq) {
        ESP_LOGW(TAG, "Sin claves de Gemini ni Groq: la herramienta de preguntas difíciles queda desactivada");
        return;
    }

    McpServer::GetInstance().AddTool(
        "self.ai.ask_expert",
        "Habla con Gemini, una IA experta de Google que recuerda la conversación reciente. Úsalo para "
        "preguntas difíciles (matemáticas, demostraciones, física, programación, estudio) y SIEMPRE que el "
        "usuario diga 'modo Gemini' o 'pregúntale a Gemini': desde entonces pasa cada frase suya aquí tal cual "
        "hasta que diga 'modo normal'. Pon new_topic=true si cambia de tema. Lee la respuesta con fidelidad. "
        "Si devuelve un error, díselo al usuario tal cual. Ask Gemini.",
        PropertyList({Property("question", kPropertyTypeString),
                      Property("new_topic", kPropertyTypeBoolean, false)}),
        [this](const PropertyList& p) -> ToolResult {
            const std::string question = p["question"].value<std::string>();
            if (question.empty()) {
                return std::unexpected(std::string("Falta la pregunta"));
            }
            const int64_t now = esp_timer_get_time();
            if (p["new_topic"].value<bool>() || now - last_use_us_ > kHistoryTimeoutUs) {
                history_.clear();
            }
            last_use_us_ = now;
            std::string errors;
            const std::string gemini_key = Key("gemini_key", GEMINI_API_KEY);
            if (!gemini_key.empty()) {
                auto answer = AskGemini(gemini_key, question);
                if (answer) return *answer;
                errors = answer.error();
                ESP_LOGW(TAG, "%s", errors.c_str());
            }
            const std::string groq_key = Key("groq_key", GROQ_API_KEY);
            if (!groq_key.empty()) {
                auto answer = AskGroq(groq_key, question);
                if (answer) return *answer;
                errors += (errors.empty() ? "" : "; ") + answer.error();
            }
            return std::unexpected("No he podido consultar al experto (" + errors + ")");
        });
    ESP_LOGI(TAG, "Preguntas difíciles activadas (Gemini: %s, Groq: %s)", has_gemini ? "sí" : "no",
             has_groq ? "sí" : "no");
}
