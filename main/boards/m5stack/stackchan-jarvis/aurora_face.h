// Cara "Aurora": fondo de luces de colores que se mueven y ojos de cristal con brillo.
// Se dibuja por software en un búfer RGB565 de pantalla completa (sin dependencias de LVGL ni del
// ESP-IDF, para poder probarla en el ordenador).
#ifndef AURORA_FACE_H
#define AURORA_FACE_H

#include <cstdint>

class AuroraFace {
public:
    static constexpr int kW = 320;
    static constexpr int kH = 240;

    enum class Shape { kNormal, kHappy, kSad, kAngry, kSurprised, kSleepy, kThinking, kWink, kLove };

    // Colores de una emoción: cuatro luces de fondo y el degradado de los ojos
    struct Palette {
        uint32_t blob[4];
        uint32_t eye_top;
        uint32_t eye_bottom;
        float brightness;  // 1 normal, menos para tristeza o noche
    };

    AuroraFace();

    // Estado que pone la pantalla en cada fotograma
    void SetPalette(const Palette& palette, bool instant = false);
    Shape shape = Shape::kNormal;
    float gaze_x = 0;        // píxeles
    float gaze_y = 0;
    float openness = 1;      // 1 abiertos, 0 cerrados (parpadeo)
    float eye_offset_y = 0;  // para bajar los ojos cuando se ve el reloj
    float eye_scale = 1;
    bool eyes_visible = true;
    float mouth[7] = {0, 0, 0, 0, 0, 0, 0};  // altura de cada barra (0 = sin boca)

    // Avanza las luces del fondo (t en segundos). Barato: rejilla de 81x61.
    void Update(float t);
    // Dibuja toda la pantalla
    void RenderFull(uint16_t* buffer);
    // Dibuja solo la zona de ojos y boca. Devuelve el rectángulo tocado (incluye el anterior).
    void RenderFeatures(uint16_t* buffer, int& x0, int& y0, int& x1, int& y1);

private:
    static constexpr int kCell = 4;
    static constexpr int kGW = kW / kCell + 1;
    static constexpr int kGH = kH / kCell + 1;

    struct Rgb { float r, g, b; };
    Rgb blob_[4], blob_target_[4], top_, top_target_, bottom_, bottom_target_;
    float bright_ = 1, bright_target_ = 1;
    uint16_t field_[3][kGH][kGW];  // fondo a baja resolución, 0..4080 (8 bits con 4 de fracción)
    float acc_[3][kGH][kGW];       // suma de luces antes de saturar
    int last_x0_ = 0, last_y0_ = 0, last_x1_ = -1, last_y1_ = -1;

    void FeaturesRect(int& x0, int& y0, int& x1, int& y1) const;
    void RenderRect(uint16_t* buffer, int x0, int y0, int x1, int y1);
    // Cobertura (0..1) y color de los ojos/boca en un píxel; false si no hay nada
    bool Shade(float x, float y, float& cov, Rgb& color, float& highlight) const;
    float EyeDistance(int i, float x, float y, float& t, bool& glossy) const;
};

#endif  // AURORA_FACE_H
