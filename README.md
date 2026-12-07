# CuantoFalta-ESP32-CYD

Muestra en una ESP32-CYD (ESP32-2432S028, pantalla táctil) el tiempo estimado de llegada de buses del sistema Red (Santiago, Chile) a uno o más paraderos.

## Cómo funciona

El ESP32 consulta directamente el backend de "Cuándo llega" de red.cl, sin intermediario:

1. `GET https://www.red.cl/planifica-tu-viaje/cuando-llega/?codsimt=<paradero>`: se lee la página en streaming y se captura solo el token (`$jwt = '<base64>'`).
2. Se decodifica el base64 y se obtiene un JWT (dura aproximadamente 1 hora; se reutiliza 45 min).
3. `GET https://www.red.cl/predictorPlus/prediccion?t=<jwt>&codsimt=<paradero>` devuelve un JSON con los próximos 2 buses de cada recorrido (por ejemplo `"Entre 5 Y 9 min"` o `"Mas de 56 min"`).

> El endpoint no está documentado ni es oficial: puede cambiar sin aviso.

## Decisiones de diseño

- **Configuración (hasta 5 redes WiFi en orden de prioridad y hasta 5 paraderos, cada uno con hasta 5 recorridos):** en NVS. Se envía por USB desde una página web (Web Serial) como una línea JSON, o desde el portal de la placa (ver abajo); al guardar, la placa se reinicia.
- **Recorridos por paradero:** coincidencia **exacta** con el código del servicio (`506` no incluye `506v`; si quieres ambas, agrega las dos). Se muestran en el orden configurado y, si un recorrido tiene dos sentidos, ambos. Sin recorridos, se muestran todos los servicios. En pantalla caben 4 filas; si hay más, aparece "+N mas". En NVS se guardan como texto separado por comas (`509,506`), compatible con el valor único de versiones anteriores.
- **Selección de red WiFi:** la placa escanea, descarta las guardadas que no estén visibles y prueba el resto en orden de prioridad (máx. 10 s por red). Si ninguna guardada es visible (p. ej. redes ocultas), prueba todas en orden. Si no conecta a ninguna, espera 5 s y repite. Si se cae la red en uso, repite la selección completa; no vuelve a la preferida mientras la actual siga funcionando.
- **Versión del esquema de NVS (`schema_ver`, hoy 2):** al arrancar, el firmware migra la configuración si es de una versión anterior (las claves nuevas se escriben primero y `schema_ver` se sube al final, para tolerar cortes de energía). v1→v2: la red única `ssid`/`pass` pasa a la lista de redes (`nw`, `ws0..ws4`, `wp0..wp4`).
- **Flasheo desde la web:** [ESP Web Tools](https://esphome.github.io/esp-web-tools/). El manifiesto escribe solo bootloader, particiones, `boot_app0` y firmware, sin tocar la zona NVS: reflashear por USB conserva la configuración.
- **Actualizaciones:** por USB (página web o `pio run -t upload`) o por OTA (`pio run -e cyd_ota -t upload`). Ambas conservan el NVS, salvo que se borre toda la flash.
- **OTA sin contraseña:** aceptable para uso personal en red doméstica; cualquiera en la misma WiFi podría reflashear la placa.
- **Interacción:** un toque corto cambia al siguiente paradero. Mantener pulsado 2 s abre el portal de configuración (también mientras la placa busca WiFi).
- **Portal de configuración en la placa:** crea la red WiFi `CuantoFalta-Config` con una clave aleatoria que se muestra en la pantalla, y sirve el formulario en `http://192.168.4.1`. Se cierra al guardar, con un toque, o a los 5 min sin actividad, y la placa se reinicia. El formulario no se rellena con los datos actuales.
- **Fallos:** si falla la consulta o el WiFi, se muestra el último ETA con su antigüedad (guardado en RAM). Sin ningún dato todavía, la pantalla muestra "Error de consulta" con el motivo (por ejemplo `HTTP 400`, `no conecta con red.cl`, `sin respuesta`, `token no encontrado`, `JSON: ...`); con un dato viejo, el motivo aparece en la línea de estado. Cada fallo se registra por serie con detalle, memoria libre y señal WiFi.
- **Tiempos de Red:** los códigos `00` (próximos 2 buses) y `01` (un solo bus; el segundo viene vacío y no se dibuja) traen tiempos. `10` (no hay buses hacia el paradero) y `40` (parada inhabilitada) se muestran como `sin datos`. Los textos se convierten así: `Entre 5 Y 9 min` → `5-9 min`, `Mas de 56 min` → `>56 min`, `En menos de 4 min` → `<4 min`.

## Diagrama de flujo

![Diagrama de flujo del sistema](docs/flujo.png)

<details>
<summary>Fuente editable (Mermaid). Si se modifica, hay que regenerar <code>docs/flujo.png</code>.</summary>

```mermaid
flowchart TD
    subgraph WEB ["Página web por USB (GitHub Pages, Chrome o Edge)"]
        W1[Usuario abre la página<br/>y conecta la placa por USB]
        W1 --> W2["Botón Flashear<br/>ESP Web Tools escribe el firmware"]
        W2 --> W3["Formulario: hasta 5 redes WiFi en orden<br/>de prioridad, paraderos y hasta 5<br/>recorridos por paradero"]
        W3 --> W4["Enviar por serie una línea JSON<br/>redes + paraderos con sus recorridos"]
        W4 --> W5{"¿Placa responde ok?"}
        W5 -- No --> W6[Mostrar el error<br/>y permitir corregir] --> W3
        W5 -- Sí --> W7[Mostrar: configuración guardada]
    end

    A([Encendido]) --> B[Leer configuración<br/>desde NVS]
    B --> S{"¿schema_ver<br/>coincide con<br/>la versión del firmware?"}
    S -- "No, menor" --> S1["Migrar en orden, escribiendo claves nuevas<br/>y subiendo schema_ver al final"]
    S1 --> C0
    S -- Sí --> C0{"¿Hay al menos una red WiFi<br/>y un paradero guardados?"}
    S -- "No, mayor" --> S2[Aviso: configuración de un<br/>firmware más nuevo<br/>→ reconfigurar] --> P

    C0 -- No --> P["Pantalla: 'Configura desde la web'<br/>escucha el puerto serie<br/>esperando el JSON"]
    P --> P1{"¿JSON válido?<br/>1 a 5 redes, 1 a 5 paraderos,<br/>hasta 5 recorridos por paradero"}
    P1 -- No --> P2[Responder error<br/>con el motivo] --> P
    P1 -- Sí --> P3[("Guardar en NVS<br/>con schema_ver actual")]
    P3 --> P4[Responder ok y reiniciar] --> A

    C0 -- Sí --> D0

    subgraph CONN ["Selección de red WiFi"]
        D0[Escanear redes visibles]
        D0 --> D1{"¿Alguna red guardada<br/>está visible?"}
        D1 -- Sí --> D2["Lista = guardadas visibles,<br/>en orden de prioridad"]
        D1 -- "No (podrían ser ocultas)" --> D2b["Lista = todas las guardadas,<br/>en orden de prioridad"]
        D2 --> D3
        D2b --> D3
        D3["Probar la siguiente red<br/>máx. 10 s"]
        D3 --> D4{¿Conectó?}
        D4 -- No --> D5{¿Quedan redes<br/>en la lista?}
        D5 -- Sí --> D3
        D5 -- No --> E["Pantalla: 'sin WiFi'<br/>+ último ETA con antigüedad<br/>esperar 5 s"]
        E --> D0
    end
    D3 -. "Mantener pulsado 2 s" .-> Q1
    E -. "Mantener pulsado 2 s" .-> Q1

    D4 -- Sí --> F["Habilitar OTA por WiFi<br/>sin contraseña"]
    F --> G

    subgraph LOOP ["Ciclo principal, cada 30 s"]
        G{"¿Token JWT vigente?<br/>menos de 45 min"}
        G -- No --> H["GET página de Red<br/>leer en streaming hasta $jwt<br/>decodificar base64"]
        H --> H1{"¿Token obtenido?"}
        H1 -- No --> X
        H1 -- Sí --> I
        G -- Sí --> I["GET predictorPlus/prediccion<br/>t=JWT y codsimt=paradero actual<br/>filtrar JSON"]
        I --> J{¿Respuesta válida?}
        J -- "No, token no era nuevo" --> K[Descartar token] --> H
        J -- "No, token era nuevo" --> X
        J -- Sí --> L["Para cada recorrido configurado del paradero:<br/>servicios con ese código exacto<br/>sin recorridos configurados = todos<br/>codigorespuesta = 00? ETA como rango<br/>mostrar hasta 4 filas y '+N más'"]
        L --> M[("Guardar último ETA<br/>y hora, en RAM")]
        M --> N[Dibujar ETA en pantalla]
    end

    X["Mostrar último ETA con aviso<br/>y antigüedad: 'hace N min'"] --> W
    N --> W["Esperar 30 s<br/>escuchando pantalla táctil,<br/>puerto serie y estado del WiFi"]
    W --> T{¿Evento?}
    T -- "Toque corto" --> U[Siguiente paradero] --> G
    T -- "JSON por serie desde la web" --> P1
    T -- "Se pierde el WiFi" --> D0
    T -- "Mantener pulsado 2 s" --> Q1
    T -- "Sin evento" --> G

    subgraph PORTAL ["Portal de configuración en la placa"]
        Q1["Crear red WiFi propia 'CuantoFalta-Config'<br/>con clave aleatoria<br/>Pantalla: nombre, clave y dirección 192.168.4.1"]
        Q1 --> Q2["Servir desde la placa el formulario:<br/>redes, paraderos y recorridos"]
        Q2 --> Q3{"¿Qué ocurre primero?"}
        Q3 -- "Toque en pantalla<br/>o 5 min sin actividad" --> Q6[Cerrar el portal y reiniciar]
        Q3 -- "Llega el formulario" --> Q4{"¿Válido?<br/>mismas reglas que por USB"}
        Q4 -- No --> Q5[Mostrar el error<br/>en la página] --> Q2
        Q4 -- Sí --> Q7[("Guardar en NVS")] --> Q8[Mostrar: guardado] --> Q6
    end
    Q6 --> A

    OTA(["Llega actualización OTA<br/>en cualquier momento"]) -.-> R[Reinicio con firmware nuevo<br/>NVS se conserva] -.-> A
```

</details>

## Protocolo serie (página web ↔ placa)

Entrada: una línea JSON terminada en `\n`, a 115200 baudios.

```json
{"cmd":"info"}
{"wifis":[{"ssid":"Casa","pass":"clave"},{"ssid":"Celular","pass":""}],"stops":[{"code":"PA433","buses":["509","506","506v"]},{"code":"PC615","buses":[]}]}
```

También se aceptan los formatos antiguos: una sola red en `"wifi":{"ssid":"..","pass":".."}` y un solo recorrido en `"bus":"509"` (vacío = todos). `"buses":[]` significa todos los servicios. Los recorridos repetidos se ignoran.

Salida: líneas que empiezan con `CFG:` seguidas de JSON (el resto del puerto serie son logs de depuración).

```
CFG:{"event":"ready","fw":"0.5","schema":2}      al arrancar
CFG:{"ok":true,"restart":true}                    configuración guardada; la placa se reinicia
CFG:{"ok":false,"error":"..."}                    configuración rechazada
```

Reglas: de 1 a 5 redes (SSID de 1 a 32 caracteres; clave de hasta 63); de 1 a 5 paraderos; hasta 5 recorridos por paradero; código de paradero (2 a 10) y recorridos (1 a 8) solo con letras y números.

## Página de flasheo y configuración

`docs/index.html` (más `docs/manifest.json`) se publica en GitHub Pages con el workflow `.github/workflows/pages.yml`, que compila el firmware y arma el sitio. Para habilitarlo:

1. En el repo: *Settings → Pages → Source = GitHub Actions*.
2. El workflow corre al hacer push a `main` (o manualmente con *Run workflow*).
3. Abre la página (<https://notoriousvcnt.github.io/CuantoFalta-ESP32-CYD/>) en **Chrome o Edge** (escritorio o Android), conecta la placa por USB, pulsa *Flashear firmware* y luego completa el formulario.

## Desarrollo local

```
pio run                    # compilar
pio run -t upload          # flashear por USB
pio device monitor         # ver logs
pio run -e cyd_ota -t upload   # actualizar por WiFi
```

Si la pantalla sale en blanco o con colores raros, ajusta el driver o agrega `-D TFT_INVERSION_ON` (ver comentarios en `platformio.ini`).

## Estado

Implementado (compila con PlatformIO, `espressif32@6.13.0`; RAM ≈16 %, flash ≈78 % de la partición de app; firmware 0.5):

- WiFi, consulta a Red y pantalla.
- Configuración en NVS con `schema_ver`, y protocolo serie con validación.
- Hasta 5 redes WiFi con prioridad y selección por escaneo.
- Hasta 5 paraderos, cada uno con hasta 5 recorridos (coincidencia exacta), visibles en la misma pantalla (4 filas y "+N mas").
- Cambio de paradero con un toque (usa solo la línea PENIRQ del táctil).
- Portal de configuración en la placa (mantener pulsado 2 s).
- Diagnóstico de fallos de consulta en pantalla y por serie; códigos `00` y `01` con tiempos y `En menos de N min` como `<N min` (v0.5).
- OTA sin contraseña.
- Página de flasheo y configuración, y workflow de publicación.

**Probado en la placa (v0.2):** pantalla, WiFi, consulta real a Red, toque, configuración desde la web, flasheo con ESP Web Tools, OTA y publicación en GitHub Pages.

**v0.3 a v0.5:** probados en el computador, no en la placa. Con un `Preferences` simulado y el código real extraído de `main.cpp`: migración v1→v2 del NVS, guardado/carga, validación de la configuración (formatos nuevo y antiguos, límites y errores) filtro de recorridos (exacto, orden, dos sentidos, `item` como objeto único) y formato de tiempos con respuestas reales de dos paraderos. Las páginas (USB y portal) se probaron en Chromium con un puerto serie y un servidor simulados, y el JSON del portal se pasó por el validador del firmware.
**Falta probar en la placa:** selección de red WiFi, portal de configuración (red propia, clave en pantalla, formulario desde un celular, pulsación larga de 2 s y su convivencia con el toque corto), varios recorridos en pantalla y la actualización de una placa ya configurada con una versión anterior.

Pendiente: validación del certificado TLS (hoy `setInsecure`; en pausa; requeriría fijar el CA raíz de `www.red.cl` y sincronizar la hora por NTP).
