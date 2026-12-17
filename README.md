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

**Esqueleto en construcción (0.1.0, bloque 1).** Secuenciador de 3 pistas ×
16 pasos con reloj propio o del anfitrión, swing, gate, densidad por pista,
mezclador (nivel/pan/mute por FM-1, parámetros `mix_*` del SDK 11), pads y
toque para editar pasos, FOCUS (DATA+ENTER) y stage. Pendiente: motor FM,
persistencia de patrones (`vibe_store_*`), tarjeta del Editor con curva,
pads 8×8 (Launchpad) y audio-in «strum-to-advance».

## Compilar y verificar

Requisitos: Zig 0.13.0 y Node.js 18+ (para `vibe-check`/`wasmtest`), con el
SDK en `../sdk`:

```sh
cd ../sdk
ZIG=../tools/zig-linux-x86_64-0.13.0/zig sh tools/build.sh ../triple-link
# -> build/triple-link.wasm + build/triple-link.zip
node tools/vibe-check.mjs build/triple-link.wasm
node tools/wasmtest.mjs build/triple-link.wasm script.json out/
python3 tools/emulator.py   # probarlo en el navegador (127.0.0.1:8766)
```

El `.zip` se suelta sobre la ventana de VIBE FM VST en el DAW; el `.wasm`
también se puede soltar en el Playground del navegador.

## Controles

- **PLAY / STOP**: arranca/para; con una sesión Link, pide a la sesión que
  siga (SDK 31) y envía START/STOP + reloj MIDI a los FM-1.
- **Pads 1–16**: activan/desactivan pasos de la pista seleccionada.
- **Encoders 1–4**: tempo, raíz, densidad (pista seleccionada), gate.
- **A / B**: seleccionan FM-1 A, B o C. **F1–F3**: mute por unidad.
- **Teclas**: fijan la nota raíz (con preescucha). **K1/K6**: páginas
  SOUND/SEQ. **HOME**: qué hace cada control. **DATA+ENTER**: FOCUS.

## Estructura

- `triple-link.c` — el firmware completo (un solo archivo C).
- `firmware.json` — tarjeta del firmware (nombre, versión, licencia, stage).
- `icon.png` — su cara en el menú del VIBE y en el hub (960×540).
- `LICENSE` — texto completo AGPL-3.0.
