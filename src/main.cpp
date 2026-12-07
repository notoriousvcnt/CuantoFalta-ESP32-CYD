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
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include "mbedtls/base64.h"
#include "portal_html.h"

#ifndef POLL_SECONDS
#define POLL_SECONDS 30
#endif

static const char*    FW_VERSION  = "0.5";
static const uint8_t  SCHEMA_VER  = 2;          // versión del esquema de NVS
static const int      MAX_STOPS   = 5;
static const int      MAX_WIFI    = 5;
static const int      MAX_ROUTES  = 5;          // recorridos por paradero
static const uint32_t WIFI_TRY_MS = 10000;      // máx. por red
static const uint32_t WIFI_RETRY_MS = 5000;     // espera entre rondas sin conexión
static const char*    HOST        = "www.red.cl";
static const uint32_t POLL_MS     = (uint32_t)POLL_SECONDS * 1000UL;
static const uint32_t TOKEN_TTL   = 45UL * 60 * 1000;
static const int      MAX_ROWS    = 4;          // filas de servicios en pantalla (la 5.ª pisaba la línea de estado)
static const int      TOUCH_IRQ   = 36;         // XPT2046 PENIRQ de la CYD (activo en bajo)

TFT_eSPI tft;

// ---- Configuración (NVS) ----------------------------------------------------
// Un paradero y sus recorridos (coincidencia exacta con el código del servicio).
// Sin recorridos (nb = 0) se muestran todos los servicios. En NVS se guardan como texto
// separado por comas ("509,506"): el valor de un solo recorrido de versiones anteriores
// es una lista de un elemento, así que no hace falta cambiar schema_ver.
struct Stop   { String code; String buses[MAX_ROUTES]; int nb = 0; };
struct Wifi   { String ssid; String pass; };
// Las redes WiFi van en orden de prioridad (la primera es la preferida).
struct Config { Wifi wifis[MAX_WIFI]; int nw = 0; Stop stops[MAX_STOPS]; int n = 0; };

Config g_cfg;
bool   g_configured = false;
int    g_cur = 0;                 // paradero que se muestra

enum LoadResult { LOAD_OK, LOAD_EMPTY, LOAD_NEWER };

static String joinRoutes(const Stop& s) {
  String r;
  for (int i = 0; i < s.nb; i++) { if (i) r += ","; r += s.buses[i]; }
  return r;
}

static void splitRoutes(const String& csv, Stop& s) {
  s.nb = 0;
  int start = 0, len = (int)csv.length();
  while (start <= len && s.nb < MAX_ROUTES) {
    int c = csv.indexOf(',', start);
    String part = (c < 0) ? csv.substring(start) : csv.substring(start, c);
    part.trim();
    if (part.length()) s.buses[s.nb++] = part;
    if (c < 0) break;
    start = c + 1;
  }
}

// Esquema de NVS (namespace "cf"):
//   v1: ver, ssid, pass, n, c0..c4, b0..b4
//   v2: ver, nw, ws0..ws4, wp0..wp4, n, c0..c4, b0..b4   (ssid/pass pasan a la lista de redes)
//       b0..b4 = recorridos separados por coma ("509,506"); vacío = todos
//
// Migraciones: se escriben primero las claves nuevas y "ver" se sube AL FINAL, así un corte
// de energía a mitad de camino vuelve a ejecutar la migración sin dañar nada. Las claves
// viejas se borran después de subir "ver" (si se corta antes, quedan sin usar).
static void migrate(Preferences& p, uint8_t from) {
  bool dropV1 = false;
  if (from < 2) {                              // v1 -> v2: una red única -> lista de redes
    String ssid = p.getString("ssid", "");
    String pass = p.getString("pass", "");
    p.putUChar("nw", ssid.isEmpty() ? 0 : 1);
    if (!ssid.isEmpty()) {
      p.putString("ws0", ssid);
      p.putString("wp0", pass);
    }
    dropV1 = true;
  }
  if (from < SCHEMA_VER) p.putUChar("ver", SCHEMA_VER);
  if (dropV1) { p.remove("ssid"); p.remove("pass"); }
}

