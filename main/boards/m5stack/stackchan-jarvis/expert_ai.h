// "Pregunta difícil": el robot consulta directamente a Gemini (y a Groq si falla).
#ifndef EXPERT_AI_H
#define EXPERT_AI_H

#include <cstdint>
#include <deque>
#include <expected>
#include <string>
#include <utility>

class ExpertAi {
public:
    void RegisterTools();
    // Pregunta con búsqueda en internet (Gemini + Google; si falla, Groq con búsqueda web).
    // Sin historial. Para datos de hoy: resultados, clasificaciones...
    std::expected<std::string, std::string> AskWeb(const std::string& system, const std::string& question);

private:
    struct HttpReply {
        int status = 0;
        std::string body;
    };
    // Conversación reciente con Gemini (pregunta, respuesta) para el "modo Gemini"
    std::deque<std::pair<std::string, std::string>> history_;
    int64_t last_use_us_ = 0;

    std::string GeminiBody(const std::string& question, bool with_thinking) const;
    std::expected<std::string, std::string> AskGemini(const std::string& key, const std::string& question);
    std::expected<std::string, std::string> AskGroq(const std::string& key, const std::string& question);
    static std::expected<HttpReply, std::string> Post(const std::string& url, const std::string& header,
                                                      const std::string& header_value, const std::string& body,
                                                      int timeout_ms = 12000);
    static std::string Explain(const char* who, const HttpReply& reply);
};

#endif  // EXPERT_AI_H
