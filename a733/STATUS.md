# RX3 GPU — v1 estable (tag `v1-gpu-stable`), cerrada el 2026-12-05 (último cierre de ese día: mezcla en luz lineal en todos los zooms, ZOOM 5, panel WI-FI, master +11 dB, medidores calibrados, recuperación de audio; primer cierre = `b082e2c`)

XDJ-RX3 (firmware v1.20) en Orange Pi 4 Pro (A733) con DDJ-FLX6: onda, grilla y medidor de fase
dibujados por GPU a la tasa del panel (57.7 fps), botones touch nuevos, control FLX6 completo.

Repo: `this repo` (git, tag `v1-gpu-stable`; `v1-gpu` = mismo commit). Placa: `/opt/rx3/gpu`, aparte del estable
`/opt/rx3/Rx3-flx4`, que **no se modifica**. Detalle del hook de onda: `docs/WAVE-HOOK.md`.

## Qué corre en la placa
| pieza | de dónde | cómo se activa |
|---|---|---|
| watchdog (confinado a núcleos 0-5) | `gpu/rx3-handoff/rx3-watchdog.sh` | drop-in systemd: `tools/gpu-install.sh enable` |
| presenter (GPU fija a 1008 MHz; red de seguridad a 100 °C) | `gpu/rx3-handoff/gpu-present` | lo lanza ese watchdog |
| capa de onda GPU | dentro del presenter | gate `/root/pdj/rx3-gpu-on` |
| touch-bridge | `gpu/rx3-handoff/touch-bridge` | lo lanza ese watchdog (misma tabla de botones que el dibujo) |
| bridge FLX6 (RT FIFO 20) | `gpu/rx3-handoff/controller-bridge.py` | watchdog / `rx3-hotplugd` |
| hotplug sticks + FLX6 | `gpu/rx3-handoff/rx3-hotplugd.py` | gate `/root/pdj/rx3-hotplugd-on` |
| firmware, shims, bring-up, presenter CPU de respaldo | estable | sin cambios |

Volver TODO al estable: `sh /opt/rx3/gpu/tools/gpu-install.sh disable`.
Sólo apagar la capa de onda: `rm /root/pdj/rx3-gpu-on`.
Desplegar un cambio: tar del árbol a `/tmp` + md5 (el WiFi trunca), extraer en `/opt/rx3/gpu`,
`tools/hw-try.sh build` y `tools/hw-try.sh on`; bridge en caliente: `tools/bridge-wait.sh takeover`.

## Onda (dentro de la ventana 892×444 del firmware)
- **Nosotros (GPU):** onda en los tres modos del firmware — 3BAND y BLUE por paleta de 8 entradas con el
  recolor Cueline aprobado, RGB ("3 color") con el color propio de cada columna —, fondos de loop,
  ticks de beat; scroll sub-píxel sobre un reloj suavizado, muestreo por área (sin destello blanco).
- **Firmware:** marcas de cue/hotcue y playhead, por encima (clave de color: nunca se tapan).
- 5 palabras parcheadas sólo en la memoria del proceso (`FWW_PATCH`), restauradas al salir o quitar el gate.
- Reloj de scroll en dos modos: DIRECTO (pausa, cue, carga, mano sobre el plato en modo vinyl — el bridge publica el toque en
  `/dev/shm/rx3-jog`; girar el aro es pitch bend y sigue en PREDICTIVO —, freno vinyl: sigue al firmware, entrando en 2-3 frames, sin retroceder) y PREDICTIVO (reproducción estable con el LED de PLAY fijo: avanza a la tasa
  medida y atraviesa los congelamientos del firmware).
- GPU: el reloj sólo se aplica reiniciando el governor (`gpu_clock()`); se re-afirma cada 2 s. A 800 MHz
  (placa caliente) el shader pasa a la variante de una columna para sostener 57.7 fps.