static LoadResult loadConfig() {
  Preferences p;
  p.begin("cf", false);
  uint8_t ver = p.getUChar("ver", 0);
  if (ver == 0) { p.end(); return LOAD_EMPTY; }
  if (ver > SCHEMA_VER) { p.end(); return LOAD_NEWER; }   // configuración de un firmware más nuevo
  migrate(p, ver);

  g_cfg = Config();
  int nw = p.getUChar("nw", 0);
  if (nw > MAX_WIFI) nw = MAX_WIFI;
  int kept = 0;
  for (int i = 0; i < nw; i++) {
    String s = p.getString((String("ws") + i).c_str(), "");
    if (s.isEmpty()) continue;
    g_cfg.wifis[kept].ssid = s;
    g_cfg.wifis[kept].pass = p.getString((String("wp") + i).c_str(), "");
    kept++;
  }
  g_cfg.nw = kept;
  int n = p.getUChar("n", 0);
  if (n > MAX_STOPS) n = MAX_STOPS;
  for (int i = 0; i < n; i++) {
    g_cfg.stops[i].code = p.getString((String("c") + i).c_str(), "");
    splitRoutes(p.getString((String("b") + i).c_str(), ""), g_cfg.stops[i]);
    if (g_cfg.stops[i].code.isEmpty()) { n = i; break; }
  }
  g_cfg.n = n;
  p.end();
  return (g_cfg.nw == 0 || g_cfg.n == 0) ? LOAD_EMPTY : LOAD_OK;
}

static void saveConfig(const Config& c) {
  Preferences p;
  p.begin("cf", false);
  p.clear();
  p.putUChar("nw", c.nw);
  for (int i = 0; i < c.nw; i++) {
    p.putString((String("ws") + i).c_str(), c.wifis[i].ssid);
    p.putString((String("wp") + i).c_str(), c.wifis[i].pass);
  }
  p.putUChar("n", c.n);
  for (int i = 0; i < c.n; i++) {
    p.putString((String("c") + i).c_str(), c.stops[i].code);
    p.putString((String("b") + i).c_str(), joinRoutes(c.stops[i]));
  }
  p.putUChar("ver", SCHEMA_VER);    // siempre al final
  p.end();
}

// Solo letras y números; len entre minLen y maxLen.
static bool alnum(const char* s, size_t minLen, size_t maxLen) {
  size_t n = strlen(s);
  if (n < minLen || n > maxLen) return false;
  for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i])) return false;
  return true;
}

// Valida el JSON de configuración y lo vuelca en c. Devuelve nullptr si es válido o el motivo
// del error. Lo usan el puerto serie (USB) y el portal de la placa.
//   {"wifis":[{"ssid":"..","pass":".."}, ...],
//    "stops":[{"code":"PA433","buses":["509","506"]}, ...]}
// Formatos antiguos aceptados: "wifi":{...} en vez de "wifis", y "bus":"509" en vez de "buses".
static const char* parseConfig(JsonDocument& doc, Config& c) {
  c = Config();
  JsonArray wifis = doc["wifis"].as<JsonArray>();
  if (!wifis.isNull()) {
    if (wifis.size() < 1)             return "falta al menos una red WiFi";
    if ((int)wifis.size() > MAX_WIFI) return "maximo 5 redes WiFi";
    for (JsonObject w : wifis) {
      const char* ssid = w["ssid"] | "";
      const char* pass = w["pass"] | "";
      if (strlen(ssid) < 1 || strlen(ssid) > 32) return "ssid: 1 a 32 caracteres";
      if (strlen(pass) > 63)                     return "clave: maximo 63 caracteres";
      c.wifis[c.nw].ssid = ssid;
      c.wifis[c.nw].pass = pass;
      c.nw++;
    }
  } else {                                 // formato antiguo: una sola red en "wifi"
    const char* ssid = doc["wifi"]["ssid"] | "";
    const char* pass = doc["wifi"]["pass"] | "";
    if (strlen(ssid) < 1 || strlen(ssid) > 32) return "ssid: 1 a 32 caracteres";
    if (strlen(pass) > 63)                     return "clave: maximo 63 caracteres";
    c.wifis[0].ssid = ssid;
    c.wifis[0].pass = pass;
    c.nw = 1;
  }

  JsonArray stops = doc["stops"].as<JsonArray>();
  if (stops.isNull() || stops.size() < 1) return "falta al menos un paradero";
  if ((int)stops.size() > MAX_STOPS)      return "maximo 5 paraderos";
  for (JsonObject s : stops) {
    const char* code = s["code"] | "";
    if (!alnum(code, 2, 10)) return "codigo de paradero invalido";
    Stop& st = c.stops[c.n];
    st.code = code;
    st.nb = 0;
    JsonArray buses = s["buses"].as<JsonArray>();
    if (!buses.isNull()) {
      for (JsonVariant v : buses) {
        const char* b = v | "";
        if (!alnum(b, 1, 8)) return "recorrido invalido";
        bool dup = false;
        for (int k = 0; k < st.nb; k++) if (st.buses[k] == b) dup = true;
        if (dup) continue;                 // los repetidos se ignoran
        if (st.nb >= MAX_ROUTES) return "maximo 5 recorridos por paradero";
        st.buses[st.nb++] = b;
      }
    } else {                               // formato antiguo: un solo recorrido; vacío = todos
      const char* bus = s["bus"] | "";
      if (bus[0]) {
        if (!alnum(bus, 1, 8)) return "recorrido invalido";
        st.buses[st.nb++] = bus;
      }
    }
    c.n++;
  }
  return nullptr;
}

