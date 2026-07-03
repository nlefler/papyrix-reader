# Writing a Mini-App

This is an orientation doc for adding a new mini-app to Papyrix (e.g. Clock, Snake, Image
Viewer). It covers the contract every app must implement, how the launcher drives that
contract, and the gotchas that aren't obvious from reading a single app in isolation.

Read this before writing a new app. For general firmware architecture (state machine,
content pipeline, font system) see [architecture.md](architecture.md) instead — this doc
is scoped to `src/apps/` only.

## Where apps live

```
src/apps/
├── MiniApp.h          # The interface every app implements + the app registry extern decls
├── AppRegistry.cpp     # Registers all apps in the APPS[] array — you MUST add yours here
├── ClockApp.h/cpp      # Example: timer-driven rendering, settings overlay, network use
├── ImageViewerApp.h/cpp # Example: Left/Right immediate actions, file I/O, slideshow timer
└── SnakeApp.h/cpp      # Example: tick-based game loop, dynamic in-app modal, high-score persistence
```

Apps are launched from the **AppLauncher** state (`src/states/AppLauncherState.cpp`), which
owns a `Mode` (`Menu` / `App` / `Overlay`) and dispatches input/render calls to whichever app
is active. Read that file if anything here is ambiguous — it's the source of truth.

## The MiniApp contract

```cpp
struct MiniApp {
  const char* name;
  void (*enter)(Core& core);
  bool (*update)(Core& core);
  void (*onButton)(Core& core, Button btn);
  bool (*render)(Core& core);  // Returns true if app handled display itself
  void (*exit)(Core& core);
  void (*renderMenu)(Core& core);
  void (*onMenuButton)(Core& core, Button btn);
};
```

Implement each function in a `namespace papyrix { namespace your_app_name { ... } }` block,
matching the pattern in any existing app. All seven function pointers are required — even if
some are near-empty, they must exist and be non-null.

| Function | Called when | Typical job |
|---|---|---|
| `enter` | App is launched from the menu | Load settings from SD, reset in-memory state, do a first render/message if setup is slow |
| `update` | Once per main-loop iteration while your app is active (`Mode::App` or `Mode::Overlay`) | Timer-driven logic (animations, game ticks, polling). Return `true` if the screen needs a redraw this frame, `false` otherwise |
| `onButton` | A button was pressed/repeated while in `Mode::App` | Handle direction/action input. **See "Buttons the launcher intercepts" below — you will not receive every button** |
| `render` | The screen needs a redraw (after `update` returns `true`, or after any `onButton` call) | Draw the screen with `renderer`. Return `false` in virtually all cases (see below) |
| `exit` | The app is being closed (Back was pressed) | Clean up any allocated/queued state, clear+refresh the screen |
| `renderMenu` | `Mode::Overlay` is active (user pressed Center to open your settings) | Draw a settings screen, typically via `ui::popupMenu` |
| `onMenuButton` | A button was pressed while in `Mode::Overlay` | Handle settings navigation/changes. Unlike `onButton`, this one **does** receive Center |

### `render`'s return value

Almost every existing app returns `false` from `render`, letting `AppLauncherState::render`
call `renderer_.displayBuffer()` for you after your draw calls. Only return `true` if your app
manages the full display flush itself (rare — none of the current apps do this).

## The launcher's button interception (read this before designing input)

`AppLauncherState::update` intercepts two buttons **before** your app ever sees them, in
`Mode::App`:

```cpp
case Mode::App:
  switch (e.button) {
    case Button::Back:
      stopApp(core);   // Calls your exit(), returns to the app menu. Always. Unconditionally.
      break;
    case Button::Center:
      showOverlay();   // Switches to Mode::Overlay and calls your renderMenu(). Always.
      break;
    default:
      onButton(core, e.button);  // Only Up/Down/Left/Right/Power reach you here.
      break;
  }
```

Consequences that shape every app's design:

