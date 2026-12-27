/*
 * ============================================================================
 * EngLife - ESP32 Painel Online (MQTT -> https://rogerio140.github.io/ESP32_test/)
 * ============================================================================
 * O ESP32 conecta diretamente ao broker MQTT (broker.emqx.io) e envia
 * Data, Hora, Temperatura (DS18B20/RTC), estado do Motor (D26) e LEDs (D18/D19)
 * para a página HTML no GitHub Pages — a página NÃO precisa procurar IP!
 *
 * Bibliotecas necessárias na Arduino IDE (Library Manager):
 *   - WiFi, Wire, Preferences (nativas do core ESP32)
 *   - PubSubClient (by Nick O'Leary)
 *   - RTClib (by Adafruit)
 *   - OneWire (by Paul Stoffregen)
 *   - DallasTemperature (by Miles Burton)
 *   - ArduinoJson (v7)
 * ============================================================================
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <RTClib.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>

// ============================================================================
// CONFIGURAÇÕES DE WI-FI, MQTT E HARDWARE
// ============================================================================
const char* WIFI_SSID     = "GLAIZ_2G";
const char* WIFI_PASSWORD = "12121254";

// Broker MQTT público gratuito (mesmo usado pelo index.html no GitHub Pages)
const char* MQTT_BROKER = "broker.emqx.io";
const int   MQTT_PORT   = 1883;

// Tópicos exclusivos do seu projeto (devem ser iguais aos do index.html)
const char* TOPICO_ESTADO  = "englife/rogerio140/esp32_test/estado";
const char* TOPICO_COMANDO = "englife/rogerio140/esp32_test/comando";
const char* TOPICO_ONLINE  = "englife/rogerio140/esp32_test/online";

// Pinos de Hardware
const int PINO_MOTOR = 26;         // Motor / Relé (D26)
const int PINO_LED18 = 18;         // LED no pino D18 (GPIO 18)
const int PINO_LED19 = 19;         // LED no pino D19 (GPIO 19)
const bool RELE_ATIVO_LOW = false; // true se seu módulo relé aciona em LOW

// NTP (Brasília UTC-3)
const char* NTP_SERVER      = "pool.ntp.org";
const long  GMT_OFFSET_SEC  = -3 * 3600;
const int   DAYLIGHT_OFFSET = 0;

// ============================================================================
// OBJETOS E ESTADO GLOBAL
// ============================================================================
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
Preferences prefs;
RTC_DS3231 rtc3231;
RTC_DS1307 rtc1307;

bool temRTC3231 = false;
bool temRTC1307 = false;
int pinoDS18B20 = -1;
OneWire* oneWireTemp = nullptr;
DallasTemperature* sensorDS18B20 = nullptr;
String fonteTemp = "Nenhum sensor";

// Intervalo configurável pela página (salvo na Flash)
unsigned long intervaloSeg = 5;
unsigned long ultimaColetaMs = 0;
unsigned long leituraSeq = 0;

// Última leitura do RTC / DS18B20
String ultimaData = "--/--/----";
String ultimaHora = "--:--:--";
float  ultimaTemp = NAN;

// Estado do motor (controle não-bloqueante)
bool motorLigado = false;
unsigned long motorInicioMs = 0;
unsigned long motorDuracaoMs = 0;
unsigned long ultimoProgressoMotorMs = 0;

// Estado dos LEDs D18 e D19
bool led18Ligado = false;
bool led19Ligado = false;

// Controle de reconexão não-bloqueante
unsigned long ultimaTentativaMqttMs = 0;

// ============================================================================
// HARDWARE: MOTOR E LEDS
// ============================================================================
void publicarEstado(bool incrementarSeq);

void aplicarMotor(bool ligar) {
  motorLigado = ligar;
  if (RELE_ATIVO_LOW) {
    digitalWrite(PINO_MOTOR, ligar ? LOW : HIGH);
  } else {
    digitalWrite(PINO_MOTOR, ligar ? HIGH : LOW);
  }
}

void iniciarMotorPorTempo(float segundos) {
  if (segundos <= 0.0f) {
    aplicarMotor(false);
    motorDuracaoMs = 0;
    Serial.println("[MOTOR] Parado manualmente.");
    publicarEstado(false);
    return;
  }
  if (segundos > 120.0f) segundos = 120.0f;
  motorInicioMs = millis();
  motorDuracaoMs = (unsigned long)(segundos * 1000.0f);
  ultimoProgressoMotorMs = millis();
  aplicarMotor(true);
  Serial.printf("[MOTOR] Acionado por %.2fs\n", segundos);
  publicarEstado(false);
}

void setLed(int pino, bool estado) {
  if (pino == PINO_LED18) {
    led18Ligado = estado;
    digitalWrite(PINO_LED18, estado ? HIGH : LOW);
    Serial.printf("[LED] D18 -> %s\n", estado ? "LIGADO" : "DESLIGADO");
  } else if (pino == PINO_LED19) {
    led19Ligado = estado;
    digitalWrite(PINO_LED19, estado ? HIGH : LOW);
    Serial.printf("[LED] D19 -> %s\n", estado ? "LIGADO" : "DESLIGADO");
  }
}

// ============================================================================
// RTC + DS18B20 (AUTO-DETECÇÃO)
// ============================================================================
void sincronizarRTCComNTP() {
  configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET, NTP_SERVER);
  struct tm ti;
  if (getLocalTime(&ti, 5000)) {
    DateTime dt(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
                ti.tm_hour, ti.tm_min, ti.tm_sec);
    if (temRTC3231) rtc3231.adjust(dt);
    else if (temRTC1307) rtc1307.adjust(dt);
    Serial.println("[RTC] Hora sincronizada via NTP.");
  }
}

void detectarDS18B20() {
  // Procura DS18B20 nos GPIOs livres (pula LEDs 18/19, Motor 26 e I2C 21/22)
  const int pinos[] = {23, 32, 14, 27, 33, 25, 4, 5, 13, 15, 16, 17};
  for (int pino : pinos) {
    OneWire ow(pino);
    byte addr[8];
    ow.reset_search();
    if (ow.search(addr) && OneWire::crc8(addr, 7) == addr[7] && addr[0] == 0x28) {
      pinoDS18B20 = pino;
      oneWireTemp = new OneWire(pino);
      sensorDS18B20 = new DallasTemperature(oneWireTemp);
      sensorDS18B20->begin();
      sensorDS18B20->requestTemperatures();
      delay(200);
      sensorDS18B20->requestTemperatures();
      fonteTemp = "DS18B20 (GPIO " + String(pino) + ")";
      Serial.printf("[TEMP] DS18B20 detectado no GPIO %d! Leitura: %.2f °C\n",
                    pino, sensorDS18B20->getTempCByIndex(0));
      return;
    }
  }
  Serial.println("[TEMP] Nenhum DS18B20 encontrado nos GPIOs livres.");
}

void inicializarRTC() {
  Wire.begin(21, 22);
  detectarDS18B20();

  if (rtc3231.begin()) {
    Wire.beginTransmission(0x68);
    Wire.write(0x12);
    Wire.endTransmission();
    Wire.requestFrom(0x68, 1);
    byte lsbTemp = Wire.available() ? Wire.read() : 0xFF;
    float t = rtc3231.getTemperature();

    if ((lsbTemp & 0x3F) == 0 && !isnan(t) && t > -10.0f && t < 85.0f) {
      temRTC3231 = true;
      if (pinoDS18B20 == -1) fonteTemp = "RTC DS3231 (interno)";
      Serial.printf("[RTC] DS3231 detectado! Temp interna: %.2f °C\n", t);
      if (rtc3231.lostPower()) {
        rtc3231.adjust(DateTime(F(__DATE__), F(__TIME__)));
      }
      return;
    }
  }
  if (rtc1307.begin()) {
    temRTC1307 = true;
    if (!rtc1307.isrunning()) {
      rtc1307.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
    Serial.println("[RTC] DS1307 detectado.");
  } else {
    Serial.println("[RTC] Nenhum RTC encontrado em SDA=21/SCL=22 (usando relogio interno).");
  }
}

void coletarDadosRTC() {
  DateTime agora(2026, 1, 1, 0, 0, 0);
  bool horaOk = false;

  if (temRTC3231) {
    agora = rtc3231.now();
    horaOk = true;
  } else if (temRTC1307) {
    agora = rtc1307.now();
    horaOk = true;
  } else {
    struct tm ti;
    if (getLocalTime(&ti, 100)) {
      agora = DateTime(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
                       ti.tm_hour, ti.tm_min, ti.tm_sec);
      horaOk = true;
    }
  }

  if (sensorDS18B20 != nullptr && pinoDS18B20 != -1) {
    sensorDS18B20->requestTemperatures();
    float t = sensorDS18B20->getTempCByIndex(0);
    ultimaTemp = (t != DEVICE_DISCONNECTED_C && t > -55.0f && t < 125.0f) ? t : NAN;
  } else if (temRTC3231) {
    ultimaTemp = rtc3231.getTemperature();
  } else {
    ultimaTemp = NAN;
  }

  if (horaOk) {
    char bufData[16];
    char bufHora[16];
    sprintf(bufData, "%02d/%02d/%04d", agora.day(), agora.month(), agora.year());
    sprintf(bufHora, "%02d:%02d:%02d", agora.hour(), agora.minute(), agora.second());
    ultimaData = String(bufData);
    ultimaHora = String(bufHora);
  }
}

// ============================================================================
// FLASH (INTERVALO)
// ============================================================================
void carregarConfigFlash() {
  if (prefs.begin("painel_local", true)) {
    unsigned long salvo = prefs.getULong("interv_seg", 5);
    if (salvo >= 1 && salvo <= 3600) intervaloSeg = salvo;
    prefs.end();
  }
}

void salvarConfigFlash() {
  if (prefs.begin("painel_local", false)) {
    prefs.putULong("interv_seg", intervaloSeg);
    prefs.end();
  }
}

// ============================================================================
// MQTT: PUBLICAÇÃO E RECEBIMENTO DE COMANDOS DA PÁGINA
// ============================================================================
void publicarEstado(bool incrementarSeq) {
  if (!mqtt.connected()) return;

  if (incrementarSeq) {
    leituraSeq++;
  }

  JsonDocument doc;
  doc["seq"] = leituraSeq;
  doc["nova_leitura"] = incrementarSeq;
  doc["data"] = ultimaData;
  doc["hora"] = ultimaHora;
  if (!isnan(ultimaTemp)) {
    doc["temperatura"] = roundf(ultimaTemp * 100.0f) / 100.0f;
  } else {
    doc["temperatura"] = nullptr;
  }
  doc["fonte_temp"] = fonteTemp;
  doc["intervalo_seg"] = intervaloSeg;
  doc["ip"] = WiFi.localIP().toString();
  doc["mac"] = WiFi.macAddress();

  unsigned long restanteMs = 0;
  if (motorLigado) {
    unsigned long decorrido = millis() - motorInicioMs;
    restanteMs = (decorrido < motorDuracaoMs) ? (motorDuracaoMs - decorrido) : 0;
  }
  doc["motor_ligado"] = motorLigado;
  doc["motor_restante_s"] = roundf((restanteMs / 1000.0f) * 10.0f) / 10.0f;
  doc["led18"] = led18Ligado;
  doc["led19"] = led19Ligado;

  String out;
  serializeJson(doc, out);

  // Retained = true: ao abrir a página, ela recebe o último estado na hora!
  mqtt.publish(TOPICO_ESTADO, out.c_str(), true);

  if (incrementarSeq) {
    Serial.printf("[MQTT #%lu] %s %s | Temp (%s): %.2f °C | Intervalo: %lus\n",
                  leituraSeq, ultimaData.c_str(), ultimaHora.c_str(),
                  fonteTemp.c_str(), isnan(ultimaTemp) ? -999.0f : ultimaTemp, intervaloSeg);
  }
}

void aoReceberComandoMQTT(char* topic, byte* payload, unsigned int length) {
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  Serial.printf("[MQTT CMD] %s\n", msg.c_str());

  JsonDocument doc;
  if (deserializeJson(doc, msg)) {
    Serial.println("[MQTT CMD] JSON invalido.");
    return;
  }

  String acao = String((const char*)(doc["acao"] | ""));
  acao.toLowerCase();

  if (acao == "motor") {
    float tempo = doc["tempo"] | 0.0f;
    iniciarMotorPorTempo(tempo);
  } else if (acao == "led") {
    int pino = doc["pino"] | 0;
    bool estado = doc["estado"] | false;
    setLed(pino, estado);
    publicarEstado(false);
  } else if (acao == "intervalo") {
    unsigned long novo = doc["intervalo_seg"] | 0;
    if (novo >= 1 && novo <= 3600) {
      intervaloSeg = novo;
      salvarConfigFlash();
      ultimaColetaMs = millis();
      coletarDadosRTC();
      publicarEstado(true);
      Serial.printf("[CFG] Novo intervalo aplicado: %lus\n", intervaloSeg);
    }
  } else if (acao == "sync") {
    coletarDadosRTC();
    publicarEstado(true);
  }
}

void conectarMQTTSeNecessario() {
  if (mqtt.connected()) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() - ultimaTentativaMqttMs < 5000) return;

  ultimaTentativaMqttMs = millis();
  String clientId = "EngLife_ESP32_" + WiFi.macAddress();
  clientId.replace(":", "");

  Serial.printf("[MQTT] Conectando em %s:%d...\n", MQTT_BROKER, MQTT_PORT);

  // Last Will (LWT): se o ESP32 perder energia/Wi-Fi, o broker avisa a página como "offline"
  if (mqtt.connect(clientId.c_str(), NULL, NULL, TOPICO_ONLINE, 0, true, "offline")) {
    Serial.println("[MQTT] Conectado! Enviando dados para https://rogerio140.github.io/ESP32_test/");
    mqtt.publish(TOPICO_ONLINE, "online", true);
    mqtt.subscribe(TOPICO_COMANDO);
    coletarDadosRTC();
    publicarEstado(true);
  } else {
    Serial.printf("[MQTT] Falha rc=%d. Tentando novamente em 5s...\n", mqtt.state());
  }
}

// ============================================================================
// SETUP E LOOP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== EngLife ESP32 -> GitHub Pages (MQTT) ===");

  pinMode(PINO_MOTOR, OUTPUT);
  pinMode(PINO_LED18, OUTPUT);
  pinMode(PINO_LED19, OUTPUT);
  aplicarMotor(false);
  setLed(PINO_LED18, false);
  setLed(PINO_LED19, false);

  carregarConfigFlash();
  inicializarRTC();

  Serial.printf("[WIFI] Conectando a %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();
  Serial.printf("[WIFI] Conectado! IP: %s\n", WiFi.localIP().toString().c_str());

  sincronizarRTCComNTP();

  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setBufferSize(1024);
  mqtt.setCallback(aoReceberComandoMQTT);

  conectarMQTTSeNecessario();
  ultimaColetaMs = millis();
}

void loop() {
  unsigned long agora = millis();

  // 1. PRIORIDADE MÁXIMA: desliga o motor no tempo exato
  if (motorLigado) {
    if (agora - motorInicioMs >= motorDuracaoMs) {
      aplicarMotor(false);
      motorDuracaoMs = 0;
      Serial.println("[MOTOR] Desligado automaticamente ao fim do tempo.");
      publicarEstado(false);
    } else if (agora - ultimoProgressoMotorMs >= 500) {
      ultimoProgressoMotorMs = agora;
      publicarEstado(false); // Atualiza contagem regressiva na página em tempo real
    }
  }

  // 2. Mantém MQTT conectado e processa comandos instantâneos da página
  if (!mqtt.connected()) {
    conectarMQTTSeNecessario();
  } else {
    mqtt.loop();
  }

  // 3. Coleta data, hora e temperatura e envia para a página no intervalo configurado
  if (!motorLigado && (agora - ultimaColetaMs >= intervaloSeg * 1000UL)) {
    ultimaColetaMs = agora;
    coletarDadosRTC();
    publicarEstado(true);
  }
}
