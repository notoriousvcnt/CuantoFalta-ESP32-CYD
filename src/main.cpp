// CuantoFalta ESP32-CYD
// WiFi -> ETA de buses Red directo desde red.cl -> pantalla TFT.
//
// Configuración (WiFi y hasta 5 paraderos) en NVS, enviada por USB desde la
// página web (docs/index.html) con una línea JSON por el puerto serie.
// Ver README.md para el diagrama de flujo y el protocolo.
//
// Consulta a Red (la misma que usa la web "Cuándo llega" de red.cl):
//   1) GET página del paradero -> se busca en streaming:  $jwt = '<base64>'
//   2) base64 -> JWT (dura ~1 h; se reutiliza 45 min)
//   3) GET /predictorPlus/prediccion?t=<jwt>&codsimt=<paradero> -> JSON (~2 KB)
// El endpoint no está documentado: puede cambiar sin aviso.

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include "mbedtls/base64.h"

#ifndef POLL_SECONDS
#define POLL_SECONDS 30
#endif

static const char*    FW_VERSION  = "0.2";
static const uint8_t  SCHEMA_VER  = 1;          // versión del esquema de NVS
static const int      MAX_STOPS   = 5;
static const char*    HOST        = "www.red.cl";
static const uint32_t POLL_MS     = (uint32_t)POLL_SECONDS * 1000UL;
static const uint32_t TOKEN_TTL   = 45UL * 60 * 1000;
static const int      MAX_ROWS    = 5;
static const int      TOUCH_IRQ   = 36;         // XPT2046 PENIRQ de la CYD (activo en bajo)

TFT_eSPI tft;

// ---- Configuración (NVS) ----------------------------------------------------
struct Stop   { String code; String bus; };
struct Config { String ssid; String pass; Stop stops[MAX_STOPS]; int n = 0; };

Config g_cfg;
bool   g_configured = false;
int    g_cur = 0;                 // paradero que se muestra

enum LoadResult { LOAD_OK, LOAD_EMPTY, LOAD_NEWER };

// Migraciones del esquema. v1 es la versión inicial: todavía no hay nada que migrar.
// Para v2 en adelante: escribir primero las claves nuevas y subir "ver" AL FINAL,
// así un corte de energía a mitad de camino vuelve a ejecutar la migración sin dañar nada.
static void migrate(Preferences& p, uint8_t from) {
  // if (from < 2) { ...escribir claves nuevas... }
  if (from < SCHEMA_VER) p.putUChar("ver", SCHEMA_VER);
}

static LoadResult loadConfig() {
  Preferences p;
  p.begin("cf", false);
  uint8_t ver = p.getUChar("ver", 0);
  if (ver == 0) { p.end(); return LOAD_EMPTY; }
  if (ver > SCHEMA_VER) { p.end(); return LOAD_NEWER; }   // configuración de un firmware más nuevo
  migrate(p, ver);

  g_cfg = Config();
  g_cfg.ssid = p.getString("ssid", "");
  g_cfg.pass = p.getString("pass", "");
  int n = p.getUChar("n", 0);
  if (n > MAX_STOPS) n = MAX_STOPS;
  for (int i = 0; i < n; i++) {
    g_cfg.stops[i].code = p.getString((String("c") + i).c_str(), "");
    g_cfg.stops[i].bus  = p.getString((String("b") + i).c_str(), "");
    if (g_cfg.stops[i].code.isEmpty()) { n = i; break; }
  }
  g_cfg.n = n;
  p.end();
  return (g_cfg.ssid.isEmpty() || g_cfg.n == 0) ? LOAD_EMPTY : LOAD_OK;
}

static void saveConfig(const Config& c) {
  Preferences p;
  p.begin("cf", false);
  p.clear();
  p.putString("ssid", c.ssid);
  p.putString("pass", c.pass);
  p.putUChar("n", c.n);
  for (int i = 0; i < c.n; i++) {
    p.putString((String("c") + i).c_str(), c.stops[i].code);
    p.putString((String("b") + i).c_str(), c.stops[i].bus);
  }
  p.putUChar("ver", SCHEMA_VER);    // siempre al final
  p.end();
}

// ---- Protocolo serie con la página web --------------------------------------
// Entrada : una línea JSON.
//   {"cmd":"info"}
//   {"wifi":{"ssid":"..","pass":".."},"stops":[{"code":"PA433","bus":"509"}, ...]}
// Salida  : líneas que empiezan con "CFG:" seguidas de JSON (el resto del puerto
//           serie son logs de depuración que la web ignora).
static String g_line;

static void reply(JsonDocument& d) {
  Serial.print("CFG:");
  serializeJson(d, Serial);
  Serial.println();
}