// ---- Protocolo serie con la página web --------------------------------------
// Entrada : una línea JSON.
//   {"cmd":"info"}
//   {"wifis":[{"ssid":"..","pass":".."}, ...],"stops":[{"code":"PA433","buses":["509","506"]}, ...]}
//   (ver parseConfig() para los formatos antiguos aún aceptados)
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

static void handleLine(const String& line) {
  JsonDocument doc;
  if (deserializeJson(doc, line)) { replyErr("JSON invalido"); return; }

  if (strcmp(doc["cmd"] | "", "info") == 0) {
    JsonDocument d;
    d["ok"] = true;
    d["fw"] = FW_VERSION;
    d["schema"] = SCHEMA_VER;
    d["configured"] = g_configured;
    d["networks"] = g_configured ? g_cfg.nw : 0;
    d["stops"] = g_configured ? g_cfg.n : 0;
    reply(d);
    return;
  }

  Config c;
  const char* err = parseConfig(doc, c);
  if (err) { replyErr(err); return; }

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

// ---- Diagnóstico de fallos -----------------------------------------------------
// g_err guarda el motivo corto del último fallo (se muestra en pantalla); el detalle, junto con
// la memoria libre y la señal WiFi, va por el puerto serie.
static String g_err;
static String g_stop;            // paradero en consulta (solo para el log)
static uint32_t g_lastReqAt = 0; // millis() de la petición anterior (solo para el log)

static bool fail(const String& why, const String& detail = "") {
  g_err = why;
  Serial.printf("ERR [%s] %s%s%s | heap libre %u, bloque max %u, RSSI %d\n", g_stop.c_str(), why.c_str(),
                detail.isEmpty() ? "" : " | ", detail.c_str(),
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), (int)WiFi.RSSI());
  return false;
}

