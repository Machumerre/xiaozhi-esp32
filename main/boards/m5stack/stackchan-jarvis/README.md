# StackChan Jarvis

Variante del StackChan (M5Stack CoreS3 + cuello de dos servos Feetech) con la interfaz y las
herramientas del Jarvis del SparkBot: cara animada, reloj, pantalla de "pensando", modo noche,
Pomodoro y exámenes, tiempo, alarmas, agenda, compañero (nivel, racha, memoria), experto (Gemini)
y navegador. Las pantallas se dibujaron para 240x240 y aquí se centran en la de 320x240.

Extra respecto al StackChan original: el cuello hace gestos según la emoción (asiente, niega,
se sorprende, piensa mirando a un lado) y en reposo mira alrededor de vez en cuando. Si se mueve
el cuello con `self.neck.set_angles`, los movimientos automáticos se apartan 15 s.

Compilar:

```bash
python ./scripts/build.py m5stack/stackchan-jarvis --language es-ES --wake-word wn9_jarvis_tts
```

Las claves de IA van en `secrets.h` (lo genera el workflow desde los secretos de GitHub).
