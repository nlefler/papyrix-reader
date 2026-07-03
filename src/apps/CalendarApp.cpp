#include "CalendarApp.h"

#include <Arduino.h>
#include <EInkDisplay.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <SdFat.h>
#include <time.h>

#include <cmath>

#include "../core/Core.h"
#include "../ui/Elements.h"
#include "MiniApp.h"
#include "ThemeManager.h"

#define TAG "CALENDAR_APP"

extern GfxRenderer renderer;

namespace papyrix {
namespace calendar_app {

static constexpr const char* SETTINGS_PATH = "/.papyrix/apps/calendar.txt";

static constexpr int HEADER_H = 52;
static constexpr int DAY_NAMES_H = 36;
static constexpr int BUTTON_BAR_H = 50;
static constexpr int GRID_COLS = 7;
static constexpr int GRID_ROWS = 6;
static constexpr int MOON_RADIUS = 7;

// Reference new moon: Jan 6, 2000 at 18:14 UTC ≈ JD 2451550.26
static constexpr double REF_NEW_MOON_JD = 2451550.26;
static constexpr double SYNODIC_MONTH = 29.530589;

static const char* const MONTH_NAMES[] = {"January",  "February", "March",    "April",
                                           "May",      "June",     "July",     "August",
                                           "September","October",  "November", "December"};
static const char* const DAY_ABBREVS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static struct {
  int16_t displayYear;
  int16_t displayMonth;   // 1-12
  int16_t todayYear;
  int16_t todayMonth;
  int16_t todayDay;
  int8_t menuSelected;    // 0=month, 1=year
} state;

// ── helpers ──────────────────────────────────────────────────────────────────

static int daysInMonth(int year, int month) {
  static const int DAYS[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 2) {
    bool leap = (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
    return leap ? 29 : 28;
  }
  return DAYS[month];
}

// Returns 0=Sunday through 6=Saturday (Tomohiko Sakamoto's algorithm).
static int dayOfWeek(int year, int month, int day) {
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (month < 3) year--;
  return (year + year / 4 - year / 100 + year / 400 + t[month - 1] + day) % 7;
}

static double julianDay(int year, int month, int day) {
  if (month <= 2) { year--; month += 12; }
  int A = year / 100;
  int B = 2 - A + A / 4;
  return static_cast<int>(365.25 * (year + 4716)) +
         static_cast<int>(30.6001 * (month + 1)) + day + B - 1524.5;
}

static void jdToCalendar(double jd, int* outYear, int* outMonth, int* outDay) {
  jd += 0.5;
  int Z = static_cast<int>(jd);
  int A;
  if (Z < 2299161) {
    A = Z;
  } else {
    int alpha = static_cast<int>((Z - 1867216.25) / 36524.25);
    A = Z + 1 + alpha - alpha / 4;
  }
  int B = A + 1524;
  int C = static_cast<int>((B - 122.1) / 365.25);
  int D = static_cast<int>(365.25 * C);
  int E = static_cast<int>((B - D) / 30.6001);

  *outDay   = B - D - static_cast<int>(30.6001 * E);
  *outMonth = (E < 14) ? E - 1 : E - 13;
  *outYear  = (*outMonth > 2) ? C - 4716 : C - 4715;
}

// Moon phase in [0, 1): 0.0 = new, 0.25 = first quarter, 0.5 = full, 0.75 = last quarter.
static double moonPhaseAt(double jd) {
  double p = fmod((jd - REF_NEW_MOON_JD) / SYNODIC_MONTH, 1.0);
  return p < 0.0 ? p + 1.0 : p;
}

// Returns 0=new, 1=first quarter, 2=full, 3=last quarter, or -1 if no major
// phase occurs on this calendar day.  Uses a midnight-to-midnight window so
// each phase event maps to exactly one day.
static int moonPhaseOnDay(int year, int month, int day) {
  double jdStart = julianDay(year, month, day);
  double ps = moonPhaseAt(jdStart);
  double pe = moonPhaseAt(jdStart + 1.0);

  // New moon: phase wraps from ~1 → ~0 within the day.
  if (pe < ps) return 0;

  // Other quarters: phase crosses the target in the forward direction.
  static constexpr double Q[3] = {0.25, 0.5, 0.75};
  for (int q = 0; q < 3; q++) {
    if (ps < Q[q] && pe >= Q[q]) return q + 1;
  }
  return -1;
}

// Jean Meeus simplified equinox/solstice JDE.
// eventIdx: 0=March equinox, 1=June solstice, 2=Sept equinox, 3=Dec solstice.
static void equinoxSolsticeDate(int year, int eventIdx, int* outMonth, int* outDay) {
  double Y  = (year - 2000.0) / 1000.0;
  double Y2 = Y * Y, Y3 = Y2 * Y, Y4 = Y3 * Y;
  double jde;
  switch (eventIdx) {
    case 0: jde = 2451623.80984 + 365242.37404*Y + 0.05169*Y2 - 0.00411*Y3 - 0.00057*Y4; break;
    case 1: jde = 2451716.56767 + 365241.62603*Y + 0.00325*Y2 + 0.00888*Y3 - 0.00030*Y4; break;
    case 2: jde = 2451810.21715 + 365242.01767*Y - 0.11575*Y2 + 0.00337*Y3 + 0.00078*Y4; break;
    case 3: jde = 2451900.05952 + 365242.74049*Y - 0.06223*Y2 - 0.00823*Y3 + 0.00032*Y4; break;
    default: *outMonth = -1; *outDay = -1; return;
  }
  int y;
  jdToCalendar(jde, &y, outMonth, outDay);
}

// ── drawing helpers ───────────────────────────────────────────────────────────

static void fillCircle(int cx, int cy, int r, bool color) {
  for (int dy = -r; dy <= r; dy++) {
    int w = static_cast<int>(sqrtf(static_cast<float>(r * r - dy * dy)));
    renderer.fillRect(cx - w, cy + dy, 2 * w + 1, 1, color);
  }
}

static void circleOutline(int cx, int cy, int r, bool color) {
  int x = 0, y = r, d = 3 - 2 * r;
  while (y >= x) {
    renderer.drawPixel(cx + x, cy + y, color);
    renderer.drawPixel(cx - x, cy + y, color);
    renderer.drawPixel(cx + x, cy - y, color);
    renderer.drawPixel(cx - x, cy - y, color);
    renderer.drawPixel(cx + y, cy + x, color);
    renderer.drawPixel(cx - y, cy + x, color);
    renderer.drawPixel(cx + y, cy - x, color);
    renderer.drawPixel(cx - y, cy - x, color);
    if (d < 0) d += 4 * x + 6;
    else { d += 4 * (x - y) + 10; y--; }
    x++;
  }
}

// Draws a moon phase icon centred at (cx, cy) with radius r.
// phase: 0=new (filled), 1=first quarter (right half), 2=full (outline), 3=last quarter (left half).
static void drawMoonIcon(int cx, int cy, int r, int phase) {
  const bool ink = THEME.primaryTextBlack;
  const bool bg  = !ink;

  // Clear a circular patch to background first (avoids bleed from grid lines).
  fillCircle(cx, cy, r, bg);

  switch (phase) {
    case 0:  // New moon — solid disk
      fillCircle(cx, cy, r, ink);
      break;

    case 1:  // First quarter — right half filled
      circleOutline(cx, cy, r, ink);
      for (int dy = -r; dy <= r; dy++) {
        int w = static_cast<int>(sqrtf(static_cast<float>(r * r - dy * dy)));
        if (w > 0) renderer.fillRect(cx, cy + dy, w, 1, ink);
      }
      break;

    case 2:  // Full moon — outline only
      circleOutline(cx, cy, r, ink);
      break;

    case 3:  // Last quarter — left half filled
      circleOutline(cx, cy, r, ink);
      for (int dy = -r; dy <= r; dy++) {
        int w = static_cast<int>(sqrtf(static_cast<float>(r * r - dy * dy)));
        if (w > 0) renderer.fillRect(cx - w, cy + dy, w, 1, ink);
      }
      break;
  }
}

// ── settings persistence ──────────────────────────────────────────────────────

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

    if (strncmp(line, "year=", 5) == 0) {
      int y = atoi(line + 5);
      if (y >= 1 && y <= 9999) state.displayYear = static_cast<int16_t>(y);
    } else if (strncmp(line, "month=", 6) == 0) {
      int m = atoi(line + 6);
      if (m >= 1 && m <= 12) state.displayMonth = static_cast<int16_t>(m);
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
  snprintf(buf, sizeof(buf), "year=%d\nmonth=%d\n",
           static_cast<int>(state.displayYear), static_cast<int>(state.displayMonth));
  file.write(reinterpret_cast<const uint8_t*>(buf), strlen(buf));
  file.close();
}

// ── MiniApp interface ─────────────────────────────────────────────────────────

void enter(Core& core) {
  LOG_INF(TAG, "Calendar app enter");
  state.menuSelected = 0;

  struct tm t;
  if (getLocalTime(&t, 0)) {
    state.todayYear  = static_cast<int16_t>(t.tm_year + 1900);
    state.todayMonth = static_cast<int16_t>(t.tm_mon + 1);
    state.todayDay   = static_cast<int16_t>(t.tm_mday);
  } else {
    state.todayYear  = 2000;
    state.todayMonth = 1;
    state.todayDay   = 1;
  }

  // Default to current month; loadSettings may override with last viewed.
  state.displayYear  = state.todayYear;
  state.displayMonth = state.todayMonth;
  loadSettings(core);
}

bool update(Core& core) {
  (void)core;
  return false;
}

void onButton(Core& core, Button btn) {
  switch (btn) {
    case Button::Up:  // prev month
      if (--state.displayMonth < 1) { state.displayMonth = 12; state.displayYear--; }
      break;
    case Button::Down:  // next month
      if (++state.displayMonth > 12) { state.displayMonth = 1; state.displayYear++; }
      break;
    case Button::Left:  // prev year
      state.displayYear--;
      break;
    case Button::Right:  // next year
      state.displayYear++;
      break;
    default:
      return;
  }
  saveSettings(core);
}

bool render(Core& core) {
  (void)core;
  const Theme& theme = THEME;
  renderer.clearScreen(theme.backgroundColor);

  const int screenW  = renderer.getScreenWidth();
  const int screenH  = renderer.getScreenHeight();
  const int cellW    = screenW / GRID_COLS;
  const int gridTop  = HEADER_H + DAY_NAMES_H;
  const int cellH    = (screenH - gridTop - BUTTON_BAR_H) / GRID_ROWS;

  // ── Header: month and year ────────────────────────────────────────────────
  char header[32];
  snprintf(header, sizeof(header), "%s %d",
           MONTH_NAMES[state.displayMonth - 1], static_cast<int>(state.displayYear));
  renderer.drawCenteredText(theme.uiFontId, (HEADER_H / 2 + renderer.getFontAscenderSize(theme.uiFontId) / 2) - 12,
                             header, theme.primaryTextBlack, EpdFontFamily::BOLD);
  //renderer.drawLine(0, HEADER_H - 1, screenW - 1, HEADER_H - 1, theme.primaryTextBlack);

  // ── Day-of-week column headers ────────────────────────────────────────────
  const int dayNamesY = HEADER_H + DAY_NAMES_H / 2 - 2;// + renderer.getFontAscenderSize(theme.smallFontId) / 2;
  for (int c = 0; c < GRID_COLS; c++) {
    const char* abbrev = DAY_ABBREVS[c];
    int tw = renderer.getTextWidth(theme.smallFontId, abbrev);
    renderer.drawText(theme.smallFontId, c * cellW + (cellW - tw) / 2, dayNamesY,
                       abbrev, theme.primaryTextBlack);
  }
  renderer.drawLine(0, gridTop - 1, screenW - 1, gridTop - 1, theme.primaryTextBlack);

  // ── Precompute events for the displayed month ─────────────────────────────
  const int numDays = daysInMonth(state.displayYear, state.displayMonth);

  int8_t moonPhase[32];   // index 1..numDays, -1 = none
  int8_t astroEvent[32];  // index 1..numDays, -1 = none; 0..3 = event idx
  for (int d = 1; d <= numDays; d++) {
    moonPhase[d]  = static_cast<int8_t>(moonPhaseOnDay(state.displayYear, state.displayMonth, d));
    astroEvent[d] = -1;
  }
  static const char* const EVENT_LABEL[] = {"Eq", "Sol", "Eq", "Sol"};
  for (int e = 0; e < 4; e++) {
    int em, ed;
    equinoxSolsticeDate(state.displayYear, e, &em, &ed);
    if (em == state.displayMonth && ed >= 1 && ed <= numDays) {
      astroEvent[ed] = static_cast<int8_t>(e);
    }
  }

  // ── Grid ─────────────────────────────────────────────────────────────────
  // Draw grid lines: horizontals between rows, verticals between columns.
  for (int r = 0; r <= GRID_ROWS; r++) {
    renderer.drawLine(0, gridTop + r * cellH, screenW - 1, gridTop + r * cellH, theme.primaryTextBlack);
  }
  for (int c = 1; c < GRID_COLS; c++) {
    renderer.drawLine(c * cellW, gridTop, c * cellW, gridTop + GRID_ROWS * cellH, theme.primaryTextBlack);
  }

  const int startDow = dayOfWeek(state.displayYear, state.displayMonth, 1);  // 0=Sun
  const int ascUI    = renderer.getFontAscenderSize(theme.uiFontId);
  const int ascSm    = renderer.getFontAscenderSize(theme.smallFontId);

  for (int row = 0; row < GRID_ROWS; row++) {
    for (int col = 0; col < GRID_COLS; col++) {
      int day = row * GRID_COLS + col - startDow + 1;

      const int cellX = col * cellW;
      const int cellY = gridTop + row * cellH;

      // Compute the display day number (may be from adjacent months).
      int displayDay   = day;
      bool thisMonth   = (day >= 1 && day <= numDays);
      bool greyedOut   = !thisMonth;

      if (!thisMonth) {
        if (day < 1) {
          int prevMon = state.displayMonth - 1, prevYr = state.displayYear;
          if (prevMon < 1) { prevMon = 12; prevYr--; }
          displayDay = daysInMonth(prevYr, prevMon) + day;
        } else {
          displayDay = day - numDays;
        }
      }

      char dayStr[4];
      snprintf(dayStr, sizeof(dayStr), "%d", displayDay);
      int tw = renderer.getTextWidth(theme.uiFontId, dayStr);
      int tx = cellX + (cellW - tw) / 2;
      // Baseline: top of cell + some padding (so the ascender sits within padding).
      int ty = cellY + 6 + ascUI;

      const bool isToday = thisMonth && (state.displayYear == state.todayYear) &&
                           (state.displayMonth == state.todayMonth) && (day == state.todayDay);

      if (isToday) {
        // Invert a small box around the day number.
        static constexpr int PAD = 3;
        renderer.fillRect(tx - PAD, ty - ascUI - PAD, tw + 2 * PAD, ascUI + 2 * PAD,
                           theme.selectionFillBlack);
        renderer.drawText(theme.uiFontId, tx, ty, dayStr, theme.selectionTextBlack);
      } else {
        renderer.drawText(theme.uiFontId, tx, ty, dayStr,
                           greyedOut ? theme.secondaryTextBlack : theme.primaryTextBlack);
      }

      if (!thisMonth) continue;

      // Moon phase icon — centred in the lower third of the cell.
      if (moonPhase[day] >= 0) {
        int moonCx = cellX + cellW / 2;
        int moonCy = cellY + cellH - BUTTON_BAR_H / 2 - MOON_RADIUS - 2;
        // Keep icon inside the cell.
        if (moonCy - MOON_RADIUS < cellY + ty + 4) moonCy = cellY + ty + 4 + MOON_RADIUS;
        if (moonCy + MOON_RADIUS > cellY + cellH - 2) moonCy = cellY + cellH - 2 - MOON_RADIUS;
        drawMoonIcon(moonCx, moonCy, MOON_RADIUS, moonPhase[day]);
      }

      // Astronomical event label.
      if (astroEvent[day] >= 0) {
        const char* label = EVENT_LABEL[astroEvent[day]];
        int lw = renderer.getTextWidth(theme.smallFontId, label);
        int lx = cellX + (cellW - lw) / 2;
        int ly = cellY + cellH - 4;
        renderer.drawText(theme.smallFontId, lx, ly, label, theme.primaryTextBlack);
      }
    }
  }

  // ── Button bar ────────────────────────────────────────────────────────────
  ui::ButtonBar buttons("Back", "Menu", "< Yr", "Yr >");
  ui::buttonBar(renderer, theme, buttons);

  return false;
}

void exit(Core& core) {
  (void)core;
  renderer.clearScreen(THEME.backgroundColor);
  renderer.displayBuffer(EInkDisplay::HALF_REFRESH);
  LOG_INF(TAG, "Calendar app exit");
}

void renderMenu(Core& core) {
  (void)core;
  char monthLabel[24], yearLabel[24];
  snprintf(monthLabel, sizeof(monthLabel), "Month: %s", MONTH_NAMES[state.displayMonth - 1]);
  snprintf(yearLabel,  sizeof(yearLabel),  "Year: %d", static_cast<int>(state.displayYear));

  const char* items[] = {monthLabel, yearLabel};
  ui::popupMenu(renderer, THEME, "Go to", items, 2, state.menuSelected);
}

void onMenuButton(Core& core, Button btn) {
  switch (btn) {
    case Button::Up:
    case Button::Down:
      state.menuSelected = static_cast<int8_t>(1 - state.menuSelected);
      return;
    case Button::Left:
      if (state.menuSelected == 0) {
        if (--state.displayMonth < 1) { state.displayMonth = 12; state.displayYear--; }
      } else {
        state.displayYear--;
      }
      break;
    case Button::Right:
      if (state.menuSelected == 0) {
        if (++state.displayMonth > 12) { state.displayMonth = 1; state.displayYear++; }
      } else {
        state.displayYear++;
      }
      break;
    default:
      return;
  }
  saveSettings(core);
}

}  // namespace calendar_app
}  // namespace papyrix