- `RX3_FWW_SUBPX=0`, `RX3_FWW_AA=0|1|2`, `RX3_FWW_NATIVE=1`, `RX3_GPU_FREQ=0` para comparar.

- Todos los zooms desde el 2026-12-05 (primero sólo los alejados; el zoom más cercano tenía el mismo defecto: 28 % → 1 % medido offscreen): programa de shader propio (`FWW_LIN`) que mezcla las dos
  columnas de cada píxel por cobertura en luz lineal; antes interpolaba alturas y los picos de 1 px
  parpadeaban al deslizarse (oscilación de luz medida offscreen 23 % → 1 % en 2x). Como rama del
  mismo shader costaba el frame (33 fps); como segundo programa, 57.7. `RX3_FWW_LIN=0` lo apaga.
- **ZOOM 5** (2026-12-05): un paso más cerca que el firmware (0.5 columnas por píxel, alturas
  interpoladas entre columnas). Mismo selector: en la pantalla de decks, un clic más a la derecha
  desde el zoom más cercano lo activa (`/dev/shm/rx3-zoom5`, lo levanta el bridge), el primer clic
  a la izquierda lo quita. El firmware no tiene ese paso (recalcula su zoom cada frame) ⇒ es sólo
  nuestro: el presenter divide el zoom por 2. Las marcas de cue/hot cue las sigue dibujando el
  firmware para SU zoom; el shader las muestra al doble de distancia del playhead (quedan el doble
  de anchas). Pendiente: dibujarlas nosotros (datos en `ui_WaveCueData`: palabra 0 = bits de marca,
  palabra 2 = color/letra; función `ui_PlayMode_Wave_SetCueMarkData` @0x24e148).
- Niveles de textura: onda con celda 2^L ≥ zoom/1.5; ticks de beat con nivel propio (2^L ≤ zoom) y
  búsqueda en todas las celdas del píxel ⇒ cada beat cae en su píxel exacto. Con SYNC el firmware estira
  un deck por la razón de tempo (zoom 102, 203…): antes ese deck caía en el nivel siguiente y sus líneas
  rojas quedaban hasta 1.5 px corridas y el grid más grueso que el del otro deck.

## Medido
- El firmware actualiza a ~56 fps con o sin su draw de onda; los "29 fps" eran el presenter a media tasa
  con la GPU en 400 MHz (governor). Mismo shader: 28.9 fps a 400 MHz, 57.7 a 1008.
- Carga de track: 0.2–0.5 s de LOAD a onda completa (8 min de audio), `tools/loadtime.py`.
- En uso normal, ventana de 2 min con track sonando: 3 frames tardíos, ≤1 congelamiento del firmware.
  **No compilar ni volcar frames en la placa mientras se evalúa fluidez: eso sí produce micro-cortes.**
- Presenter final: 57.7 fps planos a 1008 MHz, ~57 a 800 (1-2 frames tardíos cada pocos segundos),
  media tasa a 600. 3.0 ms CPU/frame. Línea `scroll late=… snaps=… fwstall=…` en el log cada 2 s.
- Temperatura GPU 80–88 °C sin ventilador; >88 °C baja a 800 MHz, <82 °C vuelve a 1008.

