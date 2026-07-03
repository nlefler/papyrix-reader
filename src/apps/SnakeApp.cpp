#include "SnakeApp.h"

#include <Arduino.h>
#include <EInkDisplay.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <SdFat.h>

#include "../core/Core.h"
#include "../ui/Elements.h"
#include "MiniApp.h"
#include "ThemeManager.h"

#define TAG "SNAKE_APP"

extern GfxRenderer renderer;

namespace papyrix {
namespace snake_app {

static constexpr const char* SETTINGS_PATH = "/.papyrix/apps/snake.txt";

static constexpr int CELL_SIZE = 20;
static constexpr int HUD_HEIGHT = 50;
static constexpr int BUTTON_BAR_HEIGHT = 50;
static constexpr uint32_t TICK_INTERVAL_MS = 200;
static constexpr int INITIAL_LENGTH = 3;
// Generous cap: 480x800 (X4) and 528x792 (X3) playfields both stay under ~900 cells.
static constexpr int MAX_SNAKE_LEN = 900;

enum class Dir : uint8_t { Up, Down, Left, Right };

static struct {
  int16_t bodyX[MAX_SNAKE_LEN];
  int16_t bodyY[MAX_SNAKE_LEN];
  int16_t length = 0;
  Dir dir = Dir::Right;
  Dir pendingDir = Dir::Right;
  int16_t foodX = 0;
  int16_t foodY = 0;
  int16_t cols = 0;
  int16_t rows = 0;
  int16_t boardX = 0;
  int16_t boardY = 0;
  uint32_t score = 0;
  uint32_t highScore = 0;
  unsigned long lastTickMs = 0;
  bool dead = false;
  int8_t menuSelected = 0;
} state;

static void loadSettings(Core& core) {
  char buf[64];
  auto result = core.storage.readToBuffer(SETTINGS_PATH, buf, sizeof(buf));
  if (!result.ok()) return;

  size_t len = result.value;
  buf[len < sizeof(buf) ? len : sizeof(buf) - 1] = '\0';

  char* line = buf;
  while (line && *line) {
    char* nl = strchr(line, '\n');
    if (nl) *nl = '\0';

    if (strncmp(line, "highScore=", 10) == 0) {
      state.highScore = static_cast<uint32_t>(atol(line + 10));
    }

    line = nl ? nl + 1 : nullptr;
  }
}

static void saveSettings(Core& core) {
  core.storage.mkdir("/.papyrix/apps");

  FsFile file;
  auto result = core.storage.openWrite(SETTINGS_PATH, file);
  if (!result.ok()) return;

  char buf[32];
  snprintf(buf, sizeof(buf), "highScore=%lu\n", static_cast<unsigned long>(state.highScore));
  file.write(reinterpret_cast<const uint8_t*>(buf), strlen(buf));
  file.close();
}

static void setupBoard() {
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int fieldH = screenH - HUD_HEIGHT - BUTTON_BAR_HEIGHT;

  state.cols = static_cast<int16_t>(screenW / CELL_SIZE);
  state.rows = static_cast<int16_t>(fieldH / CELL_SIZE);

  state.boardX = static_cast<int16_t>((screenW - state.cols * CELL_SIZE) / 2);
  state.boardY = static_cast<int16_t>(HUD_HEIGHT + (fieldH - state.rows * CELL_SIZE) / 2);
}

static bool isSnakeCell(int x, int y) {
  for (int i = 0; i < state.length; i++) {
    if (state.bodyX[i] == x && state.bodyY[i] == y) return true;
  }
  return false;
}

static void placeFood() {
  if (state.length >= static_cast<int>(state.cols) * static_cast<int>(state.rows)) return;

  for (int attempt = 0; attempt < 200; attempt++) {
    int x = static_cast<int>(random(state.cols));
    int y = static_cast<int>(random(state.rows));
    if (!isSnakeCell(x, y)) {
      state.foodX = static_cast<int16_t>(x);
      state.foodY = static_cast<int16_t>(y);
      return;
    }
  }

  // Fallback if random misses repeatedly on a near-full board.
  for (int y = 0; y < state.rows; y++) {
    for (int x = 0; x < state.cols; x++) {
      if (!isSnakeCell(x, y)) {
        state.foodX = static_cast<int16_t>(x);
        state.foodY = static_cast<int16_t>(y);
        return;
      }
    }
  }
}

static bool isOpposite(Dir a, Dir b) {
  return (a == Dir::Up && b == Dir::Down) || (a == Dir::Down && b == Dir::Up) ||
         (a == Dir::Left && b == Dir::Right) || (a == Dir::Right && b == Dir::Left);
}

static void resetGame() {
  const int16_t startX = state.cols / 2;
  const int16_t startY = state.rows / 2;

  state.length = INITIAL_LENGTH;
  for (int i = 0; i < state.length; i++) {
    state.bodyX[i] = static_cast<int16_t>(startX - i);
    state.bodyY[i] = startY;
  }

  state.dir = Dir::Right;
  state.pendingDir = Dir::Right;
  state.score = 0;
  state.dead = false;
  state.lastTickMs = millis();

  placeFood();
}

static void stepGame(Core& core) {
  state.dir = state.pendingDir;

  int16_t nx = state.bodyX[0];
  int16_t ny = state.bodyY[0];
  switch (state.dir) {
    case Dir::Up:
      ny--;
      break;
    case Dir::Down:
      ny++;
      break;
    case Dir::Left:
      nx--;
      break;
    case Dir::Right:
      nx++;
      break;
  }

  const bool eating = (nx == state.foodX && ny == state.foodY);
  const bool hitWall = nx < 0 || nx >= state.cols || ny < 0 || ny >= state.rows;

  // The tail cell vacates this tick unless the snake is growing, so it's not a collision.
  const int checkLen = eating ? state.length : state.length - 1;
  bool hitSelf = false;
  for (int i = 0; i < checkLen; i++) {
    if (state.bodyX[i] == nx && state.bodyY[i] == ny) {
      hitSelf = true;
      break;
    }
  }

  if (hitWall || hitSelf) {
    state.dead = true;
    if (state.score > state.highScore) {
      state.highScore = state.score;
      saveSettings(core);
    }
    return;
  }

  int newLength = eating ? state.length + 1 : state.length;
  if (newLength > MAX_SNAKE_LEN) newLength = MAX_SNAKE_LEN;

  for (int i = newLength - 1; i > 0; i--) {
    state.bodyX[i] = state.bodyX[i - 1];
    state.bodyY[i] = state.bodyY[i - 1];
  }
  state.bodyX[0] = nx;
  state.bodyY[0] = ny;
  state.length = static_cast<int16_t>(newLength);

  if (eating) {
    state.score++;
    placeFood();
  }
}

static void drawGameOverModal(const Theme& theme) {
  const int screenH = renderer.getScreenHeight();
  const int modalW = renderer.getScreenWidth() - 80;
  const int modalH = 180;
  const int modalX = 40;
  const int modalY = (screenH - modalH) / 2;

  renderer.clearArea(modalX, modalY, modalW, modalH, theme.backgroundColor);
  renderer.drawRect(modalX, modalY, modalW, modalH, theme.primaryTextBlack);

  renderer.drawCenteredText(theme.readerFontId, modalY + 24, "Game Over", theme.primaryTextBlack,
                            EpdFontFamily::BOLD);

  char scoreLine[32];
  snprintf(scoreLine, sizeof(scoreLine), "Score: %lu", static_cast<unsigned long>(state.score));
  renderer.drawCenteredText(theme.uiFontId, modalY + 70, scoreLine, theme.primaryTextBlack);

  char highLine[40];
  snprintf(highLine, sizeof(highLine), "High Score: %lu", static_cast<unsigned long>(state.highScore));
  renderer.drawCenteredText(theme.uiFontId, modalY + 100, highLine, theme.primaryTextBlack);

  renderer.drawCenteredText(theme.uiFontId, modalY + modalH - 36, "< Restart        Exit >", theme.secondaryTextBlack);
}

void enter(Core& core) {
  LOG_INF(TAG, "Snake app enter");
  state.menuSelected = 0;

  loadSettings(core);
  setupBoard();
  resetGame();
}

bool update(Core& core) {
  if (state.dead) {
    core.cpu.throttle();
    return false;
  }

  const unsigned long now = millis();
  if (now - state.lastTickMs < TICK_INTERVAL_MS) {
    core.cpu.throttle();
    return false;
  }

  state.lastTickMs = now;
  core.cpu.unthrottle();
  stepGame(core);
  return true;
}

void onButton(Core& core, Button btn) {
  if (state.dead) {
    switch (btn) {
      case Button::Left:
        resetGame();
        break;
      case Button::Right:
        // MiniApp has no direct "close" API, so simulate a Back press to reuse
        // the launcher's normal app-close path (see AppLauncherState::stopApp).
        core.events.push(Event::buttonPress(Button::Back));
        break;
      default:
        break;
    }
    return;
  }

  switch (btn) {
    case Button::Up:
      if (!isOpposite(state.dir, Dir::Up)) state.pendingDir = Dir::Up;
      break;
    case Button::Down:
      if (!isOpposite(state.dir, Dir::Down)) state.pendingDir = Dir::Down;
      break;
    case Button::Left:
      if (!isOpposite(state.dir, Dir::Left)) state.pendingDir = Dir::Left;
      break;
    case Button::Right:
      if (!isOpposite(state.dir, Dir::Right)) state.pendingDir = Dir::Right;
      break;
    default:
      break;
  }
}

bool render(Core& core) {
  (void)core;

  const Theme& theme = THEME;
  renderer.clearScreen(theme.backgroundColor);

  // Score top-left, high score top-right
  char scoreStr[24];
  snprintf(scoreStr, sizeof(scoreStr), "Score: %lu", static_cast<unsigned long>(state.score));
  renderer.drawText(theme.uiFontId, 20, 26, scoreStr, theme.primaryTextBlack);

  char highStr[24];
  snprintf(highStr, sizeof(highStr), "High: %lu", static_cast<unsigned long>(state.highScore));
  const int highW = renderer.getTextWidth(theme.uiFontId, highStr);
  renderer.drawText(theme.uiFontId, renderer.getScreenWidth() - 20 - highW, 26, highStr, theme.primaryTextBlack);

  // Playfield border
  renderer.drawRect(state.boardX - 1, state.boardY - 1, state.cols * CELL_SIZE + 2, state.rows * CELL_SIZE + 2,
                     theme.primaryTextBlack);

  // Food (smaller inset square so it reads distinctly from snake segments)
  static constexpr int FOOD_MARGIN = 5;
  renderer.fillRect(state.boardX + state.foodX * CELL_SIZE + FOOD_MARGIN,
                     state.boardY + state.foodY * CELL_SIZE + FOOD_MARGIN, CELL_SIZE - 2 * FOOD_MARGIN,
                     CELL_SIZE - 2 * FOOD_MARGIN, theme.primaryTextBlack);

  // Snake
  for (int i = 0; i < state.length; i++) {
    renderer.fillRect(state.boardX + state.bodyX[i] * CELL_SIZE + 1, state.boardY + state.bodyY[i] * CELL_SIZE + 1,
                       CELL_SIZE - 2, CELL_SIZE - 2, theme.primaryTextBlack);
  }

  if (state.dead) {
    drawGameOverModal(theme);
    ui::ButtonBar buttons("Back", "Menu", "Restart", "Exit");
    ui::buttonBar(renderer, theme, buttons);
  } else {
    ui::ButtonBar buttons("Back", "Menu", "", "");
    ui::buttonBar(renderer, theme, buttons);
  }

  return false;
}

void exit(Core& core) {
  core.cpu.unthrottle();
  renderer.clearScreen(THEME.backgroundColor);
  renderer.displayBuffer(EInkDisplay::HALF_REFRESH);
  LOG_INF(TAG, "Snake app exit");
}

void renderMenu(Core& core) {
  (void)core;

  char label[32];
  snprintf(label, sizeof(label), "High Score: %lu", static_cast<unsigned long>(state.highScore));

  const char* items[] = {label, "Reset High Score"};
  static constexpr int MENU_ITEM_COUNT = 2;

  ui::popupMenu(renderer, THEME, "Snake", items, MENU_ITEM_COUNT, state.menuSelected);
}

void onMenuButton(Core& core, Button btn) {
  static constexpr int MENU_ITEM_COUNT = 2;

  switch (btn) {
    case Button::Up:
    case Button::Down:
      state.menuSelected = static_cast<int8_t>((state.menuSelected + 1) % MENU_ITEM_COUNT);
      break;
    case Button::Center:
      if (state.menuSelected == 1) {
        state.highScore = 0;
        saveSettings(core);
      }
      break;
    default:
      break;
  }
}

}  // namespace snake_app
}  // namespace papyrix
