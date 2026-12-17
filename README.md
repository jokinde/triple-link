# TRIPLE LINK

Director para tres **M-VAVE FM-1**: un Vibe secuenciador que dirige las tres
unidades por MIDI out con el esquema de canales **5/6, 7/8 y 11/12** (notas y
CC7/CC10 en el primer canal de cada pareja), sigue o lidera el transporte del
anfitrión (posición del DAW, reloj MIDI externo o sesión **Ableton Link**) y
dibuja los tres carriles en la pantalla 480×320 y en el stage 960×540.

Unas voces internas sencillas suenan con cada paso (y con las teclas) para que
el firmware suene solo en el Playground y en el plugin sin hardware detrás; el
motor FM de 8 voces llega en el siguiente bloque.

Participa en el **reto VIBE FM** de The Firmware Hub (cierre 27 dic 2026).
Licencia: **AGPL-3.0-or-later**. Construido con el VIBE FM SDK (Apache-2.0).

## Estado

**0.3.0 (bloque 3, el «extra VIBE»).** Sobre la 0.2.0 añade:

- **Pads 8×8 (Launchpad)**: en una rejilla 8×8 los pads son el
  instrumento entero — filas 0–5, los tres patrones (dos filas de 8 pasos
  por FM-1; tocar un paso lo conmuta y selecciona su pista); fila 6,
  play/stop, mutar A/B/C, mute A/B/C y reset; fila 7, seleccionar pista,
  solo A/B/C, arm de la seleccionada y guardar. Los LED de los 64 pads
  reflejan pasos, playhead (blanco) y estado de los controles. En los 16
  pads base nada cambia (conmutan los pasos de la pista seleccionada).
- **Stage 960×540 de directo**: carriles con canal y distintivos M/S/A,
  compás.pulso, estado de la sesión Link (LEAD/FOLLOW) y marco de la pista
  seleccionada; tocar un carril en el stage conmuta ese paso.
- **Link líder conmutable** (`link_lead`, activado por defecto): con él
  activo, PLAY/STOP/TEMPO también lideran la sesión Link; desactivado, se
  quedan en local. Las peticiones a la sesión solo salen de acciones del
  usuario, nunca por su cuenta.
- **Strum por audio-in** (`strum`, desactivado por defecto): un ataque en
  IN 1 toca la siguiente nota de un arpegio menor en el FM-1 seleccionado
  (con su voz interna); rasguea una guitarra y el FM-1 responde.

Verificado con `vibe-check` PASSED (stage: frame más lento 1,6 ms;
Storage: reinicio con su archivo de 79 bytes) y `wasmtest` + arnés del
bloque 3 (`block3test.mjs`, 15 comprobaciones): pads 8×8 (toggle en B
paso 6 → nota en CH7; playhead blanco recorriendo 14 pads; LED de mute),
Link líder (0 peticiones sin acción del usuario; PLAY pide play=1; el
encoder de tempo pide tempo; con `link_lead` apagado, STOP no pide nada),
stage tap (C paso 3 → CH11), strum (4 ataques → 4 notas del arpegio
60·63·67·72 en CH11; silencio y strum apagado → 0 notas) y regresión
completa de la 0.2.0 (notas CH5/7/11, persistencia, solo, arm, DAW).

**0.2.0 (bloque 2).** Secuenciador de 3 pistas × 16 pasos con reloj propio o
del anfitrión, swing, gate y densidad por pista; mezclador completo
(nivel/pan/mute/**solo**/**arm** por FM-1, parámetros `mix_*` del SDK 11);
**persistencia** de patrones y ajustes (`vibe_store_*` desde el flujo de
control + `VIBE_EV_SAVE` al guardar el proyecto del DAW; autoguardado
limitado tras cada edición); **Editor del DAW** con una tarjeta por grupo
(GLOBAL / TRACKS / MIXER), la curva del patrón seleccionado dibujable con el
ratón y botones MUTATE / RESET / SAVE; **mutaciones** en vivo (F4 o los pads
extra de una rejilla mayor) y vuelta a los patrones por defecto (F5).
Pendiente: motor FM de 8 voces.