## Touch
Arriba: SOURCE · BROWSE · medidor de fase 4 beats (deck 1 naranja, deck 2 azul) · INFO · MENU.
Abajo: USB 1 · TAG LIST · PLAYLIST · CROSSFADER · SEARCH · SHORTCUT (tecla 0x210) · USB 2.
Lados: MASTER TEMPO, TEMPO RANGE, VINYL por deck (estado real del firmware). (4 BEAT LOOP retirado
el 2026-12-05 a pedido del operador, de touch y de DECK 3/4.)
**WI-FI** (abajo en la franja derecha, 2026-12-05): abre un panel sobre la pantalla del player para
elegir red, escribir la clave con teclado en pantalla, conectar, olvidar o desconectar. Habla con
Linux (NetworkManager vía `wifi-helper` + `nmcli`), no con el firmware; cada red queda guardada con
autoconexión y sin ahorro de energía. Botón verde con el nombre de la red, rojo "not connected".
Piezas: `wifi_panel.h` (layout, hit test, dibujo), estado compartido `/dev/shm/rx3-wifi`,
`wifi-helper.c` (lo lanza el watchdog). Sin probar aún: conectar a una red nueva desde el panel
(el escaneo y el estado sí). No soporta redes ocultas ni nombres no ASCII (se ven con `?`).
**TUTORIAL CUELINE** (abajo en la franja izquierda, 2026-12-05): guía en pantalla de "Cueline All in
One · 2 decks", sólo touch: 9 capítulos a la izquierda, ANTERIOR/SIGUIENTE abajo, CERRAR arriba,
ilustraciones (fase y grilla, mapa de botones, jog, medidor). Texto en español dentro de
`tutorial_panel.h` (tabla `TUT[]`); estado en `/dev/shm/rx3-tutorial`; comparte textura con el
panel WI-FI (uno abierto a la vez). Al cambiar un botón o una función, actualizar su capítulo.
USB STOP prendido sólo con el stick presente. Sin controladora: aviso rojo sobre el medidor; con la
controladora colgada (no acepta MIDI): aviso naranja "unplug and re-plug".

## FLX6
- CUE de auriculares (`9x 54`) es por canal del mixer, no por capa: su luz nunca se redirige; CH 3/4 se
  mantienen apagadas.
- **Ganancia de master +14 dB** (2026-12-05): el firmware deja su master digital muy abajo (su
  limitador no pasa de −14.6 dBFS; en un RX3 real la etapa analógica pone esa ganancia) y la FLX6
  recibe el flujo directo ⇒ sonaba ~14 dB más bajo que otras fuentes. `rx3-handoff/asoundrc-master-gain`
  se instala como `<rootfs>/root/.asoundrc` (`gpu-install.sh enable`; `disable` lo quita) y redefine
  sólo `rx3out` con ttable 5.0; auriculares sin cambio. Medido: tono −40 → −26.0 dBFS; con música
  medidor +8 dB ↔ pico −4.2 dBFS (techo ≈ −0.6). El firmware lo lee al abrir el audio (reinicio).
- **Perilla MASTER**: el bridge manda todo su recorrido al master del RX3, cuyo tope es 0 dB ⇒ FLX6
  al máximo (serigrafía "+5") = 0 dB del firmware; en su marca "0 dB" el firmware queda atenuado.
  Se probó +20 dB de ganancia: llegó a 0.0 dBFS y saturó con el medidor en +8; el operador pidió
  el nivel que no satura ⇒ +14 dB; más tarde pidió un poco menos (oía saturación aguas abajo, el flujo digital estaba limpio: pico −4.0 dBFS, 0 muestras recortadas) ⇒ **+11 dB** (ttable 3.55, techo −3.6 dBFS).
- Las posiciones de perillas/faders se guardan (`/dev/shm/rx3-knobs`) y se reenvían 8 s después de
  cada reinicio del firmware (arrancaba con su master por defecto, ~5 dB bajo, hasta tocar la perilla).
- **Medidores de canal calibrados** (2026-12-05, rampa `touch /dev/shm/rx3-vu-cal` con el operador
  tocando al encender cada LED): la FLX6 tiene 5 LEDs que prenden en valores 2, 46, 66, 86, 100.
  Mapa (`VU_MAP`), reespaciado donde vive la música: LED1 = −12 dB, LED2 = −6, LED3 = −1, LED4 = +3, LED5 = +7. Balística de medidor de picos: sube al instante, cae a 40 dB/s (el dato del firmware no tiene retraso medible: 39 cambios/s).
- Reiniciar el firmware deja a veces la FLX6 sin aceptar MIDI (cola llena >15 s): 2 de 3 reinicios
  el 2026-12-05. `rx3-hotplugd` la recupera solo cortando su USB (~40 s). Causa sin investigar.
