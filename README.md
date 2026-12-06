# CuantoFalta-ESP32-CYD

Muestra en una ESP32-CYD (ESP32-2432S028, pantalla táctil) el tiempo estimado de llegada de buses del sistema Red (Santiago, Chile) a uno o más paraderos.

## Cómo funciona

El ESP32 consulta directamente el backend de "Cuándo llega" de red.cl, sin intermediario:

1. `GET https://www.red.cl/planifica-tu-viaje/cuando-llega/?codsimt=<paradero>`: se lee la página en streaming y se captura solo el token (`$jwt = '<base64>'`).
2. Se decodifica el base64 y se obtiene un JWT (dura aproximadamente 1 hora; se reutiliza 45 min).
3. `GET https://www.red.cl/predictorPlus/prediccion?t=<jwt>&codsimt=<paradero>` devuelve un JSON con los próximos 2 buses de cada recorrido (por ejemplo `"Entre 5 Y 9 min"` o `"Mas de 56 min"`).

> El endpoint no está documentado ni es oficial: puede cambiar sin aviso.

## Decisiones de diseño

- **Configuración (hasta 5 redes WiFi en orden de prioridad y hasta 5 paraderos, cada uno con su recorrido opcional):** en NVS. Se envía por USB desde una página web (Web Serial) como una línea JSON; al guardar, la placa se reinicia.
- **Selección de red WiFi:** la placa escanea, descarta las guardadas que no estén visibles y prueba el resto en orden de prioridad (máx. 10 s por red). Si ninguna guardada es visible (p. ej. redes ocultas), prueba todas en orden. Si no conecta a ninguna, espera 5 s y repite. Si se cae la red en uso, repite la selección completa; no vuelve a la preferida mientras la actual siga funcionando.
- **Versión del esquema de NVS (`schema_ver`, hoy 2):** al arrancar, el firmware migra la configuración si es de una versión anterior (las claves nuevas se escriben primero y `schema_ver` se sube al final, para tolerar cortes de energía). v1→v2: la red única `ssid`/`pass` pasa a la lista de redes (`nw`, `ws0..ws4`, `wp0..wp4`).
- **Flasheo desde la web:** [ESP Web Tools](https://esphome.github.io/esp-web-tools/). El manifiesto escribe solo bootloader, particiones, `boot_app0` y firmware, sin tocar la zona NVS: reflashear por USB conserva la configuración.
- **Actualizaciones:** por USB (página web o `pio run -t upload`) o por OTA (`pio run -e cyd_ota -t upload`). Ambas conservan el NVS, salvo que se borre toda la flash.
- **OTA sin contraseña:** aceptable para uso personal en red doméstica; cualquiera en la misma WiFi podría reflashear la placa.
- **Interacción:** un toque cambia al siguiente paradero. Mantener pulsado (portal de configuración táctil) queda pendiente.
- **Fallos:** si falla la consulta o el WiFi, se muestra el último ETA con su antigüedad (guardado en RAM).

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
{"wifis":[{"ssid":"Casa","pass":"clave"},{"ssid":"Celular","pass":""}],"stops":[{"code":"PA433","bus":"509"},{"code":"PC615","bus":""}]}
```

El formato antiguo, con una sola red en `"wifi":{"ssid":"..","pass":".."}`, también se acepta.

Salida: líneas que empiezan con `CFG:` seguidas de JSON (el resto del puerto serie son logs de depuración).

```
CFG:{"event":"ready","fw":"0.3","schema":2}      al arrancar
CFG:{"ok":true,"restart":true}                    configuración guardada; la placa se reinicia
CFG:{"ok":false,"error":"..."}                    configuración rechazada
```

Reglas: de 1 a 5 redes (SSID de 1 a 32 caracteres; clave de hasta 63); de 1 a 5 paraderos; código de paradero y recorrido solo con letras y números (recorrido vacío = todos).

## Página de flasheo y configuración

`docs/index.html` (más `docs/manifest.json`) se publica en GitHub Pages con el workflow `.github/workflows/pages.yml`, que compila el firmware y arma el sitio. Para habilitarlo:

1. En el repo: *Settings → Pages → Source = GitHub Actions*.
2. El workflow corre al hacer push a `main` (o manualmente con *Run workflow*).
3. Abre la página (`https://notoriousvcnt.github.io/CuantoFalta-ESP32-CYD/`) en **Chrome o Edge** (escritorio o Android), conecta la placa por USB, pulsa *Flashear firmware* y luego completa el formulario.

## Desarrollo local

```
pio run                    # compilar
pio run -t upload          # flashear por USB
pio device monitor         # ver logs
pio run -e cyd_ota -t upload   # actualizar por WiFi
```

Si la pantalla sale en blanco o con colores raros, ajusta el driver o agrega `-D TFT_INVERSION_ON` (ver comentarios en `platformio.ini`).

## Estado

Implementado (compila con PlatformIO, `espressif32@6.13.0`; RAM ≈15 %, flash ≈75 % de la partición de app):

- WiFi, consulta a Red y pantalla.
- Configuración en NVS con `schema_ver`, y protocolo serie con validación.
- Hasta 5 redes WiFi con prioridad y selección por escaneo (v0.3).
- Hasta 5 paraderos; cambio con un toque (usa solo la línea PENIRQ del táctil).
- OTA sin contraseña.
- Página de flasheo y configuración, y workflow de publicación.

**Probado en la placa (v0.2):** pantalla, WiFi, consulta real a Red, toque, configuración desde la web, flasheo con ESP Web Tools, OTA y publicación en GitHub Pages.

**v0.3 (varias redes WiFi):** probado en el computador (no en la placa): la migración v1→v2 del NVS (incluida una migración interrumpida y repetida) y el guardado/carga de 5 redes con un `Preferences` simulado, y la página web con un puerto serie simulado. **Falta probar en la placa:** la selección de red (escaneo, orden de prioridad, cambio de red al caerse una) y la actualización de una placa ya configurada con v0.2.

Pendiente: portal de configuración táctil (mantener pulsado), validación del certificado TLS (hoy `setInsecure`).
