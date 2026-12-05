// CuantoFalta ESP32-CYD: ETA de buses Red directo desde el ESP32 (sin intermediario).
//
// Flujo (el mismo que usa la web "Cuándo llega" de red.cl):
//   1) GET página del paradero -> se busca en streaming:  $jwt = '<base64>'
//   2) base64 -> JWT
//   3) GET /predictorPlus/prediccion?t=<jwt>&codsimt=<paradero> -> JSON (~2 KB)
//
// Requisitos: core ESP32 de Arduino 2.x/3.x, librería ArduinoJson 7.
// NO probado en hardware: es un punto de partida.
//
// El endpoint no está documentado: puede cambiar sin aviso.

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include "mbedtls/base64.h"

// ---- Configuración ---------------------------------------------------------
const char* WIFI_SSID = "TU_WIFI";
const char* WIFI_PASS = "TU_CLAVE";
const char* HOST      = "www.red.cl";
const char* STOP      = "PA433";   // código del paradero
const char* SERVICE   = "509";     // recorrido a mostrar ("" = todos)

const uint32_t POLL_MS      = 30000;            // consulta cada 30 s
const uint32_t TOKEN_TTL_MS = 45UL * 60 * 1000; // el JWT dura ~1 h; se renueva antes

// ---- Estado ----------------------------------------------------------------
String   g_jwt;
uint32_t g_jwtAt = 0;

// ---- HTTP mínimo -----------------------------------------------------------
// HTTP/1.0 a propósito: el servidor no usa "chunked", así el cuerpo se lee tal cual.
static bool openGet(WiFiClientSecure& c, const String& path) {
  c.setInsecure();   // TODO: fijar el CA raíz con c.setCACert(...) para producción
  c.setTimeout(10);  // segundos
  if (!c.connect(HOST, 443)) return false;
  c.print(String("GET ") + path + " HTTP/1.0\r\nHost: " + HOST +
          "\r\nUser-Agent: Mozilla/5.0\r\nConnection: close\r\n\r\n");

  String status = c.readStringUntil('\n');
  if (!status.startsWith("HTTP/1.") || status.indexOf(" 200") < 0) return false;

  // saltar cabeceras
  while (c.connected()) {
    String h = c.readStringUntil('\n');
    if (h == "\r" || h.length() == 0) break;
  }
  return true;
}

// ---- Paso 1: obtener el JWT leyendo el HTML en streaming --------------------
// No se guarda la página (~95 KB): solo se captura lo que hay entre  $jwt = '  y  '
static bool fetchToken(String& jwtOut) {
  WiFiClientSecure c;
  if (!openGet(c, String("/planifica-tu-viaje/cuando-llega/?codsimt=") + STOP)) return false;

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
  jwtOut = String((char*)out);   // "xxxxx.yyyyy.zzzzz": solo caracteres seguros para URL
  return true;
}

// ---- Paso 2: consultar la predicción ----------------------------------------
static bool fetchPrediction(const String& jwt, JsonDocument& doc) {
  WiFiClientSecure c;
  if (!openGet(c, String("/predictorPlus/prediccion?t=") + jwt + "&codsimt=" + STOP)) return false;

  // Filtro: de ~2 KB solo se guarda lo necesario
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
  return !doc["nomett"].isNull();   // la web trata nomett==null como paradero inválido
}

// ---- "Entre 5 Y 9 min" / "Mas de 56 min" -> rango numérico ------------------
struct Eta { int lo = -1; int hi = -1; bool ok = false; };

static Eta parseEta(const char* s) {
  Eta e;
  if (!s || !*s) return e;
  int a = -1, b = -1;
  for (const char* p = s; *p;) {
    if (isdigit((unsigned char)*p)) {
      int v = atoi(p);
      if (a < 0) a = v; else b = v;
      while (isdigit((unsigned char)*p)) p++;
    } else p++;
  }
  if (a < 0) {                               // texto sin números (p. ej. "Llegando")
    if (strcasestr(s, "lleg")) { e.lo = e.hi = 0; e.ok = true; }
    return e;
  }
  if (strncasecmp(s, "Menos", 5) == 0)      { e.lo = 0; e.hi = a; }
  else if (strncasecmp(s, "Mas", 3) == 0)   { e.lo = a; e.hi = 999; }   // "Mas de N min"
  else                                      { e.lo = a; e.hi = (b >= 0) ? b : a; }
  e.ok = true;
  return e;
}

// ---- Mostrar (aquí iría TFT_eSPI / LVGL) ------------------------------------
static void show(JsonDocument& doc) {
  Serial.printf("\n%s  [%s]  %s\n", STOP, doc["nomett"].as<const char*>(),
                doc["horaprediccion"].as<const char*>());
  for (JsonObject s : doc["servicios"]["item"].as<JsonArray>()) {
    const char* srv = s["servicio"] | "";
    if (SERVICE[0] && strcmp(srv, SERVICE) != 0) continue;
    if (strcmp(s["codigorespuesta"] | "", "00") != 0) {   // 40 = inhabilitada, 10 = sin buses, etc.
      Serial.printf("  %-5s sin datos (cod %s)\n", srv, s["codigorespuesta"] | "?");
      continue;
    }
    Eta e1 = parseEta(s["horaprediccionbus1"] | "");
    Eta e2 = parseEta(s["horaprediccionbus2"] | "");
    Serial.printf("  %-5s -> %-14s bus1: %d-%d min (%s m)  bus2: %d-%d min\n",
                  srv, s["destino"] | "", e1.lo, e1.hi, s["distanciabus1"] | "?", e2.lo, e2.hi);
  }
}

// ---- Principal --------------------------------------------------------------
static bool update() {
  bool fresh = false;
  if (g_jwt.isEmpty() || millis() - g_jwtAt > TOKEN_TTL_MS) {
    if (!fetchToken(g_jwt)) { Serial.println("No se pudo obtener el token"); return false; }
    g_jwtAt = millis();
    fresh = true;
  }
  JsonDocument doc;
  if (!fetchPrediction(g_jwt, doc)) {
    if (fresh) return false;                 // ya era token nuevo: error real
    g_jwt = "";                              // token vencido/rechazado: reintentar con uno nuevo
    return update();
  }
  show(doc);
  return true;
}

void setup() {
  Serial.begin(115200);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print('.'); }
  Serial.printf("\nWiFi OK %s\n", WiFi.localIP().toString().c_str());
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) update();
  delay(POLL_MS);
}
