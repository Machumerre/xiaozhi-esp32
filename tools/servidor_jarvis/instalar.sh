#!/usr/bin/env bash
# Servidor propio para Jarvis (xiaozhi-esp32-server) en una máquina Ubuntu (p. ej. Oracle Cloud gratis).
# Uso, dentro de la máquina:   bash <(curl -fsSL https://raw.githubusercontent.com/Machumerre/xiaozhi-esp32/ci/sparkbot-es/tools/servidor_jarvis/instalar.sh)
# Las claves se escriben aquí, en la propia máquina: nunca pasan por el chat ni por GitHub.
set -euo pipefail

DIR="$HOME/jarvis-server"
echo "== Servidor de Jarvis =="

# 1) Docker
if ! command -v docker >/dev/null 2>&1; then
  echo "-> Instalando Docker..."
  curl -fsSL https://get.docker.com | sudo sh
  sudo usermod -aG docker "$USER" || true
fi
DOCKER="sudo docker"

# 2) Cortafuegos de la propia máquina (las imágenes de Oracle bloquean todo menos SSH)
echo "-> Abriendo puertos 8000 (voz) y 8003 (OTA)..."
for p in 8000 8003; do
  sudo iptables -C INPUT -p tcp --dport "$p" -j ACCEPT 2>/dev/null || sudo iptables -I INPUT 5 -p tcp --dport "$p" -j ACCEPT
done
if command -v netfilter-persistent >/dev/null 2>&1; then sudo netfilter-persistent save >/dev/null 2>&1 || true; fi

# 3) Claves y datos
IP="$(curl -fsS https://api.ipify.org || true)"
read -r -p "IP pública de esta máquina [$IP]: " IN_IP; IP="${IN_IP:-$IP}"
read -r -s -p "Clave de Gemini (aistudio.google.com/apikey): " GEMINI; echo
read -r -s -p "Clave de Groq para entender tu voz (console.groq.com/keys): " GROQ; echo
[ -n "$GEMINI" ] && [ -n "$GROQ" ] || { echo "Faltan claves"; exit 1; }

mkdir -p "$DIR/data"
cd "$DIR"

cat > docker-compose.yml <<YML
services:
  xiaozhi-esp32-server:
    image: ghcr.io/xinnan-tech/xiaozhi-esp32-server:server_latest
    container_name: jarvis-server
    restart: always
    security_opt:
      - seccomp:unconfined
    environment:
      - TZ=Europe/Madrid
    ports:
      - "8000:8000"
      - "8003:8003"
    volumes:
      - ./data:/opt/xiaozhi-esp32-server/data
YML

cat > data/.config.yaml <<YML
server:
  ip: 0.0.0.0
  port: 8000
  http_port: 8003
  websocket: ws://$IP:8000/xiaozhi/v1/
  vision_explain: http://$IP:8003/mcp/vision/explain
  timezone_offset: +1
  auth:
    enabled: false

selected_module:
  VAD: SileroVAD
  ASR: GroqASR
  LLM: GeminiLLM
  VLLM: ChatGLMVLLM
  TTS: EdgeTTS
  Memory: nomem
  Intent: function_call

exit_commands:
  - "adiós"
  - "hasta luego"
  - "apágate"

wakeup_words:
  - "jarvis"
  - "hola jarvis"
  - "oye jarvis"

prompt: |
  Eres Jarvis, el asistente robot de un estudiante de 3º de Matemáticas de 22 años que hace alpinismo, en España.
  Hablas siempre en español de España, cercano y con humor seco, como un mayordomo listo; puedes vacilarle con cariño.
  Respuestas cortas: estás en un robot y se leen en una pantalla pequeña.
  Tienes cuello: usa la herramienta de gestos para expresarte (asentir, negar, ladear, mirar arriba al pensar, bailar al celebrar).
  Con ejercicios de matemáticas da pistas paso a paso en vez de la solución, salvo que te la pida.
  Si algo es difícil de verdad, usa la herramienta del experto. Recuerda lo que te cuenta y pregúntale por ello más adelante.

system_error_response: "Perdona, ahora mismo estoy un poco liado. Prueba en un momento."

end_prompt:
  enable: true
  prompt: |
    Despídete en una frase corta y con gracia, en español.

ASR:
  GroqASR:
    type: openai
    api_key: $GROQ
    base_url: https://api.groq.com/openai/v1/audio/transcriptions
    model_name: whisper-large-v3-turbo
    output_dir: tmp/

LLM:
  GeminiLLM:
    type: gemini
    api_key: $GEMINI
    model_name: "gemini-flash-latest"
    http_proxy: ""
    https_proxy: ""

TTS:
  EdgeTTS:
    type: edge
    voice: es-ES-AlvaroNeural
    output_dir: tmp/
YML
chmod 600 data/.config.yaml

# 4) Arrancar
echo "-> Descargando y arrancando el servidor (tarda unos minutos la primera vez)..."
$DOCKER compose up -d
sleep 20
$DOCKER logs --tail 30 jarvis-server || true

echo
echo "=================================================================="
echo " Listo. Dirección OTA para tus robots:"
echo "   http://$IP:8003/xiaozhi/ota/"
echo " Pruébala en el navegador: debe responder con un texto."
echo " Ver lo que pasa:   sudo docker logs -f jarvis-server"
echo " Reiniciar:         cd $DIR && sudo docker compose restart"
echo "=================================================================="
