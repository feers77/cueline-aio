# Porte a otras placas — rama `port/rk3399`

Estado: **preparado sin hardware**. Nada de esta rama está desplegado en el Orange Pi 4 Pro; ahí corre
`v1-gpu-stable` (rama `master`) y no se toca. Objetivo inmediato: PIPO X10R (RK3399, 4 GB, 64 GB,
pantalla 10.8" táctil 1920×1280). Después, otros mini-PC o tablets arm64.

## Qué depende de la placa (y dónde quedó)

Todo lo que antes estaba escrito a fuego para el A733 sale ahora de `rx3-handoff/rx3-board.sh`
(se puede ejecutar: imprime lo que decide). Prioridad: entorno → `/etc/rx3-board.conf` → perfil de
la placa → detección. En el Orange Pi da exactamente los valores de antes (comprobado ejecutándolo
ahí en modo lectura).

| qué | variable | Orange Pi 4 Pro (A733) | RK3399 (perfil, sin probar) |
|---|---|---|---|
| núcleos grandes: firmware + presenter | `RX3_CORES_BIG` | 6,7 | detectado por `cpu_capacity` (4,5) |
| resto: watchdog, daemons | `RX3_CORES_SMALL` | 0-5 | 0-3 |
| bridge FLX6 (tiempo real) | `RX3_CORES_BRIDGE` | 0,1 | 0,1 |
| tarjeta DRM y panel | `RX3_DRM_CARD`, `RX3_PANEL` | card0, 1200x1920 | detectado (panel interno primero) |
| giro del canvas | `RX3_ROTATE` | 90 | 0 si el panel es apaisado, 90 si es vertical |
| reloj GPU | `RX3_GPU_DEVFREQ`, `RX3_GPU_HZ` | `1800000.gpu`, 1008 MHz | nodo `*gpu*`/`*mali*`, 800 MHz |
| rodeo del driver | `RX3_GPU_MID_HZ` | 800 MHz (ver `gpu_clock()`) | 0 = petición directa |
| térmica | `RX3_GPU_HOT_C`, `RX3_GPU_COOL_HZ`, `RX3_GPU_TRIP_MC` | 100 °C, 800 MHz, trip a 105 °C | 85 °C, 600 MHz, no tocar trips |
| compositor G2D de respaldo | `RX3_HAS_G2D` | 1 | 0 |
| re-enumerar USB al arrancar | `RX3_USB_REBIND` | xhci + sunxi-ehci | vacío |
| touch | `RX3_TOUCH_MATCH`, `RX3_TOUCH_EVENT` | nombre "waveshare" | primer dispositivo táctil directo / multitáctil |
| ejes del touch | `RX3_TOUCH_SWAP/INVX/INVY` | 0 | a determinar con el dedo |
| Wi-Fi | `RX3_WIFI_IF` | wlan0 | primera interfaz con `wireless/` |

Código tocado en la rama: `gpu-present.c` (reloj/térmica por variables; colocación del canvas con
`make_layout()` — la misma función que usa el touch — en vez del giro de 90° a fuego: en el panel del
Orange Pi los vértices salen idénticos, diferencia 0 medida), `rx3-watchdog.sh`, `rx3-bringup.sh`,
`tools/hw-try.sh`, `tools/gpu-install.sh`, `tools/bridge-wait.sh`, `rx3-hotplugd.py` (corte de
alimentación de la FLX6 sin el interruptor `ehci_enable` de sunxi), `touch-bridge.c` (ejes).

## Qué NO depende de la placa
- El firmware (`rbp-pi`, ARM32 EABI5): corre nativo en cualquier arm64 con AArch32 en EL0 y
  `CONFIG_COMPAT` (RK3399 sí). **No instalar `qemu-user-binfmt`**: haría correr el player emulado.
- Direcciones de memoria del firmware, parches en memoria, capa de onda, shaders, medidor de fase.
- FLX6: bridge, handshake, luces, medidores, ganancia de master (`asoundrc-master-gain`).
- Layout touch, panel WI-FI, tutorial: todo en canvas 1920×1200.

## El día que llegue el PIPO X10R

0. **Sistema operativo — el riesgo mayor.** Hace falta un Linux arm64 cuyo device tree conozca el
   panel, el táctil y el Wi-Fi del X10R. No sé si existe uno público; un Armbian genérico RK3399
   puede arrancar por HDMI y sin táctil. Si la máquina trae Android o Windows-on-ARM, lo primero es
   ver qué se puede arrancar. Sin panel + táctil funcionando en Linux no hay porte.
1. `sudo sh tools/board-probe.sh > probe.txt 2>&1` (sólo lee). Mandarme `probe.txt`: con eso se
   cierran panel, giro, GPU, núcleos, táctil y USB. Referencia del Orange Pi: misma salida en
   `docs/probe-opi4pro.txt`.
2. Paquetes: los que el probe marque `MISSING` (`gcc-arm-linux-gnueabi libc6-dev-armel-cross
   libegl-dev libgles-dev libgbm-dev libdrm-dev libfreetype-dev network-manager fonts-dejavu-core`).
3. Árbol único en `/opt/rx3/gpu` (este repo). En esta placa no hay "árbol estable" aparte: los
   servicios deben arrancar con `RX3_HOME=/opt/rx3/gpu/rx3-handoff` y `RX3_GPU_HOME` igual.
4. Rootfs del firmware en `/root/rx3-rootfs`: `prepare-firmware.py`, `extract_cramfs.py`,
   `build-rootfs.sh` (la llave se pasa por ruta, nunca se imprime), luego `tools/rootfs-devfix.sh`.
5. Compilar: `build-shim.sh` (shims ARM32), `tools/hw-try.sh build` (presenter, touch-bridge,
   wifi-helper, nativos).
6. Revisar `sh rx3-handoff/rx3-board.sh`; lo que no cuadre va a `/etc/rx3-board.conf`.
7. Primer arranque **por piezas y a mano**, no por servicio: firmware → presenter (`hw-try.sh on`)
   → touch-bridge → bridge de la FLX6. Recién con todo bien: `rx3-deck.service` + watchdog.
8. Medir antes de opinar: línea `fps` del presenter, `scroll late=`, temperatura.

## Riesgos conocidos del RK3399
1. **GPU Mali-T860 MP4**: no sé si el shader de onda llega a la tasa del panel. En el A733 necesitó
   1008 MHz con ~2 ms de margen. Palancas si no llega, de menor a mayor pérdida: `RX3_FWW_AA=0`
   (un fetch menos), `RX3_FWW_LIN=0`, bajar el modo del panel a 50/48 Hz si lo ofrece.
2. **Driver**: Panfrost (Mesa) da GLES 3.1 en T860 y es lo esperado en un kernel mainline; con el
   blob `libmali` el camino GBM/KMS puede diferir. El shader usa `highp` en fragmentos y
   `texelFetch`; las notas "sin else-if encadenados" son por PowerVR y no molestan.
3. **Panel 1920×1280**: el canvas es 1920×1200 ⇒ escala 1:1 con franjas negras de 40 px (arriba y
   abajo si es apaisado). La escala 1.25 del fb del player se mantiene, así que las constantes del
   muestreo por área del shader (`half_w = 0.4`) siguen valiendo. Si otro panel obliga a escalar,
   esa constante pasa a ser `0.5 / (1.25 × escala)`.
4. **Táctil**: controlador y orientación desconocidos ⇒ `RX3_TOUCH_SWAP/INVX/INVY`.
5. **Refresco**: el reloj de scroll mide la tasa real; 60 Hz en vez de 57.7 no debería importar.
6. **FLX6 colgada**: aquí se recupera cortando el host USB con un interruptor propio de sunxi. En
   RK3399 el daemon prueba apagar el puerto del hub y, si no, re-enlazar el controlador; ninguno
   está probado y puede que no corten la alimentación. Peor caso: desenchufar a mano.
7. **Térmica**: el perfil no toca los trips del kernel; con carcasa cerrada puede frenar la GPU.
8. Redondeo del táctil: el cálculo pasó de enteros a coma flotante (≤1 px de diferencia). Se verá
   en el Orange Pi sólo si esta rama se fusiona.

## Otra placa arm64 más adelante
Añadir un `case` en `rx3-board.sh` sólo si la detección no basta (reloj de GPU con manías, G2D,
USB). Con el perfil `generic` el reloj de la GPU queda en manos del governor del kernel.

## Antes de fusionar esta rama en `master`
Probarla en el Orange Pi: debe comportarse igual. Hasta entonces `master` sigue siendo la versión
del Orange Pi.
