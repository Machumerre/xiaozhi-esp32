// Medidor de rendimiento en pantalla (solo en las versiones de diagnóstico).
// Una línea arriba con: RAM interna libre (y la mínima desde el arranque), PSRAM libre,
// uso de cada núcleo de la CPU, fotogramas por segundo de la pantalla y señal del wifi.
// Así el usuario puede mandar una foto y se sabe qué falta: memoria, CPU o red.
#ifndef PERF_HUD_H
#define PERF_HUD_H

#include <lvgl.h>

class PerfHud {
public:
    static void Start(bool visible);  // llamar con la pantalla ya creada (toma el bloqueo de LVGL él solo)
    static void Toggle();             // enseñar / ocultar (desde cualquier tarea)
};

#endif  // PERF_HUD_H