Verificado con `vibe-check` PASSED (Storage: reinicio con su archivo de 77
bytes sin errores; Editor: 3 tarjetas, curva dibujable y 3 botones) y
`wasmtest`: notas por canal 5/7/11, persistencia (segunda corrida encuentra
el paso editado; la corrida de control no), solo (con solo en A, B y C callan)
y arm (con densidad 0, la pista armada suena con acento).

## Patrones por defecto

Escala menor natural sobre la raíz (C3 por defecto), un rol por FM-1:

- **FM-1 A — groove de bajo** (una octava bajo la raíz): pasos
  1·4·7·9·11·15 (índices 0, 3, 6, 8, 10, 14), grados 0·0·3·0·4·2 — raíz
  dominante con movimiento a IV y III menor, síncopa sin pisar el arpegio.
- **FM-1 B — arpegio** (octava de la raíz): semicorcheas con dos respiros
  (pasos 6 y 14 apagados), grados 0·2·4·7·9·7·4·2 y segunda mitad con
  levantada a 11 — acorde menor subiendo y bajando.
- **FM-1 C — melodía escasa** (una octava sobre la raíz): pasos 1·8·11·15,
  grados 7·9·11·9 — notas largas de la quinta y la octava menor, espacio
  para que respire el conjunto.

Son un punto de partida musical, no un rig cerrado: se editan con pads/toque
y F5 vuelve a ellos.

## Solo y arm

- **Solo**: mientras alguna pista está en solo, solo suenan las pistas en
  solo (las demás se silencian al instante, también su nota activa).
- **Arm**: la pista armada suena en **todos** sus pasos activos (su puerta de
  densidad se salta) con un empujón de acento (+18 de velocidad antes del
  nivel). Es el interruptor «este FM-1 está en vivo»: con densidad baja en
  las demás, armar una la pone en primer plano sin tocar su patrón.

## Compilar y verificar

Requisitos: Zig 0.13.0 y Node.js 18+ (para `vibe-check`/`wasmtest`), con el
SDK en `../sdk`:

```sh
cd ../sdk
ZIG=../tools/zig-linux-x86_64-0.13.0/zig sh tools/build.sh ../triple-link
# -> build/triple-link.wasm + build/triple-link.zip
node tools/vibe-check.mjs build/triple-link.wasm
node tools/wasmtest.mjs build/triple-link.wasm ../triple-link/wasmtest-script.json ../triple-link/out-test/
python3 tools/emulator.py   # probarlo en el navegador (127.0.0.1:8766)
```

El `.zip` se suelta sobre la ventana de VIBE FM VST en el DAW; el `.wasm`
también se puede soltar en el Playground del navegador
(https://play.thefirmwarehub.com/).

## Controles

- **PLAY / STOP**: arranca/para; con una sesión Link, pide a la sesión que
  siga (SDK 31) y envía START/STOP + reloj MIDI a los FM-1.
- **Pads 1–16**: activan/desactivan pasos de la pista seleccionada. En una
  rejilla mayor (p. ej. 8×8), los pads 17+ **mutan** las pistas A/B/C por
  turno (3 pasos al azar; 1 de cada 4 veces, rotación de un paso).
- **F1–F3**: mute por unidad. **F4**: muta la pista seleccionada. **F5**:
  vuelve a los patrones por defecto. **F6**: guarda ahora (también hay
  autoguardado tras editar y guardado al guardar el proyecto del DAW).
- **Página SOUND**: botones **MUT / SOL / ARM** por FM-1 (clic o
  DATA+ENTER) y canal/densidad/nivel/pan por pista.
- **Encoders 1–4**: tempo, raíz, densidad (pista seleccionada), gate.
- **A / B**: seleccionan FM-1 A, B o C. **Teclas**: fijan la nota raíz (con
  preescucha). **K1/K6**: páginas SOUND/SEQ. **HOME**: qué hace cada control.
  **DATA+ENTER**: FOCUS. Toque: pestañas y pasos de la rejilla SEQ.

## Estructura

- `triple-link.c` — el firmware completo (un solo archivo C).
- `firmware.json` — tarjeta del firmware (nombre, versión, licencia, stage).
- `icon.png` — su cara en el menú del VIBE y en el hub (960×540).
- `LICENSE` — texto completo AGPL-3.0.
- `wasmtest-*.json` — guiones de verificación (base, DAW, persistencia,
  solo, arm).
