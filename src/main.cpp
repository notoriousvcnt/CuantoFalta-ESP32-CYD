// CuantoFalta ESP32-CYD: prueba de concepto.
// WiFi -> ETA de buses Red directo desde red.cl -> pantalla TFT.
// Sin guardado de configuración: todo viene de platformio.ini (build_flags).
//
// Flujo de la consulta (el mismo que usa la web "Cuándo llega" de red.cl):
//   1) GET página del paradero -> se busca en streaming:  $jwt = '<base64>'
//   2) base64 -> JWT (dura ~1 h; se reutiliza 45 min)
//   3) GET /predictorPlus/prediccion?t=<jwt>&codsimt=<paradero> -> JSON (~2 KB)
//
// El endpoint no está documentado: puede cambiar sin aviso.

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include "mbedtls/base64.h"

#ifndef WIFI_SSID
#error "Define WIFI_SSID en platformio.ini"
#endif

static const char*    HOST        = "www.red.cl";
static const uint32_t POLL_MS     = (uint32_t)POLL_SECONDS * 1000UL;
static const uint32_t TOKEN_TTL   = 45UL * 60 * 1000;
static const int      MAX_ROWS    = 5;

TFT_eSPI tft;

String   g_jwt;
uint32_t g_jwtAt   = 0;
uint32_t g_lastOk  = 0;     // millis() de la última consulta exitosa (0 = nunca)

// ---- Pantalla ---------------------------------------------------------------
static const int W = 320, H = 240;       // rotación 1 (horizontal)
static const int STATUS_Y = H - 20;

static void statusLine(const String& msg, uint16_t color) {
  tft.fillRect(0, STATUS_Y, W, 20, TFT_BLACK);
  tft.setTextColor(color, TFT_BLACK);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(msg, 4, STATUS_Y + 10, 2);
}

static void splash(const String& l1, const String& l2 = "") {
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(l1, W / 2, H / 2 - 12, 4);
  if (l2.length()) tft.drawString(l2, W / 2, H / 2 + 18, 2);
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
static bool fetchToken(String& jwtOut) {
  WiFiClientSecure c;
  if (!openGet(c, String("/planifica-tu-viaje/cuando-llega/?codsimt=") + STOP_CODE)) return false;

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
static bool fetchPrediction(const String& jwt, JsonDocument& doc) {
  WiFiClientSecure c;
  if (!openGet(c, String("/predictorPlus/prediccion?t=") + jwt + "&codsimt=" + STOP_CODE)) return false;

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
  const char* srv = s["servicio"] | "";
  if (BUS_SERVICE[0] && strcmp(srv, BUS_SERVICE) != 0) return;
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
  tft.drawString(String(STOP_CODE) + "  " + (doc["horaprediccion"] | ""), 4, 2, 4);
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
    tft.drawString(String("Sin servicio ") + BUS_SERVICE, W / 2, H / 2, 4);
  }
}

// ---- Un ciclo de consulta ----------------------------------------------------
static bool update() {
  bool fresh = false;
  if (g_jwt.isEmpty() || millis() - g_jwtAt > TOKEN_TTL) {
    if (!fetchToken(g_jwt)) { Serial.println("No se pudo obtener el token"); return false; }
    g_jwtAt = millis();
    fresh = true;
  }
  JsonDocument doc;
  if (!fetchPrediction(g_jwt, doc)) {
    if (fresh) return false;                 // el token era nuevo: error real
    g_jwt = "";                              // token vencido o rechazado: reintentar con uno nuevo
    return update();
  }
  drawPrediction(doc);
  g_lastOk = millis();
  return true;
}

static void connectWifi() {
  splash("Conectando WiFi", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(300); Serial.print('.'); }
  Serial.println();
}

void setup() {
  Serial.begin(115200);
#ifdef TFT_BL
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);
#endif
  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  connectWifi();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("WiFi OK %s\n", WiFi.localIP().toString().c_str());
    splash("Consultando...", String("paradero ") + STOP_CODE);
  }
}

void loop() {
  static uint32_t lastTry = 0;
  static bool first = true;

  if (WiFi.status() != WL_CONNECTED) {
    statusLine("Sin WiFi, reintentando...", TFT_RED);
    WiFi.reconnect();
    delay(3000);
    return;
  }

  if (first || millis() - lastTry >= POLL_MS) {
    first = false;
    lastTry = millis();
    statusLine("Actualizando...", TFT_YELLOW);
    if (!update()) {
      if (g_lastOk == 0) splash("Error de consulta", "reintentando");
    }
  }

  // Línea de estado: antigüedad del último dato bueno
  if (g_lastOk) {
    uint32_t age = (millis() - g_lastOk) / 1000;
    bool stale = age > (uint32_t)POLL_SECONDS * 2;
    statusLine(String(stale ? "SIN DATOS NUEVOS, hace " : "Actualizado hace ") + age + " s",
               stale ? TFT_RED : TFT_DARKGREY);
  }
  delay(1000);
}
