# Galactic Starfighter

An arcade space shooter that runs in the browser, written in C++ and compiled to WebAssembly with plain clang. There's no game engine, no graphics library and no Emscripten.

Fly a Type-045 starfighter from Mercury out to Ross 128. You'll catch stars, blast asteroids, run trenches lined with wall turrets, and take down the mega ship that guards every waypoint. Your onboard AI, A.L.I.C.E., calls out threats and can fly the ship for you.

## Play

Open `index.html` in any modern browser. It's a single self-contained file, so you can also host it anywhere static, such as GitHub Pages.

## Features

- **A software 3D renderer in C++:** perspective projection, a triangle rasterizer with a depth buffer, flat lighting, fog, a scrolling neon grid floor and shadows. Everything is drawn pixel by pixel at 480×270 (16:9).
- **A sound synthesizer in C++:** every effect and the synthwave soundtrack are generated sample by sample from square, saw, triangle and noise waves.
- **Two ships:**
  - **Scout:** fast.
  - **Heavy:** armored, hits harder, slower.
- **Two modes:**
  - **Combat**, with enemies on.
  - **Free flight**, with no enemies.
- **Four weapons:** Vulcan, Pulse Rifle, Nova Beam and Heavy Cannon (splash damage), sharing a heat meter.
- **Moves and items:**
  - **Barrel rolls** that deflect enemy fire.
  - **Supply crates** with bombs, armor kits and power-ups.
- **The journey:** 18 waypoints, each leg with a trench run and a mega-ship boss.
- **Speed control:**
  - A throttle lever from 0–100%.
  - Presets: stop, cruise, fast and warp.
  - An afterburner with recharging fuel.
- **A.L.I.C.E., the tactical AI:**
  - Callouts during flight.
  - Typed commands ("autopilot on", "use bomb", "throttle 50", "status").
  - A full autopilot that dodges, aims, switches weapons and uses items.
- **A HUD over the screen:** radar, status, inventory and speed panel.
- **A pause menu** with:
  - A journey map and an A.L.I.C.E. log.
  - Rebindable keys.
  - Audio and graphics settings.
  - Difficulty and accessibility options.
- **Input:** keyboard, touch (drag to fly) and gamepads (standard layout, with vibration).

## Controls

| Action | Keyboard | Gamepad |
|---|---|---|
| Fly | Arrows / WASD | Left stick (analog) |
| Fire | Space (hold) | A / RT |
| Change weapon | Q / E | X / LT |
| Barrel roll | Z / X | LB / RB |
| Bomb / armor kit / power-up | 1 / 2 / 3 | D-pad ← / ↑ / → |
| Throttle preset | T | D-pad ↓ |
| Throttle up / down | R / F | Right stick ↑↓ |
| Afterburner | Shift (hold) | B (hold) |
| Autopilot | G | Y |
| Pause menu | Esc / P | Menu / Start |
| Talk to A.L.I.C.E. | Enter | – |

All keys can be rebound in **Pause menu → Controls**.

## Build

You need clang with the `wasm32` target, `wasm-ld` (for example `apt install clang lld`) and Python 3.

```bash
./build.sh
```

This compiles `game.cpp` to `game.wasm` and embeds it in `shell.html` to produce `index.html`.

## How it fits together

- **`game.cpp`:** the whole game: flight, enemies, the boss, the autopilot, collisions, the 3D renderer, the HUD font and the synthesizer. It draws into its own framebuffer and fills its own audio buffer. It uses no standard library.
- **`shell.html`:** the page around the game. It:
  - Copies the framebuffer to a canvas.
  - Streams the audio buffer to the speakers.
  - Passes in input from the keyboard, touch and gamepads.
  - Draws the HTML HUD and pause menu from telemetry the game reports.
  - Runs A.L.I.C.E.'s chat.

### A.L.I.C.E. and Claude

On its own, A.L.I.C.E. answers from a built-in set of commands and questions using live telemetry. When the page runs inside Claude's artifact viewer, she can also:

- Answer free-form questions through Claude.
- Speak.
- Listen to voice input.

These features are optional. Everywhere else the page works without them.

## License

MIT. See [LICENSE](LICENSE).