- **You never need to implement "Back exits the app."** It already happens, unconditionally,
  even mid-game or mid-modal. Don't try to intercept or override it — you can't, and you
  shouldn't need to.
- **Center is never available to your `onButton`.** It always opens your settings overlay
  instead. If you want a "confirm" button for an in-game modal (e.g. a game-over screen),
  you cannot use Center — see the pattern below.
- **In `Mode::Overlay`, Center *is* forwarded to `onMenuButton`.** This is the one place you
  get a real confirm button, which is why settings screens use `renderMenu`/`onMenuButton`
  instead of drawing an overlay inline.

### Pattern: an in-app modal with two choices (no Center available)

Since Center is unavailable inside `Mode::App`, modals drawn directly by your own `render()`
(e.g. a "Game Over — Restart / Exit" screen) should bind **Left/Right (or Up/Down) directly to
actions**, the same way `ImageViewerApp` binds Left/Right to prev/next with no separate confirm
step. Don't try to build a select-then-confirm flow — there's no confirm button to use.

```cpp
void onButton(Core& core, Button btn) {
  if (state.dead) {
    switch (btn) {
      case Button::Left:  resetGame(); break;
      case Button::Right:
        // MiniApp has no direct "close app" API. Simulate a Back press so the
        // launcher exits us through its normal, already-correct close path.
        core.events.push(Event::buttonPress(Button::Back));
        break;
      default: break;
    }
    return;
  }
  // ... normal gameplay input ...
}
```

There is no `core.requestExit()` or similar. If your app needs to close itself
programmatically (not just handle input while dead), push a synthetic
`Event::buttonPress(Button::Back)` onto `core.events`. The launcher's own event loop will pop
it on its next iteration (often the same frame) and run the exact same `stopApp()` path a
physical Back press would. `SnakeApp.cpp` uses this for its game-over "Exit" option.

## Registering your app

Two files, both required:

**`src/apps/MiniApp.h`** — add an extern index:
```cpp
extern const int8_t APP_YOURAPP;
```

**`src/apps/AppRegistry.cpp`** — add the entry and index:
```cpp
#include "YourApp.h"
// ...
const MiniApp APPS[] = {
    // ... existing apps ...
    {"Your App", your_app::enter, your_app::update, your_app::onButton, your_app::render,
     your_app::exit, your_app::renderMenu, your_app::onMenuButton},
};
const int8_t APP_YOURAPP = <next index>;  // must match position in APPS[]
```

The app then appears automatically in the AppLauncher menu — no other registration needed,
unless your app needs special handling before it's launched (see how `APP_CLOCK` is
special-cased in `AppLauncherState::update` to force an NTP sync via the Network state before
entering — most apps don't need this).

## Drawing

Everything draws through the global `extern GfxRenderer renderer;` and the current theme via
the `THEME` macro (`ThemeManager.h`), same as every other app:

```cpp
#include <GfxRenderer.h>
#include "ThemeManager.h"

const Theme& theme = THEME;
renderer.clearScreen(theme.backgroundColor);
renderer.fillRect(x, y, w, h, theme.primaryTextBlack);
renderer.drawText(theme.uiFontId, x, y, "Hello", theme.primaryTextBlack);
```

Key facts:

- **Never hardcode screen dimensions.** Papyrix targets two panels (X4: 480×800, X3:
  528×792). Always compute layout from `renderer.getScreenWidth()` /
  `renderer.getScreenHeight()`, as every existing app does.
- **Colors are booleans**, not RGB — e-ink is binary. `true` = ink/black, `false` =
  background, mediated by the active theme so light/dark/custom themes all work without your
  app knowing which is active. Use `theme.primaryTextBlack`, `theme.secondaryTextBlack`,
  `theme.selectionFillBlack`, etc. rather than hardcoding `true`/`false`.