static void replyErr(const char* msg) {
  JsonDocument d;
  d["ok"] = false;
  d["error"] = msg;
  reply(d);
}

// Solo letras y números; len entre minLen y maxLen.
static bool alnum(const char* s, size_t minLen, size_t maxLen) {
  size_t n = strlen(s);
  if (n < minLen || n > maxLen) return false;
  for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i])) return false;
  return true;
}

static void handleLine(const String& line) {
  JsonDocument doc;
  if (deserializeJson(doc, line)) { replyErr("JSON invalido"); return; }

  if (strcmp(doc["cmd"] | "", "info") == 0) {
    JsonDocument d;
    d["ok"] = true;
    d["fw"] = FW_VERSION;
    d["schema"] = SCHEMA_VER;
    d["configured"] = g_configured;
    d["stops"] = g_configured ? g_cfg.n : 0;
    reply(d);
    return;
  }

  Config c;
  const char* ssid = doc["wifi"]["ssid"] | "";
  const char* pass = doc["wifi"]["pass"] | "";
  if (strlen(ssid) < 1 || strlen(ssid) > 32) { replyErr("ssid: 1 a 32 caracteres"); return; }
  if (strlen(pass) > 63)                     { replyErr("clave: maximo 63 caracteres"); return; }
  c.ssid = ssid;
  c.pass = pass;

  JsonArray stops = doc["stops"].as<JsonArray>();
  if (stops.isNull() || stops.size() < 1)    { replyErr("falta al menos un paradero"); return; }
  if ((int)stops.size() > MAX_STOPS)         { replyErr("maximo 5 paraderos"); return; }
  for (JsonObject s : stops) {
    const char* code = s["code"] | "";
    const char* bus  = s["bus"]  | "";
    if (!alnum(code, 2, 10))                 { replyErr("codigo de paradero invalido"); return; }
    if (bus[0] && !alnum(bus, 1, 8))         { replyErr("recorrido invalido"); return; }
    c.stops[c.n].code = code;
    c.stops[c.n].bus  = bus;
    c.n++;
  }

  saveConfig(c);
  JsonDocument d;
  d["ok"] = true;
  d["restart"] = true;
  reply(d);
  Serial.flush();
  delay(300);
  ESP.restart();            // la configuración nueva se aplica al reiniciar
}

static void pollSerial() {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (g_line.startsWith("{")) handleLine(g_line);
      g_line = "";
    } else if (g_line.length() < 1024) {
      g_line += ch;
    } else {
      g_line = "";          // línea demasiado larga: se descarta
    }
  }
}

// ---- Pantalla ---------------------------------------------------------------
static const int W = 320, H = 240;       // rotación 1 (horizontal)
static const int STATUS_Y = H - 20;

static void statusLine(const String& msg, uint16_t color) {
  tft.fillRect(0, STATUS_Y, W, 20, TFT_BLACK);
  tft.setTextColor(color, TFT_BLACK);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(msg, 4, STATUS_Y + 10, 2);
}

static void splash(const String& l1, const String& l2 = "", const String& l3 = "") {
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(l1, W / 2, H / 2 - 24, 4);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  if (l2.length()) tft.drawString(l2, W / 2, H / 2 + 8, 2);
  if (l3.length()) tft.drawString(l3, W / 2, H / 2 + 28, 2);
}

// ---- HTTP mínimo ------------------------------------------------------------
// HTTP/1.0 a propósito: el servidor no usa "chunked", el cuerpo se lee tal cual.
static bool openGet(WiFiClientSecure& c, const String& path) {
  c.setInsecure();   // PoC: no valida el certificado
  c.setTimeout(10);  // segundos
  if (!c.connect(HOST, 443)) return false;
  c.print(String("GET ") + path + " HTTP/1.0\r\nHost: " + HOST +
          "\r\nUser-Agent: Mozilla/5.0\r\nConnection: close\r\n\r\n");

  String status = c.readStringUntil('\n');
  if (!status.startsWith("HTTP/1.") || status.indexOf(" 200") < 0) return false;
  while (c.connected()) {                        // saltar cabeceras
    String h = c.readStringUntil('\n');
    if (h == "\r" || h.length() == 0) break;
  }
  return true;
}

// ---- Paso 1: token leyendo el HTML en streaming ------------------------------
static String g_jwt;
static uint32_t g_jwtAt = 0;

