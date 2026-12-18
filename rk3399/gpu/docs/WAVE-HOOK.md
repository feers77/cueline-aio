# RE: cómo dibuja la onda el firmware RX3 (rbp-pi) — F1

Fuente: Ghidra headless sobre `rbp-pi-bin` (no stripped, non-PIE, vaddr = dirección viva)
+ `tools/xref.py`. **Todo lo de acá es estático; cada dirección debe confirmarse en vivo
(`tools/wv-peek.py`) antes de usarse** (regla: literal en binario + valor vivo coherente).

## Corrección a los docs anteriores
`ui_Counter_FillWaveBuff*` (@0x287030/0x287274/0x287694) **no** es la onda scrolleante: dibuja el
**overview** 512×74 (ventana `s_ct_wave_windowid`, puntos de `stUiWaveWk_*`). La premisa "el costo
de frame vive en FillWaveBuff" (08-FPSBOOST-LEARNING) nunca se midió. La onda scrolleante es otra ruta.

## Loop de frame
`gui_task` @0xd3aa0 → `ui_com_draw(dt)` @0x18e75c por frame:
1. Si hay track nuevo (`Ui_ExWaveRenewFlgCheck(deck)`): convierte la onda entera del track a columnas
   "display-ready" (una vez por load, no por frame).
2. `NS_HMIManager_OuterDispath` / `NS_EventManager_Timer_Elapse_Dispatch(dt)` / `On_NS_MessageQueue()`
   → árbol de widgets → **`ui_PLAYMODE_Set` @0x24fb80** (la onda) + resto de la pantalla.
3. `DS_GR_UpdateScreen(0)` @0x1a2a34 (composición DirectFB + flip → fbshim).

## Datos por track (se llenan una vez al cargar)
150 columnas/s, máx 540000 columnas (60 min) por deck.

| símbolo | dirección | layout |
|---|---|---|
| `ui_PlayModeWaveData` | 0x05902198 + deck*0x2ee1c | +0 `ncols` u32 · +4 grid offset s16 · +0x10.. lista de beats (pos_ms u32, tipo u32)×≤24000 · +0x2ee10 →CueData · +0x2ee14 →BeatData · +0x2ee18 →DispData |
| `ui_WaveDispData` | 0x0449ff08 + deck*8640000 | 16 B/col: `[0]`h banda0, `[1]`h banda1, `[2]`h banda2, `[4]`color0, `[8]`color1, `[0xc]`color2 (u32 con RGB565) |
| `ui_WaveBeatData` | 0x057fa6d8 + deck*540000 | 1 B/col: tipo de beat (0 = nada); col = (ms+gridoffset)*150/1000 |
| `ui_WaveCueData` | 0x03425308 + deck*8640000 | 16 B/col; `[0xc]` flags: `&0xa` → fondo 0x6160 (loop), `&4` → fondo 0x3186 |

Modo 3BAND (PWV7, 6 B/col): h = byte_impar × 0.625; color = tabla[byte_par] (`uiPlaymode3BandWaveColor`
@0x4422f8 = 0x0000, 0xFFFF, 0xFD20, 0x02BC…). RGB (u16/col): h = ((v&0x3fff)>>9)×2.5, color de bits.
BLUE (1 B/col): h = (b>>3)×2.5, color = tabla[b&7].

## Estado por frame
- **Posición**: `ui_PlayTrackTime` @0x0551ab08 + deck*0x10 + **0x0c** = u32 **ms** (+0x08 = otro tiempo,
  mismo trato). ⇒ resuelve PENDIENTES P2.15 (posición sin OCR). `pos_cols = ms × 0.15`.
- **Zoom**: `ui_PlayGroup` @0x032b2a88 + deck*0xdc + 0xc0 = u32; `scale = v/100.0` (columnas por pixel).
  `+0x68` = modo (3 = caso especial de clamp).
- `st_ui_playmode_wave_data` @0x02498c88, por deck stride 0x20: +0x04 →→ncols · +0x0c pos_px
  (= pos_cols/scale) · +0x10 fin_px · +0x18 scale (float) · +0x1c flag. Global: +0x40 = puntero al
  buffer bloqueado de la ventana · +0xbc = id ventana onda · +0xc0 = id ventana "caution".

## El draw por frame (`ui_PLAYMODE_Set`)
Ventana DS_GR **892×444 RGB565** en fb (190, 47): deck0 filas 0..221 (centro 110), deck1 222..443
(centro 332). Media altura máx 88 px. Cada frame:
1. `DS_GR_LockWindow` → **`memset(buf, 0, 792096)`** (todo negro).
2. Por deck, por pixel x en [x0,x1) (hasta 892): `col = scale×(x + pos_px − X_PLAYHEAD)`,
   `colEnd = scale×(x+1+…)`;
   - `ui_PlayMode_Wave_SetUpData3Band` @0x24af48 (o `…RGB` @0x24d2f0 / `…Blue` @0x24d72c): si
     1<scale≤32 toma el **máximo** (por suma de 3 alturas) sobre [col,colEnd); apila banda0, banda1,
     banda2 desde el centro hacia arriba (clamp 88); con flags de CueData rellena el resto de la
     columna con 0x6160 / 0x3186.
   - `ui_PlayMode_Wave_SetUpHalfBeatData` @0x24b72c: ticks de beat (0xF800 rojo / 0xCE59 gris / 0x2C3A).
   - `ui_PlayMode_Wave_SetCueMarkData` @0x24e148: marcas de cue/hotcue.