- **Sin audio tras corte USB de la FLX6** (2026-12-05): el player seguía vivo con el handle de la
  tarjeta vieja y no registraba error ⇒ sin sonido hasta reiniciar. `rx3-hotplugd` ahora relanza el
  player si la tarjeta está presente y su flujo lleva 15 s "closed" (probado cortando el USB a mano).
- **Reloj GPU** (reescrito 2026-12-05): el driver del vendor no obedece sin más a devfreq. Tras
  algunos arranques el reloj real queda en 400 MHz (28.9 fps) aunque devfreq diga 1008, y pedir 1008
  de nuevo no hace nada. `gpu_clock()` alterna cada 2 s "frecuencia intermedia (800)" y "final
  (1008)" hasta que el reloj real coincide (leerlo en `/sys/kernel/debug/clk/clk_summary`, fila
  `gpu0`). **Nunca pedir 400 MHz**: deja al driver rechazando todo hasta reiniciar.
- Diagnóstico del jog: `touch /dev/shm/rx3-jog-debug` hace que el bridge registre en crudo lo que
  manda el jog (`jog-raw: …` en `bridge.log`). "En vinyl no hay scratch" (2026-12-05) fue JOG CUTTER
  apretado sin SHIFT: ~20 toques de plato sin un solo giro en el log.
- Luces desde la tabla de LEDs del firmware; BEAT FX ON/OFF (RELEASE FX = SHIFT): apagada sin efecto, fija con efecto activo (pedido del operador).
- DECK 3 / DECK 4: sin función propia; capas 3/4 = alias de 1/2 (luces a la capa activa). VIEW (`96 7A`) = TAG TRACK. Crossfader apagado (THRU) por defecto en cada arranque.
- Medidores de canal primero en el presupuesto de salida y con retención de 150 ms (1 de cada 10
  lecturas de nivel llega vacía). Luz FX = LED 48 del firmware (el 49 parpadea siempre).
- Jog: aguja de 72 LEDs, **una vuelta por compás** con el LED 1 en la línea roja del grid (pedido del
  operador: en pausa sobre una roja la aguja queda igual en ambos decks; decks en sync = mismo ángulo).
  Sin grid: 1.8 s/vuelta como el RX3. Hilo propio, 20 actualizaciones/s por deck, posición extrapolada
  sólo en play estable. + barrido de carga. No es LCD: artwork/BPM/texto del jog del RX3 no existen aquí.
- **VINYL en la FLX6 = SHIFT + JOG CUTTER** (nota 0x17, como está serigrafiado). JOG CUTTER solo (0x1C)
  activa un modo INTERNO de la controladora en que el plato envía `Bn 28` y el aro nada: sin giro. Por
  haberlo usado como VINYL, "en vinyl el jog no reaccionaba". Ahora 0x1C no se reenvía; su luz indica
  si ese modo está puesto (si el jog queda muerto, apagar JOG CUTTER).
- Salida MIDI: sólo mensajes completos, nunca bloqueante, cubo de fichas 400 B/s con ráfagas de 18 B;
  medidores (≤15/s por deck) y agujas primero. **La entrada MIDI de la FLX6 se cuelga si se le envía
  rápido**: colgó a 490 B/s (aguja a 40/s por deck) tras 4 min; estable horas a 150–430 B/s. Colgada:
  controles y audio siguen, luces/medidores/agujas mueren, aviso naranja en pantalla.
- **Recuperación automática**: `rx3-hotplugd` apaga y enciende el host USB de la FLX6
  (`…/4101000.ehci0-controller/ehci_enable` 0 → 5 s → 1), equivalente a sacar el cable (la FLX6 se
  alimenta del bus). Lo hace solo cuando hay bandera de cuelgue y **ningún deck está sonando** (corta
  el audio ~20 s y reinicia el firmware); máximo una vez cada 3 min. A mano: desenchufar el cable.
  Una FLX6 ya desbloqueada no responde a un segundo handshake: el bridge lo detecta y sigue.