static bool fetchToken(const String& stop, String& jwtOut) {
  WiFiClientSecure c;
  if (!openGet(c, String("/planifica-tu-viaje/cuando-llega/?codsimt=") + stop)) return false;

  const char* key = "$jwt = '";
  const size_t klen = strlen(key);
  size_t k = 0;
  bool inside = false;
  String b64;
  uint32_t t0 = millis();

  while ((c.connected() || c.available()) && millis() - t0 < 20000) {
    if (!c.available()) { delay(1); continue; }
    char ch = (char)c.read();
    if (!inside) {
      if (ch == key[k]) { if (++k == klen) inside = true; }
      else k = (ch == key[0]) ? 1 : 0;
    } else {
      if (ch == '\'') break;
      if (b64.length() < 600) b64 += ch;
    }
  }
  c.stop();
  if (b64.isEmpty()) return false;

  unsigned char out[512];
  size_t olen = 0;
  int rc = mbedtls_base64_decode(out, sizeof(out) - 1, &olen,
                                 (const unsigned char*)b64.c_str(), b64.length());
  if (rc != 0 || olen == 0) return false;
  out[olen] = 0;
  jwtOut = String((char*)out);
  return true;
}

// ---- Paso 2: predicción -----------------------------------------------------
static bool fetchPrediction(const String& jwt, const String& stop, JsonDocument& doc) {
  WiFiClientSecure c;
  if (!openGet(c, String("/predictorPlus/prediccion?t=") + jwt + "&codsimt=" + stop)) return false;

  JsonDocument filter;
  filter["nomett"] = true;
  filter["horaprediccion"] = true;
  JsonObject f = filter["servicios"]["item"][0].to<JsonObject>();
  f["servicio"] = true;
  f["destino"] = true;
  f["codigorespuesta"] = true;
  f["horaprediccionbus1"] = true;
  f["horaprediccionbus2"] = true;
  f["distanciabus1"] = true;

  DeserializationError err = deserializeJson(doc, c, DeserializationOption::Filter(filter));
  c.stop();
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }
  return !doc["nomett"].isNull();
}

// ---- "Entre 5 Y 9 min" -> "5-9 min"; "Mas de 56 min" -> ">56 min" ------------
static String formatEta(const char* s) {
  if (!s || !*s) return "--";
  int a = -1, b = -1;
  for (const char* p = s; *p;) {
    if (isdigit((unsigned char)*p)) {
      int v = atoi(p);
      if (a < 0) a = v; else b = v;
      while (isdigit((unsigned char)*p)) p++;
    } else p++;
  }
  if (a < 0) return strcasestr(s, "lleg") ? String("llegando") : String(s);
  if (strncasecmp(s, "Menos", 5) == 0) return String("<") + a + " min";
  if (strncasecmp(s, "Mas", 3) == 0)   return String(">") + a + " min";
  if (b >= 0) return String(a) + "-" + b + " min";
  return String(a) + " min";
}

// ---- Dibujar una consulta ---------------------------------------------------
static int g_row = 0;

static void drawService(JsonObject s) {
  const String& bus = g_cfg.stops[g_cur].bus;
  const char* srv = s["servicio"] | "";
  if (!bus.isEmpty() && bus != srv) return;
  if (g_row >= MAX_ROWS) return;

  const int y = 44 + g_row * 38;
  tft.fillRect(0, y, W, 36, TFT_BLACK);

  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString(srv, 4, y + 10, 4);                         // recorrido
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(s["destino"] | "", 4, y + 28, 2);           // destino

  if (strcmp(s["codigorespuesta"] | "", "00") != 0) {        // 40 = inhabilitada, 10 = sin buses...
    tft.setTextColor(TFT_RED, TFT_BLACK);
    tft.setTextDatum(MR_DATUM);
    tft.drawString("sin datos", W - 4, y + 10, 2);
  } else {
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(formatEta(s["horaprediccionbus1"] | ""), W - 4, y + 10, 4);
    tft.setTextColor(TFT_CYAN, TFT_BLACK);
    tft.drawString(formatEta(s["horaprediccionbus2"] | ""), W - 4, y + 28, 2);
    Serial.printf("%s -> %s: %s | %s\n", srv, s["destino"] | "",
                  s["horaprediccionbus1"] | "", s["horaprediccionbus2"] | "");
  }
  g_row++;
}

