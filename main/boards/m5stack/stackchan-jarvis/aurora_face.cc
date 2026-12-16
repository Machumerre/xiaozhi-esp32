#include "aurora_face.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kBase[3] = {7, 8, 24};  // azul noche de fondo
constexpr float kEyeGap = 52;
constexpr float kEyeY = 108;
constexpr float kMouthY = 166;

// Órbitas lentas de las cuatro luces (en fracciones de pantalla y rad/s)
struct Orbit { float ax, ay, wx, wy, px, py, sigma; };
constexpr Orbit kOrbits[4] = {
    {0.36f, 0.34f, 0.071f, 0.093f, 0.0f, 1.3f, 78},
    {0.38f, 0.36f, 0.083f, 0.061f, 2.1f, 0.2f, 72},
    {0.34f, 0.40f, 0.057f, 0.077f, 4.0f, 2.6f, 84},
    {0.40f, 0.30f, 0.066f, 0.089f, 5.2f, 4.4f, 66},
};

constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline float Len(float x, float y) { return std::sqrt(x * x + y * y); }

float RoundBox(float px, float py, float hw, float hh, float r) {
    const float qx = std::fabs(px) - hw + r;
    const float qy = std::fabs(py) - hh + r;
    return Len(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}

// Arco simétrico respecto al eje vertical, abierto hacia abajo (coordenadas con y hacia arriba)
float Arc(float px, float py, float aperture, float ra, float rb) {
    px = std::fabs(px);
    const float sx = std::sin(aperture), sy = std::cos(aperture);
    if (sy * px > sx * py) {
        return Len(px - sx * ra, py - sy * ra) - rb;
    }
    return std::fabs(Len(px, py) - ra) - rb;
}

// Corazón de Inigo Quilez: punta en el origen, lóbulos hacia y=1 (y hacia arriba)
float Heart(float px, float py) {
    px = std::fabs(px);
    if (py + px > 1.0f) {
        return Len(px - 0.25f, py - 0.75f) - 0.35355339f;
    }
    const float a = (px) * (px) + (py - 1.0f) * (py - 1.0f);
    const float m = 0.5f * std::max(px + py, 0.0f);
    const float b = (px - m) * (px - m) + (py - m) * (py - m);
    return std::sqrt(std::min(a, b)) * (px - py > 0 ? 1.0f : -1.0f);
}

}  // namespace

AuroraFace::AuroraFace() {
    Palette p = {{0x7C3AED, 0x06B6D4, 0xEC4899, 0x2563EB}, 0x67E8F9, 0x818CF8, 1.0f};
    SetPalette(p, true);
    memset(field_, 0, sizeof(field_));
}

void AuroraFace::SetPalette(const Palette& p, bool instant) {
    auto rgb = [](uint32_t c) {
        return Rgb{static_cast<float>((c >> 16) & 0xFF), static_cast<float>((c >> 8) & 0xFF),
                   static_cast<float>(c & 0xFF)};
    };
    for (int i = 0; i < 4; ++i) blob_target_[i] = rgb(p.blob[i]);
    top_target_ = rgb(p.eye_top);
    bottom_target_ = rgb(p.eye_bottom);
    bright_target_ = p.brightness;
    if (instant) {
        for (int i = 0; i < 4; ++i) blob_[i] = blob_target_[i];
        top_ = top_target_;
        bottom_ = bottom_target_;
        bright_ = bright_target_;
    }
}

void AuroraFace::Update(float t) {
    // Transición suave de colores (Update se llama unas 4 veces por segundo)
    auto ease = [](Rgb& a, const Rgb& b, float k) {
        a.r += (b.r - a.r) * k;
        a.g += (b.g - a.g) * k;
        a.b += (b.b - a.b) * k;
    };
    for (int i = 0; i < 4; ++i) ease(blob_[i], blob_target_[i], 0.45f);
    ease(top_, top_target_, 0.5f);
    ease(bottom_, bottom_target_, 0.5f);
    bright_ += (bright_target_ - bright_) * 0.3f;

    auto& acc = acc_;
    for (int y = 0; y < kGH; ++y) {
        for (int x = 0; x < kGW; ++x) {
            acc[0][y][x] = kBase[0];
            acc[1][y][x] = kBase[1];
            acc[2][y][x] = kBase[2];
        }
    }
    float gx[kGW], gy[kGH];
    auto add_blob = [&](float cx, float cy, float sigma, const Rgb& c, float k) {
        const float inv = -1.0f / (2 * sigma * sigma);
        for (int x = 0; x < kGW; ++x) {
            const float d = x * kCell - cx;
            gx[x] = std::exp(d * d * inv);
        }
        for (int y = 0; y < kGH; ++y) {
            const float d = y * kCell - cy;
            gy[y] = std::exp(d * d * inv) * k;
        }
        for (int y = 0; y < kGH; ++y) {
            if (gy[y] < 0.004f) continue;
            const float r = c.r * gy[y], g = c.g * gy[y], b = c.b * gy[y];
            for (int x = 0; x < kGW; ++x) {
                const float w = gx[x];
                acc[0][y][x] += r * w;
                acc[1][y][x] += g * w;
                acc[2][y][x] += b * w;
            }
        }
    };
    for (int i = 0; i < 4; ++i) {
        const Orbit& o = kOrbits[i];
        const float cx = kW * (0.5f + o.ax * std::sin(t * o.wx + o.px));
        const float cy = kH * (0.5f + o.ay * std::sin(t * o.wy + o.py));
        add_blob(cx, cy, o.sigma, blob_[i], 0.82f * bright_);
    }
    // Halo de luz detrás de los ojos
    if (eyes_visible) {
        for (int i = 0; i < 2; ++i) {
            const float cx = kW / 2 + (i ? kEyeGap : -kEyeGap) * eye_scale + gaze_x;
            const float cy = kEyeY + eye_offset_y + gaze_y;
            add_blob(cx, cy, 26 * eye_scale, top_, 0.38f * std::max(0.35f, bright_));
        }
    }
    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < kGH; ++y) {
            for (int x = 0; x < kGW; ++x) {
                float v = acc[c][y][x];
                if (v > 170) v = 170 + (v - 170) * 0.3f;  // satura suave, sin quemar
                field_[c][y][x] = static_cast<uint16_t>(std::min(v, 255.0f) * 16);
            }
        }
    }
}