## Arranque
`rx3-deck` (bring-up estable) lanza firmware + su bridge + su touch-bridge; nuestro watchdog (drop-in,
`CPUAffinity=0-5`) los reemplaza por los de este árbol en su primera vuelta, lanza el presenter de este
árbol y el daemon de hotplug. El relevo del bridge espera a que el inicial termine su handshake y lleve
20 s (hacerlo antes cuelga la FLX6). Probado con tres reinicios el 2026-12-04; en el tercero: GPU a
1008 MHz, 57.7 fps, MIDI drenando, stick montado, audio RUNNING, sin intervención.

## Pendiente / conocido
0. **Siguiente trabajo acordado**: cues, hot cues y loops dibujados por GPU (hoy los dibuja el
   firmware; en ZOOM 5 quedan el doble de anchos). Falta decidir el look con el operador.
0b. Sin probar a mano por mí: clic del selector para entrar/salir de ZOOM 5 (el operador lo dio por
   bueno), conexión a red nueva desde el panel WI-FI (el operador: "wifi funcionando ok").
1. **Onda a la izquierda del playhead tras cargar sobre un track ya sonado** (deck 1, ocasional, se va
   con PLAY): no reproducido en 21 cargas por script en deck 2 (con pausa, cue, loop activo). El
   presenter deja ahora una traza de 3 s en su log tras cada vuelta al inicio (`fw-wave: deck N
   position A -> B` + líneas `pos= est= playing= ncols= ready= zoom=`): leerla cuando vuelva a pasar.
2. **Refrigeración**: desde el 2026-12-05 la GPU queda FIJA a 1008 MHz (decisión del operador). La
   guarda del presenter es sólo red de seguridad (baja a 800 MHz a 100 °C, vuelve a 93; `RX3_GPU_HOT_C`)
   y el trip pasivo del kernel para la GPU se sube de 90 a 105 °C mientras corre el presenter (el
   crítico de 110 °C = apagado no se toca). Prueba de 8 min sin ventilador, dos decks sonando: meseta
   GPU 83–87 °C, CPU grande 85–89, CPU chica 85–91, DDR 81–86; ningún freno del kernel; 8 de 244
   muestras de 2 s con algún frame tardío. A 800 MHz el shader daba 51–56 fps: por eso no se baja.
   Las CPU rozan su trip pasivo de 90 °C ⇒ ventilador previsto antes de la caja definitiva.
3. **Congelamientos del firmware (`fwstall`)**: bisección completa el 2026-12-05 = 0 con todo lo del
   watchdog y el daemon; aparecen sólo cuando hay trabajo pesado en la placa (compilar, volcados de
   frame, ráfagas por SSH). En uso normal: 0-1 por cada 2 min.
4. **Tiempo de carga**: medido (`tools/loadtime.py`): 0.2-0.5 s de LOAD a onda completa para un track
   de 8 min. Nada que optimizar.
5. **Hotplug a mano**: sacar/poner stick, USB STOP, segundo stick.
6. Marcas de cue propias y overview en GPU (hoy del firmware).
7. Shim con vinyl desde el estado real: en el árbol, sin desplegar (el presenter ya publica el estado).
8. `first-boot.sh`/`DEPLOY-MINIMAL.sh` del estable no cubren una imagen limpia: paquetes
   (`libc6-dev-armel-cross libegl-dev libgles-dev libgbm-dev`), dueño root del handoff,
   `tools/rootfs-devfix.sh` para los dispositivos del chroot.

## Sesión 2026-12-05 noche / 12-06 — después de `v1-gpu-stable` (HEAD de `main`, sin tag nuevo)

