# CuantoFalta-ESP32-CYD: notas para sesiones de Claude

Firmware para una ESP32-CYD (ESP32-2432S028) que muestra en pantalla los tiempos de llegada de buses de la Red (Santiago). **Lee primero `README.md`**: tiene el diagrama de flujo, las decisiones de diseño, el protocolo serie y el estado (qué está probado y qué no).

## Cómo trabajar con el dueño del repo

- **Idioma:** español.
- **No escribas ni modifiques código sin confirmación explícita.** Para cambios de diseño: primero haz las dudas como preguntas, luego dibuja el diagrama de flujo actualizado (Mermaid) y espera su aprobación; solo después súbelo al README y recién ahí escribe el código.
- **No hagas commit, push ni PR sin que te lo pida.** Si pide un PR, es hacia `main`.
- **Sé honesto sobre lo que probaste:** distingue "compila", "probado en el computador" y "probado en la placa". Hoy casi todo lo de las v0.3 a v0.5 está sin probar en la placa.
- **No pongas credenciales** (WiFi, tokens) en el repo, ni las repitas en tus respuestas si aparecen en registros.

## Compilar, flashear y leer el serie

PlatformIO (`pip install platformio`; en Windows, `py -m pip install platformio` y `py -m platformio ...` si `pio` no está en el PATH).

```
pio run                        # compilar
pio device list                # ver el puerto
pio run -t upload              # flashear por USB
pio run -e cyd_ota -t upload   # flashear por WiFi (placa ya configurada, misma red)
```

- El monitor serie (`pio device monitor`, 115200) **no termina solo**: para capturar, usa un tiempo límite y guarda a un archivo (por ejemplo, un script de Python con `pyserial` que lea 60-90 s). Abrir el puerto reinicia la placa.
- El puerto es **exclusivo**: cierra la página web de configuración y cualquier otro monitor antes de flashear.
- No uses "Erase All Flash": borra la configuración de la placa (NVS).
- Los logs útiles empiezan con `ERR`, `OK`, `token OK` y `prediccion OK` (motivo del fallo, memoria libre y tiempos). Las líneas `CFG:{...}` son el protocolo con la página web.

## Cosas que no hay que romper

- **Configuración en NVS** con `schema_ver`. Si cambia el significado de una clave, hay que migrar en `migrate()`: escribir primero las claves nuevas y subir `ver` al final. Las claves viejas se borran después. Hoy `schema_ver` = 2.
- **Recorridos por paradero:** coincidencia exacta con el código del servicio (`506` no incluye `506v`); en NVS son texto separado por comas; sin recorridos se muestran todos.
- **Consulta a Red:** token JWT en el HTML de la página (`$jwt = '<base64>'`, se lee en streaming; no se guarda la página de ~96 KB) y luego `GET /predictorPlus/prediccion`. El endpoint no está documentado y puede cambiar. HTTP/1.0 a propósito (sin `chunked`).
- **Códigos de respuesta de Red:** `00` y `01` traen tiempos; `10` (sin buses) y `40` (parada inhabilitada) no.
- **Pantalla:** 4 filas de servicios (la 5.ª pisaba la línea de estado), indicador "+N mas".
- **Toque:** solo se lee la línea PENIRQ del táctil (no la posición): toque corto = siguiente paradero, pulsación de 2 s = portal de configuración.
- `docs/index.html` (página de flasheo y configuración por USB) y `src/portal_html.h` (portal de la placa) construyen el mismo JSON; si cambia el protocolo, actualiza ambos, `parseConfig()` y el README.
- Si cambia el diagrama, regenera `docs/flujo.png` (el README muestra la imagen y guarda la fuente Mermaid plegada).

## Pendiente

Validación del certificado TLS (hoy `setInsecure`; en pausa), y mostrar el motivo del `sin datos` y ordenar al final los servicios sin buses. Ver el README.