// ---- HTTP mínimo ------------------------------------------------------------
// HTTP/1.0 a propósito: el servidor no usa "chunked", el cuerpo se lee tal cual.
static bool openGet(WiFiClientSecure& c, const String& path) {
  c.setInsecure();   // PoC: no valida el certificado
  c.setTimeout(10);  // segundos
  uint32_t t0 = millis();
  uint32_t sincePrev = g_lastReqAt ? (t0 - g_lastReqAt) : 0;  // log: segundos desde la petición anterior
  g_lastReqAt = t0;
  if (!c.connect(HOST, 443)) {
    char eb[100] = {0};
    int ec = c.lastError(eb, sizeof(eb));
    return fail("no conecta con red.cl", String("TLS ") + ec + " " + eb + ", " + (millis() - t0) + " ms, desde la peticion anterior " + sincePrev + " ms");
  }
  c.setTimeout(10);  // segundos; después de connect() para que llegue al socket (antes no se aplicaba y la lectura cortaba a 1 s)
  uint32_t tConn = millis() - t0;
  String req = String("GET ") + path + " HTTP/1.0\r\nHost: " + HOST +
               "\r\nUser-Agent: Mozilla/5.0\r\nConnection: close\r\n\r\n";
  size_t sent = c.print(req);

  uint32_t tRead = millis();
  String status = c.readStringUntil('\n');
  status.trim();
  if (status.isEmpty()) {
    char eb[100] = {0};
    int ec = c.lastError(eb, sizeof(eb));
    return fail("sin respuesta",
                String("conexion ") + tConn + " ms, lectura vacia tras " + (millis() - tRead) + " ms (limite 10000)" +
                ", enviado " + sent + "/" + req.length() + ", conectado " + (c.connected() ? "si" : "no") +
                ", TLS " + ec + " " + eb + ", desde la peticion anterior " + sincePrev + " ms");
  }
  if (!status.startsWith("HTTP/1.")) return fail("respuesta no HTTP", status);
  int code = status.substring(9, 12).toInt();
  if (code != 200) return fail(String("HTTP ") + code, status);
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
  uint32_t t0 = millis();
  if (!openGet(c, String("/planifica-tu-viaje/cuando-llega/?codsimt=") + stop)) return false;

  const char* key = "$jwt = '";
  const size_t klen = strlen(key);
  size_t k = 0, total = 0;
  bool inside = false, timedOut = false;
  String b64;
  uint32_t t1 = millis();

  while (c.connected() || c.available()) {
    if (millis() - t1 >= 20000) { timedOut = true; break; }
    if (!c.available()) { delay(1); continue; }
    char ch = (char)c.read();
    total++;
    if (!inside) {
      if (ch == key[k]) { if (++k == klen) inside = true; }
      else k = (ch == key[0]) ? 1 : 0;
    } else {
      if (ch == '\'') break;
      if (b64.length() < 600) b64 += ch;
    }
  }
  c.stop();
  if (b64.isEmpty())
    return fail(timedOut ? "token: tiempo agotado" : "token no encontrado",
                String("leidos ") + total + " bytes en " + (millis() - t1) + " ms");

  unsigned char out[512];
  size_t olen = 0;
  int rc = mbedtls_base64_decode(out, sizeof(out) - 1, &olen,
                                 (const unsigned char*)b64.c_str(), b64.length());
  if (rc != 0 || olen == 0) return fail("token invalido", String("base64 rc ") + rc);
  out[olen] = 0;
  jwtOut = String((char*)out);
  Serial.printf("token OK: %u bytes leidos, %lu ms en total\n", (unsigned)total, (unsigned long)(millis() - t0));
  return true;
}

// ---- Paso 2: predicción -----------------------------------------------------
static bool fetchPrediction(const String& jwt, const String& stop, JsonDocument& doc) {
  WiFiClientSecure c;
  uint32_t t0 = millis();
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
  if (err) return fail(String("JSON: ") + err.c_str(), String("tras ") + (millis() - t0) + " ms");
  if (doc["nomett"].isNull()) return fail("paradero invalido", stop);
  Serial.printf("prediccion OK: %lu ms\n", (unsigned long)(millis() - t0));
  return true;
}

// ---- Texto de Red -> texto en pantalla ----------------------------------------
// FMT-BEGIN
// Códigos de respuesta de Red CON tiempos: 00 = próximos 2 buses; 01 = un solo bus (el segundo
// viene vacío). Sin tiempos: 10 = no hay buses hacia el paradero; 40 = parada inhabilitada.
static bool hasEta(const char* code) { return strcmp(code, "00") == 0 || strcmp(code, "01") == 0; }

// "Entre 5 Y 9 min" -> "5-9 min"; "Mas de 56 min" -> ">56 min"; "En menos de 4 min" -> "<4 min"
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
  if (strcasestr(s, "menos de")) return String("<") + a + " min";                // "(En) menos de N min"
  if (strcasestr(s, "mas de") || strcasestr(s, "m\xC3\xA1s de")) return String(">") + a + " min";
  if (b >= 0) return String(a) + "-" + b + " min";
  return String(a) + " min";
}
// FMT-END

// ---- Elegir qué servicios mostrar -------------------------------------------
// MATCH-BEGIN
// Devuelve (en out, hasta maxOut) los servicios de la respuesta que coinciden con los
// recorridos del paradero: coincidencia EXACTA con el código ("506" no incluye "506v"; para
// verla se agrega "506v" como otro recorrido). El orden es el de los recorridos configurados
// y, dentro de cada uno, el de la respuesta. Sin recorridos configurados, todos.
// "item" puede venir como arreglo o, con un solo servicio, como objeto.
static int matchServices(JsonVariant items, const Stop& st, JsonObject* out, int maxOut) {
  JsonObject cand[24];
  int nc = 0;
  if (items.is<JsonArray>()) {
    for (JsonObject s : items.as<JsonArray>()) { if (nc < 24) cand[nc++] = s; }
  } else if (items.is<JsonObject>()) {
    cand[nc++] = items.as<JsonObject>();
  }

  int n = 0;
  if (st.nb == 0) {
    for (int i = 0; i < nc && n < maxOut; i++) out[n++] = cand[i];
    return n;
  }
  for (int r = 0; r < st.nb; r++) {
    for (int i = 0; i < nc && n < maxOut; i++) {
      const char* srv = cand[i]["servicio"] | "";
      if (st.buses[r] == srv) out[n++] = cand[i];
    }
  }
  return n;
}
// MATCH-END