static void drawPrediction(JsonDocument& doc) {
  tft.fillRect(0, 0, W, 40, TFT_BLACK);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(g_cfg.stops[g_cur].code + "  " + (doc["horaprediccion"] | ""), 4, 2, 4);
  if (g_cfg.n > 1) {                                          // indicador "2/3" para el toque
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft.drawString(String(g_cur + 1) + "/" + g_cfg.n, W - 4, 2, 4);
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(doc["nomett"] | "", 4, 26, 2);

  tft.fillRect(0, 40, W, STATUS_Y - 40, TFT_BLACK);
  g_row = 0;
  JsonVariant items = doc["servicios"]["item"];
  if (items.is<JsonArray>()) {
    for (JsonObject s : items.as<JsonArray>()) drawService(s);
  } else if (items.is<JsonObject>()) {      // un solo servicio puede venir como objeto
    drawService(items.as<JsonObject>());
  }
  if (g_row == 0) {
    tft.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft.setTextDatum(MC_DATUM);
    tft.drawString(String("Sin servicio ") + g_cfg.stops[g_cur].bus, W / 2, H / 2, 4);
  }
}

// ---- Un ciclo de consulta ----------------------------------------------------
static uint32_t g_lastOk = 0;     // millis() de la última consulta exitosa (0 = ninguna para este paradero)

static bool update() {
  const String stop = g_cfg.stops[g_cur].code;
  bool fresh = false;
  if (g_jwt.isEmpty() || millis() - g_jwtAt > TOKEN_TTL) {
    if (!fetchToken(stop, g_jwt)) { Serial.println("No se pudo obtener el token"); return false; }
    g_jwtAt = millis();
    fresh = true;
  }
  JsonDocument doc;
  if (!fetchPrediction(g_jwt, stop, doc)) {
    if (fresh) return false;                 // el token era nuevo: error real
    g_jwt = "";                              // token vencido o rechazado: reintentar con uno nuevo
    return update();
  }
  drawPrediction(doc);
  g_lastOk = millis();
  return true;
}

// ---- WiFi y OTA ---------------------------------------------------------------
static bool g_otaStarted = false;

static void startOta() {
  ArduinoOTA.setHostname("cuantofalta");     // sin contraseña: solo para red doméstica
  ArduinoOTA.onStart([]() { splash("Actualizando", "no apagues la placa"); });
  ArduinoOTA.begin();
  g_otaStarted = true;
}

static void connectWifi() {
  splash("Conectando WiFi", g_cfg.ssid);
  WiFi.mode(WIFI_STA);
  WiFi.begin(g_cfg.ssid.c_str(), g_cfg.pass.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(300);
    pollSerial();                // sigue escuchando la configuración
  }
}

// ---- Toque: solo se usa la línea PENIRQ del XPT2046 ----------------------------
static bool touchTapped() {
  static bool wasDown = false;
  static uint32_t lastTap = 0;
  bool down = digitalRead(TOUCH_IRQ) == LOW;
  bool tap = down && !wasDown && millis() - lastTap > 500;
  if (tap) lastTap = millis();
  wasDown = down;
  return tap;
}

// ---- Principal ---------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(TOUCH_IRQ, INPUT);
#ifdef TFT_BL
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);
#endif
  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);

  Serial.println();
  Serial.printf("CFG:{\"event\":\"ready\",\"fw\":\"%s\",\"schema\":%d}\n", FW_VERSION, SCHEMA_VER);

  LoadResult r = loadConfig();
  if (r == LOAD_OK) {
    g_configured = true;
    connectWifi();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("WiFi OK %s\n", WiFi.localIP().toString().c_str());
      startOta();
    }
  } else if (r == LOAD_NEWER) {
    splash("Config. de otro firmware", "Reconfigura desde la web", "(USB + Chrome o Edge)");
  } else {
    splash("Configura desde la web", "Conecta la placa por USB", "(Chrome o Edge)");
  }
}

void loop() {
  static uint32_t lastTry = 0, lastStatus = 0, lastReconnect = 0;
  static bool first = true;

  pollSerial();                              // la configuración puede llegar en cualquier momento
  if (!g_configured) { delay(20); return; }

  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastReconnect > 5000) {
      lastReconnect = millis();
      statusLine("Sin WiFi, reintentando...", TFT_RED);
      WiFi.reconnect();
    }
    delay(20);
    return;
  }
  if (!g_otaStarted) startOta();
  ArduinoOTA.handle();

  bool force = false;
  if (g_cfg.n > 1 && touchTapped()) {        // toque corto: siguiente paradero
    g_cur = (g_cur + 1) % g_cfg.n;
    g_lastOk = 0;
    splash("Consultando...", g_cfg.stops[g_cur].code);
    force = true;
  }

  if (first || force || millis() - lastTry >= POLL_MS) {
    first = false;
    lastTry = millis();
    statusLine("Actualizando...", TFT_YELLOW);
    if (!update() && g_lastOk == 0) splash("Error de consulta", "reintentando");
  }

  // Línea de estado: antigüedad del último dato bueno (1 vez por segundo)
  if (g_lastOk && millis() - lastStatus >= 1000) {
    lastStatus = millis();
    uint32_t age = (millis() - g_lastOk) / 1000;
    bool stale = age > (uint32_t)POLL_SECONDS * 2;
    statusLine(String(stale ? "SIN DATOS NUEVOS, hace " : "Actualizado hace ") + age + " s",
               stale ? TFT_RED : TFT_DARKGREY);
  }
  delay(20);
}