Hecho y en la placa (md5 = repo):
- **SEARCH táctil por deck** (`<< SEARCH` / `SEARCH >>`, teclas 0x4120 / 0x411f, `NBUTTONS 23`). Operador: "search quedó ok".
- **Master base +9 dB** (ttable 2.82). Regla del operador: base +9, la perilla MASTER de la FLX6 suma hasta +5, total nunca sobre +14. Operador: "dbs ok".
- **BEAT FX**: la FLX6 manda ON/OFF como nota 47, 48 o 49 y LEVEL/DEPTH como CC 02, 04 o 06 (+0x20), en canal 4 o 5, según la posición de FX SELECT. Sólo se leía 47 y ch4/02 ⇒ botón y perilla muertos en 2 de 3 posiciones. Arreglado. Botón confirmado por el operador; perilla sin ver en log.
- Herramientas en el puente: `/dev/shm/rx3-midi-send` (líneas hex, MIDI crudo a la FLX6, una vez) y `/dev/shm/rx3-fxled-hold` (el puente deja quietas las luces de BEAT FX).

Pendiente, en orden:
1. **Luz de BEAT FX ON/OFF siempre prendida.** Medido con el operador mirando (control del puente en pausa):
   - Note-on 7F/00 en TODAS las notas de TODOS los canales (90-9F): no la mueve. Sí mueve MERGE FX 1-4 (canales 94/95), PLAY/CUE/pads.
   - Note-off real (84/85, todas las notas): no. CC 00/7F en B4/B5 (todos): no; mueve la luz del selector BEAT (1/4).
   - Sólo se apaga con el standby de la FLX6.
   - Firmware: luz id 48 deck 1 = estado 1 apagado, 2 prendido (alterna bien con el botón).
   Siguiente a probar: (a) ¿está prendida ANTES del handshake (`flx6_auth.py`)? Parar el puente, apagar/prender la FLX6 y mirar; si nace apagada, la prende algo que mandamos (handshake, keep-alive, medidores `B0/B1 02`, aguja `BB`): bisecar apagando cada emisor. (b) Si nace prendida: capturar qué manda rekordbox a la FLX6 (usbmon / Wireshark en un PC con rekordbox) al prender y apagar BEAT FX; probablemente SysEx `F0 00 40 05 ...`. (c) Probar CC en B6 y canales 0-3, y pitch-bend/aftertouch, que no se barrieron.
   El reenvío cada 2 s (`fx_reassert`) no arregló nada: quitarlo cuando se encuentre el mensaje real.
2. **Táctil con retardo en menús**: CPU 88-90 °C, kernel frenando (policy0 1612 de 1794 MHz, cooling_device6 = 1), presenter 57.7 fps sin late. Hipótesis: calor ⇒ `gui_task` lento. Ventilador en camino; reprobar con él antes de tocar código.
3. **Audio que "no vuelve" tras reiniciar el reproductor**: stream RUNNING, pero `/dev/shm/rx3-knobs` tenía faders de canal y EQ en 0. Hipótesis sin confirmar: se reenvían posiciones viejas tras un corte de la FLX6. Reproducir y decidir.
4. **Trampa del supervisor**: `rx3-hotplugd.py` decide si el puente vive con `pgrep -f '[c]ontroller-bridge'`; cualquier comando ajeno con ese texto (un ssh de espera) lo engaña y el puente no se relanza. Cambiar por PID guardado. Hasta entonces: en comandos remotos escribir `c[o]ntroller-bridge` y nunca `pkill -f`.
5. Onda mientras se mantiene SEARCH (el operador pidió revisarla, luego dio SEARCH por bueno): mirar `snaps/err` en `gpu-hw.log`.
6. Revisión de cierre no hecha: `deck-autotest.sh`, recorrido de los 23 botones táctiles, dos arranques en frío, corte/reconexión de FLX6, tag `v1.1-gpu-stable`.
7. USB: la FLX6 se cayó sola una vez (desconexión limpia, sin errores) y la placa se reinició al reconectarla ⇒ alimentación. Va directa a la placa (`5-1.4` = hub interno), no al hub externo.