- **Reuse `ui::` elements** (`src/ui/Elements.h`) instead of hand-rolling widgets:
  `ui::ButtonBar` + `ui::buttonBar()` for the bottom hint bar, `ui::popupMenu()` for settings
  overlays, `ui::centeredMessage()` for loading/status text, `ui::dialog()` for a generic
  Yes/No box. Check `Elements.h` before drawing something by hand — it's probably in there.
- **Button bar hints should reflect actual bindings.** e.g.
  `ui::ButtonBar("Back", "Menu", "<", ">")` for an app using Left/Right, or custom labels like
  `("Back", "Menu", "Restart", "Exit")` if your Left/Right do something other than navigate.

## Settings persistence

Apps that need to persist small settings (a high score, a toggle, a timezone) use a flat
`key=value\n` text file under `/.papyrix/apps/<appname>.txt`, loaded in `enter()` and written
on change. This is the established pattern (`ClockApp`, `ImageViewerApp`, `SnakeApp` all use
it) — don't invent a binary format for small settings.

```cpp
static constexpr const char* SETTINGS_PATH = "/.papyrix/apps/yourapp.txt";

static void loadSettings(Core& core) {
  char buf[64];
  auto result = core.storage.readToBuffer(SETTINGS_PATH, buf, sizeof(buf));
  if (!result.ok()) return;  // no file yet — keep defaults
  buf[result.value < sizeof(buf) ? result.value : sizeof(buf) - 1] = '\0';
  // parse "key=value" lines split on '\n', see any existing app for the loop
}

static void saveSettings(Core& core) {
  core.storage.mkdir("/.papyrix/apps");  // must exist before openWrite
  FsFile file;
  auto result = core.storage.openWrite(SETTINGS_PATH, file);
  if (!result.ok()) return;
  char buf[64];
  int len = snprintf(buf, sizeof(buf), "key=%d\n", value);
  file.write(reinterpret_cast<const uint8_t*>(buf), len);
  file.close();
}
```

## Timer-driven apps and CPU throttling

`update(Core&)` is called every main-loop iteration (every ~10ms unthrottled, ~50ms
throttled — see `src/drivers/Cpu.h`), so gate any periodic logic on `millis()` yourself rather
than assuming a fixed frame rate:

```cpp
bool update(Core& core) {
  if (/* nothing to do right now */) {
    core.cpu.throttle();    // drop clock speed, coarser loop interval — saves power
    return false;
  }
  if (millis() - state.lastTickMs < TICK_INTERVAL_MS) {
    core.cpu.throttle();
    return false;
  }
  state.lastTickMs = millis();
  core.cpu.unthrottle();    // full speed for responsive display I/O
  doTick(core);
  return true;              // triggers a render this frame
}
```

`ClockApp` re-syncs and redraws once a minute this way; `SnakeApp` advances the game one grid
cell this way. `AppLauncherState` will also unthrottle automatically whenever a render is
needed, but throttling explicitly when idle (as above) is the established convention — follow
it rather than leaving the CPU pinned at full speed while your app has nothing to do.

## Checklist for a new app

1. `src/apps/YourApp.h` + `.cpp`, implementing all seven `MiniApp` functions in
   `namespace papyrix::your_app`.
2. Register in `MiniApp.h` (extern index) and `AppRegistry.cpp` (registry entry + index).
3. Compute layout from `renderer.getScreenWidth()/getScreenHeight()` — don't hardcode 480×800.
4. Draw through `theme.*` colors, not raw `true`/`false`.
5. Design input around the fact that **Back always exits and Center always opens your
   settings overlay** — you only ever get Up/Down/Left/Right/Power in `onButton`.
6. If you need a persisted setting, follow the `/.papyrix/apps/<name>.txt` key=value
   pattern.
7. If you need periodic logic, gate it on `millis()` in `update()` and throttle/unthrottle the
   CPU accordingly.
8. Confirm Back closes your app cleanly from every screen your app can be in (including any
   in-app modal) — this is a hard requirement, not just a nicety, and it should already work
   for free given point 5.