float AuroraFace::EyeDistance(int i, float x, float y, float& t, bool& glossy) const {
    const float s = eye_scale;
    const float cx = kW / 2 + (i ? kEyeGap : -kEyeGap) * s + gaze_x;
    const float cy = kEyeY + eye_offset_y + gaze_y;
    const float px = x - cx, py = y - cy;
    glossy = false;

    const bool arc_happy = shape == Shape::kHappy || (shape == Shape::kWink && i == 1);
    if (arc_happy) {
        const float ra = 23 * s, rb = 6.5f * s;
        t = Clamp01((py + 18 * s) / (30 * s));
        return Arc(px, -(py - 10 * s), 1.15f, ra, rb);
    }
    if (shape == Shape::kSleepy) {
        t = 0.3f;
        return Arc(px, py + 8 * s, 1.05f, 22 * s, 3.5f * s);  // arco hacia abajo: ojos cerrados
    }
    if (shape == Shape::kLove) {
        const float size = 50 * s;
        t = Clamp01((py + size * 0.45f) / size);
        glossy = true;
        return Heart(px / size, -(py - size * 0.5f) / size) * size;
    }

    float w = 46 * s, h = 80 * s;
    if (shape == Shape::kSurprised) { w = 58 * s; h = 66 * s; }
    if (shape == Shape::kSad) h = 70 * s;
    if (shape == Shape::kThinking && i == 0) h = 60 * s;
    h = std::max(5.0f, h * openness);
    t = Clamp01((py + h / 2) / h);
    glossy = openness > 0.55f;
    float d = RoundBox(px, py, w / 2, h / 2, std::min(w, h) / 2);
    if ((shape == Shape::kSad || shape == Shape::kAngry) && openness > 0.4f) {
        // Párpado inclinado: triste cae por fuera, enfadado cae por dentro
        const float side = (i ? 1.0f : -1.0f) * (shape == Shape::kSad ? 1.0f : -1.0f);
        const float slope = (shape == Shape::kSad ? 0.32f : 0.45f) * h / w * side;
        const float edge = -h / 2 + h * (shape == Shape::kSad ? 0.30f : 0.32f);
        const float line = (edge + slope * px - py) / std::sqrt(1 + slope * slope);
        d = std::max(d, line);
    }
    return d;
}

bool AuroraFace::Shade(float x, float y, float& cov, Rgb& color, float& highlight) const {
    float best = 1e9f, t = 0;
    bool glossy = false;
    int which = -1;
    if (eyes_visible) {
        for (int i = 0; i < 2; ++i) {
            float ti;
            bool gi;
            const float d = EyeDistance(i, x, y, ti, gi);
            if (d < best) { best = d; t = ti; glossy = gi; which = i; }
        }
    }
    for (int k = 0; k < 7; ++k) {
        if (mouth[k] <= 0) continue;
        const float mx = kW / 2 + (k - 3) * 11 * eye_scale + gaze_x * 0.5f;
        const float my = kMouthY + eye_offset_y * 0.6f + gaze_y * 0.5f;
        const float hh = std::max(3.0f, mouth[k] / 2);
        const float d = RoundBox(x - mx, y - my, 3, hh, 3);
        if (d < best) { best = d; t = Clamp01((y - my + hh) / (2 * hh)); glossy = false; which = 2; }
    }
    cov = Clamp01(0.5f - best);
    if (cov <= 0) return false;

    // Degradado vertical: casi blanco arriba, color principal y el secundario abajo
    const Rgb light = {top_.r + (255 - top_.r) * 0.7f, top_.g + (255 - top_.g) * 0.7f, top_.b + (255 - top_.b) * 0.7f};
    if (t < 0.42f) {
        const float k = t / 0.42f;
        color = {light.r + (top_.r - light.r) * k, light.g + (top_.g - light.g) * k, light.b + (top_.b - light.b) * k};
    } else {
        const float k = (t - 0.42f) / 0.58f;
        color = {top_.r + (bottom_.r - top_.r) * k, top_.g + (bottom_.g - top_.g) * k,
                 top_.b + (bottom_.b - top_.b) * k};
    }
    // Atenuado de noche
    const float dim = std::max(0.45f, std::min(1.0f, bright_ + 0.25f));
    color.r *= dim;
    color.g *= dim;
    color.b *= dim;

    highlight = 0;
    if (glossy && which >= 0 && which < 2) {
        const float s = eye_scale;
        const float cx = kW / 2 + (which ? kEyeGap : -kEyeGap) * s + gaze_x;
        const float cy = kEyeY + eye_offset_y + gaze_y;
        float w = 46 * s, h = 80 * s * openness;
        if (shape == Shape::kSurprised) { w = 58 * s; h = 66 * s * openness; }
        if (shape == Shape::kLove) { w = 44 * s; h = 40 * s; }
        const float ex = (x - (cx + w * 0.17f)) / (w * 0.13f);
        const float ey = (y - (cy - h * 0.25f)) / (h * 0.11f + 1);
        highlight = Clamp01((1 - (ex * ex + ey * ey)) * 2.5f) * 0.9f;
        // Filo de luz arriba, como un cristal
        highlight = std::max(highlight, Clamp01(1 + best / 2.5f) * (1 - t) * 0.35f);
    }
    return true;
}

