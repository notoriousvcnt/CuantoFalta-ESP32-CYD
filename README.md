# CuantoFalta-ESP32-CYD

Muestra en una ESP32-CYD (ESP32-2432S028, pantalla táctil) el tiempo estimado de llegada de buses del sistema Red (Santiago, Chile) a uno o más paraderos.

## Cómo funciona

El ESP32 consulta directamente el backend de "Cuándo llega" de red.cl, sin intermediario:

1. `GET https://www.red.cl/planifica-tu-viaje/cuando-llega/?codsimt=<paradero>`: se lee la página en streaming y se captura solo el token (`$jwt = '<base64>'`).
2. Se decodifica el base64 y se obtiene un JWT (dura aproximadamente 1 hora; se reutiliza 45 min).
3. `GET https://www.red.cl/predictorPlus/prediccion?t=<jwt>&codsimt=<paradero>` devuelve un JSON con los próximos 2 buses de cada recorrido (por ejemplo `"Entre 5 Y 9 min"` o `"Mas de 56 min"`).

> El endpoint no está documentado ni es oficial: puede cambiar sin aviso.

## Decisiones de diseño

- **Configuración (WiFi, paraderos, recorridos):** en NVS, a través de un portal en la pantalla táctil. Se abre al primer arranque, o manteniendo pulsada la pantalla.
- **Versión del esquema de NVS (`schema_ver`):** al arrancar, el firmware migra la configuración si es de una versión anterior (las claves nuevas se escriben primero y `schema_ver` se sube al final, para tolerar cortes de energía).
- **Actualizaciones:** por USB o por OTA. Ambas conservan el NVS, salvo que se borre toda la flash.
- **OTA sin contraseña:** aceptable para uso personal en red doméstica; cualquiera en la misma WiFi podría reflashear la placa.
- **Interacción:** un toque cambia al siguiente paradero; mantener pulsado abre la configuración.
- **Fallos:** si falla la consulta o el WiFi, se muestra el último ETA con su antigüedad (guardado en RAM).

## Diagrama de flujo

![Diagrama de flujo del sistema](docs/flujo.png)

<details>
<summary>Fuente editable (Mermaid). Si se modifica, hay que regenerar <code>docs/flujo.png</code>.</summary>

```mermaid
flowchart TD
    subgraph WEB ["Página web (GitHub Pages, Chrome o Edge)"]
        W1[Usuario abre la página<br/>y conecta la placa por USB]
        W1 --> W2["Botón Flashear<br/>ESP Web Tools escribe el firmware"]
        W2 --> W3["Formulario: WiFi,<br/>paraderos y recorridos"]
        W3 --> W4["Enviar por serie una línea JSON<br/>wifi + lista de paraderos"]
        W4 --> W5{"¿Placa responde ok?"}
        W5 -- No --> W6[Mostrar el error<br/>y permitir corregir] --> W3
        W5 -- Sí --> W7[Mostrar: configuración guardada]
    end

    A([Encendido]) --> B[Leer configuración<br/>desde NVS]
    B --> S{"¿schema_ver<br/>coincide con<br/>la versión del firmware?"}
    S -- "No, menor" --> S1[Migrar en orden<br/>v1→v2, v2→v3...<br/>escribir claves nuevas<br/>y subir schema_ver al final]
    S1 --> C0
    S -- Sí --> C0{"¿Hay WiFi y al menos<br/>un paradero guardados?"}
    S -- "No, mayor" --> S2[Aviso: configuración de un<br/>firmware más nuevo<br/>→ reconfigurar] --> P

    C0 -- No --> P["Pantalla: 'Configura desde la web'<br/>escucha el puerto serie<br/>esperando el JSON"]
    P --> P1{"¿JSON válido?<br/>wifi y al menos un paradero"}
    P1 -- No --> P2[Responder error<br/>con el motivo] --> P
    P1 -- Sí --> P3[("Guardar en NVS<br/>con schema_ver actual")]
    P3 --> P4[Responder ok] --> D

    C0 -- Sí --> D[Conectar a WiFi]
    D --> D1{¿Conectó?}
    D1 -- No --> E["Pantalla: 'sin WiFi'<br/>+ último ETA con antigüedad"]
    E --> D
    D1 -- Sí --> F["Habilitar OTA por WiFi<br/>sin contraseña"]
    F --> G

    subgraph LOOP ["Ciclo principal, cada 30 s"]
        G{"¿Token JWT vigente?<br/>menos de 45 min"}
        G -- No --> H["GET página de Red<br/>leer en streaming hasta $jwt<br/>decodificar base64"]
        H --> H1{¿Token obtenido?}
        H1 -- No --> X
        H1 -- Sí --> I
        G -- Sí --> I["GET predictorPlus/prediccion<br/>t=JWT y codsimt=paradero actual<br/>filtrar JSON"]
        I --> J{¿Respuesta válida?}
        J -- "No, token no era nuevo" --> K[Descartar token] --> H
        J -- "No, token era nuevo" --> X
        J -- Sí --> L["Por cada recorrido elegido:<br/>codigorespuesta = 00?<br/>'Entre 5 Y 9 min' → rango<br/>'Mas de 56 min' → 56 o más"]
        L --> M[("Guardar último ETA<br/>y hora, en RAM")]
        M --> N[Dibujar ETA en pantalla]
    end

    X["Mostrar último ETA con aviso<br/>y antigüedad: 'hace N min'"] --> W
    N --> W["Esperar 30 s<br/>escuchando pantalla táctil<br/>y puerto serie"]
    W --> T{¿Evento?}
    T -- "Toque corto" --> U[Siguiente paradero] --> G
    T -- "JSON por serie desde la web" --> P1
    T -- "Mantener pulsado<br/>(portal táctil: pendiente)" --> V[Sin efecto por ahora]  --> G
    T -- "Sin evento" --> G

    OTA(["Llega actualización OTA<br/>en cualquier momento"]) -.-> R[Reinicio con firmware nuevo<br/>NVS se conserva] -.-> A
```

</details>

## Estado

Diseño aprobado. Hoy el repo contiene una **prueba de concepto mínima** (`src/main.cpp`): conecta a WiFi, consulta el ETA a Red y lo muestra en la pantalla. Aún no implementa toque, portal de configuración, NVS ni OTA.

### Probar la prueba de concepto

1. Edita en `platformio.ini` (sección `build_flags`): `WIFI_SSID`, `WIFI_PASS`, `STOP_CODE` (paradero), `BUS_SERVICE` (recorrido; `""` muestra todos) y `POLL_SECONDS`. No hagas commit con credenciales reales.
2. Conecta la placa por USB y ejecuta `pio run -t upload`; para ver los logs, `pio device monitor`.
3. Si la pantalla sale en blanco o con colores raros, ajusta el driver o agrega `-D TFT_INVERSION_ON` (ver comentarios en `platformio.ini`).

Compila con PlatformIO (`espressif32@6.13.0`); uso estimado: RAM 14 %, flash 70 % de la partición de app. **No se ha probado todavía en la placa.**