3. Espejo: `memcpy` fila a fila mitad superior → inferior (110 filas × 1784 B por deck).
4. `ui_PlayMode_Wave_CopyCueBufferToWinBuffer(deck)`; `DS_GR_UnlockWindow`.

X_PLAYHEAD = 0x1bc+2 (446, centro) o 0xdc (220) según un flag de layout (`[x+0x1d8]`, sin resolver:
medir en vivo).

**Costo por frame**: ~1784 llamadas × (loop de máximo + ≤88 escrituras strided de 16 bit) + 792 KB
memset + 390 KB de espejo + composición DirectFB de 892×444. Candidato fuerte al ~29 fps: medir.

## Diseño del hook (método Cueline HWBAND) — implementado en `rx3-handoff/fw_wave.h`
Cuatro palabras parcheadas **sólo en la memoria del proceso vivo** (tabla `FWW_PATCH`; misma tabla en
`tools/wv-stub.py`). El código se niega a escribir si alguna palabra no es exactamente la stock o la
parcheada (otro build de firmware no se corrompe).

| sitio | addr | stock | parcheado |
|---|---|---|---|
| SetUpData3Band | 0x24af48 | e92d0ff0 (push) | e12fff1e (`bx lr`) |
| SetUpDataRGB | 0x24d2f0 | e92d4ff0 (push) | e12fff1e |
| SetUpDataBlue | 0x24d72c | e92d4ff0 (push) | e12fff1e |
| clear de la ventana | 0x24fed0 | e3a01000 (`mov r1,#0`) | e3a01008 (`mov r1,#8`) |

El 4º cambia el `memset` de la ventana de negro a **0x0808 = color clave (r8 g0 b66)**, un color que
nada más usa: así la clave identifica *exactamente* el fondo de la ventana de onda. Con negro como
clave, cualquier negro de un menú/browse que tape la ventana dejaría ver la onda a través.

Efecto: el firmware deja la ventana en color clave donde iba la onda y **sigue dibujando encima**
ticks de beat, marcas de cue, letras de hotcue y el resto de la pantalla. El shader `FS_FBW` pinta
nuestra onda sólo donde el fb muestra la clave ⇒ nada del firmware se puede tapar. Reversible en
caliente (gate `/root/pdj/rx3-gpu-on`); al salir o perder el gate el presenter restaura las 4 palabras.

**Datos al presenter**: sin IPC nuevo. El presenter (root, host) lee de `/proc/<pid>/mem` a
direcciones fijas: `ncols`, `DispData` (3 B útiles de cada 16) al detectar track nuevo (cambio de
ncols + hash de muestra), y por frame `pos_ms` + `scale` (8 bytes por deck).

**Coherencia**: beat ticks/cues siguen saliendo del fb del firmware (posición del frame del fw);
nuestra onda usa `pos_ms` leído en el mismo vblank. Si el fw llega a ~60 fps la diferencia es ≤1 px.
Paso siguiente (F5): dibujar grilla y cues nosotros (BeatData/CueData) y stubear también HalfBeat/CueMark.

## Pendiente de confirmar en vivo (F2, necesita placa)
1. `pos_ms` avanza con play y coincide con el tiempo en pantalla.
2. `scale` cambia con el zoom; valores típicos.
3. `ncols` = duración×150; `DispData[col]` no-cero con track cargado; modo activo (3BAND=6 B).
4. Posición real de la ventana en fb y X_PLAYHEAD (dump de panel con stub puesto: rect negro).
5. ms/frame de `ui_PLAYMODE_Set` antes/después del stub y fps de contenido resultante.
6. Que el rect negro no tenga otros negros "falsos" problemáticos (fondo de pantalla fuera de la onda
   no importa: la capa sólo se aplica dentro del rect).

## Verificado sin placa (2026-12-04)
- `tools/fww-test.c` renderiza `FS_FBW` off-screen (Mesa llvmpipe, GLES 3.2) con columnas sintéticas;
  `tools/fww-ref.py` modela el algoritmo CPU del firmware y compara dentro de la ventana:
  escala 0.5 / 1 / 2 / 8 → **100 % idéntico**; escala 3 → 95.8 % idéntico, 100 % dentro de la envolvente
  de celdas fijas; escala 32 → 99.96 % / 100 %. Píxeles no-clave (ticks, caja negra) y todo lo de fuera
  de la ventana: intactos. `glslangValidator` OK.
- La diferencia a escala no potencia de 2 es intencional: el máximo sobre varias columnas se resuelve
  una vez en celdas fijas de 2^L (mip por máximo), no en la ventana deslizante del firmware — eso es lo
  que hacía parpadear su onda a zoom ancho.
- Posición de la ventana (190,47) y playhead x=220 cuadran con los rects de producción
  (`RX3_WAVE_RECT=397,181,1123,230` / `397,459,…` con canvas = 160+1.25·x, 100+1.25·y) y con el
  "playhead fb0 410" medido antes.

## Procedimiento de prueba en placa (`tools/hw-try.sh`, no toca el árbol estable)
1. `wv-peek.py` y `wv-peek.py --watch 6` con track sonando → confirmar puntos 1-3 de arriba.
2. `hw-try.sh build` → `hw-try.sh on` → veredicto de panel + `kill -USR1` dump + fps en el log.
3. `hw-try.sh off` vuelve al look estable sin matar procesos; `hw-try.sh stock` vuelve al binario estable.