void AuroraFace::FeaturesRect(int& x0, int& y0, int& x1, int& y1) const {
    const float s = eye_scale;
    const float cy = kEyeY + eye_offset_y + gaze_y;
    const float cx = kW / 2 + gaze_x;
    x0 = static_cast<int>(cx - kEyeGap * s - 38 * s) - 2;
    x1 = static_cast<int>(cx + kEyeGap * s + 38 * s) + 2;
    y0 = static_cast<int>(cy - 46 * s) - 2;
    y1 = static_cast<int>(cy + 46 * s) + 2;
    bool has_mouth = false;
    for (float m : mouth) has_mouth = has_mouth || m > 0;
    if (has_mouth) {
        const float my = kMouthY + eye_offset_y * 0.6f + gaze_y * 0.5f;
        y1 = std::max(y1, static_cast<int>(my + 16));
    }
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(kW - 1, x1);
    y1 = std::min(kH - 1, y1);
}

void AuroraFace::RenderRect(uint16_t* buffer, int x0, int y0, int x1, int y1) {
    int fx0, fy0, fx1, fy1;
    FeaturesRect(fx0, fy0, fx1, fy1);
    for (int y = y0; y <= y1; ++y) {
        const int gy = y >> 2, fy = y & 3;
        uint16_t* row = buffer + y * kW;
        const bool feature_row = y >= fy0 && y <= fy1;
        for (int x = x0; x <= x1; ++x) {
            const int gx = x >> 2, fx = x & 3;
            int v[3];
            for (int c = 0; c < 3; ++c) {
                const int top = field_[c][gy][gx] * (4 - fx) + field_[c][gy][gx + 1] * fx;
                const int bot = field_[c][gy + 1][gx] * (4 - fx) + field_[c][gy + 1][gx + 1] * fx;
                v[c] = (top * (4 - fy) + bot * fy) >> 4;
            }
            if (feature_row && x >= fx0 && x <= fx1) {
                float cov, hl;
                Rgb col;
                if (Shade(x + 0.5f, y + 0.5f, cov, col, hl)) {
                    const float r = (col.r + (255 - col.r) * hl) * 16;
                    const float g = (col.g + (255 - col.g) * hl) * 16;
                    const float b = (col.b + (255 - col.b) * hl) * 16;
                    v[0] = static_cast<int>(v[0] + (r - v[0]) * cov);
                    v[1] = static_cast<int>(v[1] + (g - v[1]) * cov);
                    v[2] = static_cast<int>(v[2] + (b - v[2]) * cov);
                }
            }
            const int d = kBayer[y & 3][x & 3];
            const int r5 = std::min(31, (v[0] + d * 8) >> 7);
            const int g6 = std::min(63, (v[1] + d * 4) >> 6);
            const int b5 = std::min(31, (v[2] + d * 8) >> 7);
            row[x] = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
        }
    }
}

void AuroraFace::RenderFull(uint16_t* buffer) {
    RenderRect(buffer, 0, 0, kW - 1, kH - 1);
    FeaturesRect(last_x0_, last_y0_, last_x1_, last_y1_);
}

void AuroraFace::RenderFeatures(uint16_t* buffer, int& x0, int& y0, int& x1, int& y1) {
    int cx0, cy0, cx1, cy1;
    FeaturesRect(cx0, cy0, cx1, cy1);
    x0 = std::min(cx0, last_x0_);
    y0 = std::min(cy0, last_y0_);
    x1 = std::max(cx1, last_x1_);
    y1 = std::max(cy1, last_y1_);
    RenderRect(buffer, x0, y0, x1, y1);
    last_x0_ = cx0;
    last_y0_ = cy0;
    last_x1_ = cx1;
    last_y1_ = cy1;
}