// ---- Dibujar una consulta ---------------------------------------------------
static void drawService(JsonObject s, int row) {
  const char* srv = s["servicio"] | "";
  const int y = 44 + row * 38;
  tft.fillRect(0, y, W, 36, TFT_BLACK);

  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString(srv, 4, y + 10, 4);                         // recorrido
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(s["destino"] | "", 4, y + 28, 2);           // destino

  if (!hasEta(s["codigorespuesta"] | "")) {                  // 10 = sin buses, 40 = inhabilitada...
    tft.setTextColor(TFT_RED, TFT_BLACK);
    tft.setTextDatum(MR_DATUM);
    tft.drawString("sin datos", W - 4, y + 10, 2);
  } else {
    const char* e1 = s["horaprediccionbus1"] | "";
    const char* e2 = s["horaprediccionbus2"] | "";
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(formatEta(e1), W - 4, y + 10, 4);
    if (e2[0]) {                                              // con código 01 no hay segundo bus
      tft.setTextColor(TFT_CYAN, TFT_BLACK);
      tft.drawString(formatEta(e2), W - 4, y + 28, 2);
    }
    Serial.printf("%s -> %s: %s | %s\n", srv, s["destino"] | "", e1, e2);
  }
}

static void drawPrediction(JsonDocument& doc) {
  const Stop& st = g_cfg.stops[g_cur];
  tft.fillRect(0, 0, W, 40, TFT_BLACK);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(st.code + "  " + (doc["horaprediccion"] | ""), 4, 2, 4);
  if (g_cfg.n > 1) {                                          // indicador "2/3" para el toque
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft.drawString(String(g_cur + 1) + "/" + g_cfg.n, W - 4, 2, 4);
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(doc["nomett"] | "", 4, 26, 2);

  tft.fillRect(0, 40, W, STATUS_Y - 40, TFT_BLACK);
  JsonObject sel[24];
  int ns = matchServices(doc["servicios"]["item"], st, sel, 24);
  int shown = ns < MAX_ROWS ? ns : MAX_ROWS;
  for (int i = 0; i < shown; i++) drawService(sel[i], i);

  if (ns > MAX_ROWS) {                                        // "+N más" bajo la última fila
    tft.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(String("+") + (ns - MAX_ROWS) + " mas", W - 4, 207, 2);
  }
  if (ns == 0) {
    tft.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("Sin servicio", W / 2, H / 2 - 10, 4);
    tft.drawString(joinRoutes(st), W / 2, H / 2 + 16, 2);
  }
}

// ---- Un ciclo de consulta ----------------------------------------------------
static uint32_t g_lastOk = 0;     // millis() de la última consulta exitosa (0 = ninguna para este paradero)

static bool update() {
  const String stop = g_cfg.stops[g_cur].code;
  g_stop = stop;
  bool fresh = false;
  if (g_jwt.isEmpty() || millis() - g_jwtAt > TOKEN_TTL) {
    if (!fetchToken(stop, g_jwt)) return false;          // el motivo queda en g_err
    g_jwtAt = millis();
    fresh = true;
  }
  JsonDocument doc;
  if (!fetchPrediction(g_jwt, stop, doc)) {
    if (fresh) return false;                 // el token era nuevo: error real
    Serial.printf("token descartado (edad %lu s), pido uno nuevo\n", (unsigned long)((millis() - g_jwtAt) / 1000));
    g_jwt = "";                              // token vencido o rechazado: reintentar con uno nuevo
    return update();
  }
  drawPrediction(doc);
  g_lastOk = millis();
  g_err = "";
  Serial.printf("OK %s (heap libre %u, bloque max %u)\n", stop.c_str(),
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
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

// ---- Toque: solo se usa la línea PENIRQ del XPT2046 (no se lee la posición) ------
enum TouchEv { TOUCH_NONE, TOUCH_TAP, TOUCH_LONG };
static const uint32_t LONG_PRESS_MS = 2000;

// Llamar seguido. TAP: se suelta antes de 2 s (se informa al soltar). LONG: se informa una
// sola vez al cumplirse los 2 s con el dedo aún apoyado; al soltar no genera TAP.
static TouchEv touchEvent() {
  static bool down = false, longSent = false;
  static uint32_t t0 = 0, lastEnd = 0;
  bool now = digitalRead(TOUCH_IRQ) == LOW;
  if (now && !down) {
    if (millis() - lastEnd < 300) return TOUCH_NONE;           // antirrebote
    down = true; longSent = false; t0 = millis();
    return TOUCH_NONE;
  }
  if (now && down) {
    if (!longSent && millis() - t0 >= LONG_PRESS_MS) { longSent = true; return TOUCH_LONG; }
    return TOUCH_NONE;
  }
  if (!now && down) {
    down = false;
    lastEnd = millis();
    if (!longSent && lastEnd - t0 >= 40) return TOUCH_TAP;
  }
  return TOUCH_NONE;
}

static bool g_wantPortal = false;          // se pidió el portal (pulsación larga)

// ---- Portal de configuración en la placa -----------------------------------------
// Crea una red WiFi propia con clave aleatoria y sirve el formulario (portal_html.h).
// Termina con un reinicio: al guardar, con un toque o a los 5 min sin actividad.
static void runPortal() {
  char pw[9];
  snprintf(pw, sizeof(pw), "%08lu", (unsigned long)(esp_random() % 100000000UL));
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);
  WiFi.softAP("CuantoFalta-Config", pw);
  IPAddress ip = WiFi.softAPIP();
  Serial.printf("Portal: red CuantoFalta-Config, clave %s, http://%s\n", pw, ip.toString().c_str());

  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_ORANGE, TFT_BLACK);
  tft.drawString("Configuracion", W / 2, 22, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("1. Conecta el celular al WiFi:", W / 2, 62, 2);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString("CuantoFalta-Config", W / 2, 88, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("Clave:", W / 2, 122, 2);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString(pw, W / 2, 148, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("2. Abre en el navegador:", W / 2, 182, 2);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString(String("http://") + ip.toString(), W / 2, 206, 4);
  tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
  tft.drawString("Toca la pantalla para salir", W / 2, 232, 2);

  WebServer server(80);
  uint32_t lastAct = millis();
  bool saved = false;
  server.on("/", HTTP_GET, [&]() {
    lastAct = millis();
    server.send_P(200, "text/html; charset=utf-8", PORTAL_HTML);
  });
  server.on("/save", HTTP_POST, [&]() {
    lastAct = millis();
    JsonDocument doc, resp;
    Config c;
    const char* err = deserializeJson(doc, server.arg("plain")) ? "JSON invalido" : parseConfig(doc, c);
    String out;
    if (err) {
      resp["ok"] = false;
      resp["error"] = err;
      serializeJson(resp, out);
      server.send(400, "application/json", out);
      return;
    }
    saveConfig(c);
    server.send(200, "application/json", "{\"ok\":true}");
    saved = true;
  });
  server.onNotFound([&]() { server.send(404, "text/plain", "no encontrado"); });
  server.begin();

  while (true) {
    server.handleClient();
    pollSerial();                          // la configuración por USB también sigue funcionando
    if (saved) { delay(600); break; }
    if (touchEvent() == TOUCH_TAP) break;
    if (millis() - lastAct > 300000UL) break;
    delay(5);
  }
  server.stop();
  ESP.restart();
}

// Selección de red: escanea, filtra las guardadas que estén visibles y prueba cada una en
// orden de prioridad (máx. WIFI_TRY_MS por red). Si ninguna guardada es visible (p. ej.
// redes ocultas) prueba todas en orden. Devuelve true si conectó.
static bool connectBest() {
  const bool bigSplash = (g_lastOk == 0);    // si ya hay un ETA en pantalla, solo se usa la línea de estado
  if (bigSplash) splash("Buscando WiFi"); else statusLine("Buscando WiFi...", TFT_YELLOW);

  WiFi.disconnect();
  int found = WiFi.scanNetworks();           // bloqueante: unos segundos
  int list[MAX_WIFI];
  int cnt = 0;
  for (int i = 0; i < g_cfg.nw; i++) {
    for (int j = 0; j < found; j++) {
      if (WiFi.SSID(j) == g_cfg.wifis[i].ssid) { list[cnt++] = i; break; }
    }
  }
  WiFi.scanDelete();
  if (cnt == 0) {                            // ninguna visible: probar todas en orden
    for (int i = 0; i < g_cfg.nw; i++) list[cnt++] = i;
  }

  for (int k = 0; k < cnt; k++) {
    const Wifi& w = g_cfg.wifis[list[k]];
    if (bigSplash) splash("Conectando WiFi", w.ssid, String(k + 1) + " de " + cnt);
    else statusLine(String("Conectando a ") + w.ssid + "...", TFT_YELLOW);
    WiFi.begin(w.ssid.c_str(), w.pass.c_str());
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_TRY_MS) {
      delay(100);
      pollSerial();                          // sigue escuchando la configuración
      if (touchEvent() == TOUCH_LONG) {      // pulsación larga: abrir el portal
        g_wantPortal = true;
        WiFi.disconnect();
        return false;
      }
    }
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("WiFi OK (%s) %s\n", w.ssid.c_str(), WiFi.localIP().toString().c_str());
      return true;
    }
    WiFi.disconnect();
  }
  return false;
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

  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);                    // no escribir credenciales en la flash del WiFi
  WiFi.setAutoReconnect(false);              // la reconexión la maneja connectBest()

  LoadResult r = loadConfig();
  if (r == LOAD_OK) {
    g_configured = true;                     // la conexión se hace en loop()
  } else if (r == LOAD_NEWER) {
    splash("Config. de otro firmware", "Reconfigura desde la web", "(USB + Chrome o Edge)");
  } else {
    splash("Configura desde la web", "Conecta la placa por USB", "(Chrome o Edge)");
  }
}

void loop() {
  static uint32_t lastTry = 0, lastStatus = 0, nextWifiTry = 0;
  static bool wasConnected = false;

  pollSerial();                              // la configuración puede llegar en cualquier momento
  if (!g_configured) { delay(20); return; }

  TouchEv te = touchEvent();
  if (te == TOUCH_LONG) g_wantPortal = true;
  if (g_wantPortal) { g_wantPortal = false; runPortal(); }   // no vuelve: termina reiniciando

  bool force = false;

  if (WiFi.status() != WL_CONNECTED) {
    wasConnected = false;
    if (millis() < nextWifiTry) {            // entre rondas: se conserva el último ETA en pantalla
      if (g_lastOk && millis() - lastStatus >= 1000) {
        lastStatus = millis();
        statusLine(String("SIN WIFI, dato de hace ") + (millis() - g_lastOk) / 1000 + " s", TFT_RED);
      }
      delay(20);
      return;
    }
    if (!connectBest()) {
      nextWifiTry = millis() + WIFI_RETRY_MS;
      statusLine("Sin WiFi, reintentando...", TFT_RED);
      return;
    }
  }
  if (!wasConnected) { wasConnected = true; force = true; }   // recién conectado: consultar de inmediato
  if (!g_otaStarted) startOta();
  ArduinoOTA.handle();

  if (g_cfg.n > 1 && te == TOUCH_TAP) {      // toque corto: siguiente paradero
    g_cur = (g_cur + 1) % g_cfg.n;
    g_lastOk = 0;
    splash("Consultando...", g_cfg.stops[g_cur].code);
    force = true;
  }

  if (force || millis() - lastTry >= POLL_MS) {
    lastTry = millis();
    statusLine("Actualizando...", TFT_YELLOW);
    if (!update() && g_lastOk == 0)
      splash("Error de consulta", g_err, String("reintentando en ") + POLL_SECONDS + " s");
  }

  // Línea de estado: antigüedad del último dato bueno (1 vez por segundo)
  if (g_lastOk && millis() - lastStatus >= 1000) {
    lastStatus = millis();
    uint32_t age = (millis() - g_lastOk) / 1000;
    bool stale = age > (uint32_t)POLL_SECONDS * 2;
    String msg = String(stale ? "SIN DATOS, hace " : "Actualizado hace ") + age + " s";
    if (stale && !g_err.isEmpty()) msg += String(": ") + g_err;      // por qué falla la consulta
    statusLine(msg, stale ? TFT_RED : TFT_DARKGREY);
  }
  delay(20);
}
