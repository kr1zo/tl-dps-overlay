#include "overlay.h"
#include "animation.h"
#include "skills.h"
#include "com_apartment.h"

#include <objbase.h> // IStream (required before gdiplus.h)
#include <gdiplus.h>
#include <windowsx.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "resource.h"

using namespace Gdiplus;

namespace dps
{
namespace
{

constexpr DWORD WINDOW_STYLE = WS_POPUP;
constexpr DWORD WINDOW_EX_STYLE = WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

// Layout, in logical pixels.
constexpr int DEFAULT_WIDTH = 500;
constexpr int MARGIN = 4;
constexpr int ROW_HEIGHT = 30;
constexpr int SKILL_HEIGHT = 19;
constexpr int SKILL_GAP = 5;
static_assert(SKILL_GAP < SKILL_HEIGHT); // The bottom gap must never count as a table row.
constexpr int LIST_BOTTOM_PADDING = 12;
constexpr int BAR_H = 4;
constexpr int BAR_LABEL_H = 18;
constexpr int BAR_GAP = 2;
constexpr int UNASSIGNED_HEIGHT = BAR_LABEL_H + BAR_H + BAR_GAP; // No healing bar for the remainder.
constexpr float UNASSIGNED_TEXT_SIZE = 13.0f;
constexpr double UNASSIGNED_MIN_SHARE = 0.01;
constexpr float TEXT_SIZE = 15.0f;
constexpr float DAMAGE_PERCENT_SIZE = TEXT_SIZE - 2.0f;
constexpr UINT FAST_FRAME_MS = 33;
constexpr UINT AMBIENT_FRAME_MS = 50;
constexpr UINT IDLE_FRAME_MS = 100;
constexpr double ROW_MOVE_SECONDS = 0.22;
constexpr double SKILL_EXPAND_SECONDS = 0.48;
constexpr double NUMBER_SECONDS = 0.18;
// Keep the visual pace proportional when the result's visible lifetime changes.
constexpr double DEFENSE_FLASH_SECONDS = DEFENSE_RESULT_SECONDS * 0.5;
constexpr double DEFENSE_FLASH_HOLD_SECONDS = DEFENSE_FLASH_SECONDS * 0.36;
constexpr double DEFENSE_GLINT_SECONDS = 1.4;
constexpr int DEFENSE_FRAMES = 60;
constexpr int DEFENSE_PHASES = 4;
constexpr double BUTTON_PRESS_SECONDS = 0.18;
constexpr double DPS_TREND_SAMPLE_SECONDS = 1.0;
constexpr double DPS_COLOR_SECONDS = 0.35;
constexpr int DPS_RUSH_LEVELS = 15;
constexpr double DPS_RUSH_STEP_SECONDS = 0.2;
constexpr int DPS_RUSH_STEPS = DPS_RUSH_LEVELS * 4; // Four samples per level at 20 Hz.
constexpr int DPS_RUSH_FRAMES = 20;
constexpr int DPS_RUSH_WIDTH = 24; // Only the chevrons and their dust trail occupy the left edge.
constexpr double DEATH_SLASH_SECONDS = 2.0;
constexpr int DEATH_SLASH_FRAMES = 60;
constexpr double MAX_HIT_SECONDS = 3.0;
constexpr double MAX_HIT_FADE_START = 2.59;
constexpr int MAX_HIT_FRAMES = 90;
constexpr double DPS_STABLE_CHANGE = 0.01;
constexpr double DPS_FULL_RISE_CHANGE = 0.10;
constexpr double DPS_FULL_FALL_CHANGE = 0.20;
constexpr double Q_IMPACT_SECONDS = 0.20;
constexpr double Q_RIPPLE_SECONDS = 0.55;
constexpr int Q_RIPPLE_FRAMES = 33;
constexpr float Q_RIPPLE_SIZE = 152.0f;
constexpr int Q_RIPPLE_FRAME_SIZE = 228; // Native resolution at 150% zoom.
constexpr double Q_BEAT_SECONDS = 0.45;	 // leaves 100 ms of overlap between ripples
constexpr double Q_ROTATION_SECONDS = 1.5;
constexpr double GLINT_PERIOD_SECONDS = 3.0;
constexpr double GLINT_SWEEP_SECONDS = 0.65;
constexpr double ICON_GLINT_DELAY = 0.08;
constexpr int LIQUID_FRAMES = 40;
constexpr double LIQUID_FPS = 20.0;
constexpr double LIQUID_SCROLL_PX_PER_SECOND = 32.0;
constexpr double HP_TRAIL_HOLD = 0.23;
constexpr double HP_TRAIL_FADE = 0.63;
constexpr double HP_IMPACT_THRESHOLD = 0.01;
constexpr double HP_IMPACT_COOLDOWN = 0.45;
constexpr double HP_IMPACT_WINDOW = 0.25;
constexpr double HP_AMBIENT_BEAT_SECONDS = 1.94;
constexpr int HP_IMPACT_WIDTH = 96;
constexpr float HP_IMPACT_ORIGIN = 32.0f; // Bright edge in the sprite, with room for sparks on the right.
constexpr int HP_IMPACT_FRAMES = 18;
constexpr int HP_SWEEP_FRAME = HP_IMPACT_FRAMES + 1; // The atlas has a spare edge frame before the Q sweep.
constexpr auto TEXT_STYLE = FontStyleBold;
constexpr float MESSAGE_INSET = 4.0f;
const Color WHITE_TEXT(255, 245, 248, 250);
const Color OUTLINE_COLOR(255, 14, 16, 20);
const Color ERROR_TEXT(255, 255, 92, 92); // bright, fully opaque so errors stand out
// The damage bar and the number drawn on it share the player's damage-rank colour; the
// number mixes this much white in so it stays clearly lighter than its own fill.
constexpr float DAMAGE_TEXT_LIGHTEN = 0.55f;
// Healing splits into two greens so the green total stays readable on top of its
// own green bar (worst for the top healer, whose bar is widest): the label is
// lighter than the bar fill.
const Color HEAL_TEXT_GREEN(255, 168, 240, 185);
const Color HEAL_BAR_GREEN(255, 88, 176, 104);
// One grey shared by a player who has stopped attacking (stale) and a death line,
// so "stopped" and "died" read as one muted family instead of two close greys.
const Color STALE_GRAY(255, 136, 142, 148);
const Color Q_INDICATOR_VIOLET(255, 205, 105, 255);
const Color HP_BAR_RED(255, 189, 54, 63);
const Color HP_BAR_Q_VIOLET(255, 148, 60, 205);
const Color CONTROL_ON_GREEN(255, 95, 204, 138);
const Color SORT_DPS_BLUE(255, 120, 175, 255);
const Color SORT_CRITICAL_ORANGE(255, 255, 165, 80);
const Color SORT_MAX_RED(255, 255, 92, 92);
const Color TARGET_DEFAULT_WHITE(255, 240, 242, 245);
const Color TARGET_ELITE_ORANGE(255, 255, 165, 80);
const Color TARGET_BOSS_RED(255, 255, 92, 92);
const Color DAMAGE_MELEE_RED(255, 255, 92, 92);
const Color DAMAGE_RANGED_GREEN(255, 168, 240, 185);
const Color DAMAGE_MAGIC_BLUE(255, 120, 175, 255);
const Color KILLING_BLOW_RED(255, 255, 92, 92);
const Color PANEL_BACKGROUND(200, 16, 18, 22);
const Color SPLITTER_COLOR(200, 136, 142, 148);

// list column widths include the role icon and text padding
constexpr int RANK_W = 26;
constexpr float MEMBER_W = 18.0f;
constexpr int WEAPON_ICON = 18; // each equipped-weapon icon, drawn at the name column's left edge
constexpr int WEAPON_GAP = 2;
constexpr int ICON_NAME_GAP = 2; // gap between the icons and the name text
constexpr int DPS_W = 84;		 // keep the /s suffix at the normal font size for typical values
constexpr int RANK_X = MARGIN;
constexpr int NAME_X = RANK_X + RANK_W;
constexpr int COLUMN_GAP = 4;
constexpr int SPLITTER_WIDTH = 2;
constexpr int SPLITTER_HIT_HALF_WIDTH = 10;
constexpr int BAR_W = 178; // Minimum contribution width also defines the number-cell proportions.
constexpr int CHARGE_X = NAME_X + 2 * (WEAPON_ICON + WEAPON_GAP);
constexpr int NAME_ICON_W = CHARGE_X - NAME_X + WEAPON_ICON + ICON_NAME_GAP;
constexpr int FIXED_ROW_W = NAME_X + NAME_ICON_W + 2 * COLUMN_GAP + BAR_W + DPS_W + MARGIN;
constexpr int DAMAGE_PERCENT_W = 40;	// minimum percentage cell; amounts share the remaining width
constexpr float BAR_LABEL_INSET = 3.0f; // leave room for each value's outline

constexpr int BUTTON = 20;
constexpr std::array SORT_LABELS{L"УРОН", L"ДПС", L"ХПС", L"КРИТЫ", L"МОЩНЫЕ", L"УДАРЫ", L"МАКС"};
// SortMode values index saved settings, independently of the button cycle.
constexpr std::array SORT_ORDER{SortMode::AUTO, SortMode::DPS, SortMode::HEAL, SortMode::CRITICAL, SortMode::HEAVY, SortMode::MAX_HIT, SortMode::HITS};
constexpr std::array FILTER_LABELS{L"ВСЕ", L"ПАТИ", L"РЕЙД", L"НЕЙТРАЛЫ"};
static_assert(SORT_LABELS.size() == static_cast<std::size_t>(SortMode::COUNT));
static_assert(SORT_ORDER.size() == SORT_LABELS.size());
static_assert(FILTER_LABELS.size() == static_cast<std::size_t>(PlayerFilter::COUNT));
constexpr float CONTROL_GLYPH_SIZE = 12.0f;
constexpr float CONTROL_STROKE = 2.0f;
constexpr int BUTTON_GAP = 4;
constexpr int BUTTON_EDGE = MARGIN;
constexpr int BUTTON_ROW_TOP = BUTTON_EDGE;

enum class ControlButton
{
	EXPAND,
	DEATHS,
	SCREENSHOT,
	RESET,
	SORT,
	FILTER,
	MODE,
	PIN,
	CLOSE,
	PREVIOUS_TARGET,
	NEXT_TARGET,
	COUNT
};
// Header content below the button row.
constexpr int NAME_Y = 30;	   // target name and combat timer
constexpr int NAME_ROW_H = 22; // target name/timer row height
// Reserve 99/99 even when hidden. Two 9.3 px digits plus both outlines.
constexpr int TARGET_DIGITS_W = 21;
constexpr int TARGET_SLASH_W = 12;
constexpr int TARGET_COUNTER_X = MARGIN + BUTTON;
constexpr int NEXT_TARGET_X = TARGET_COUNTER_X + 2 * TARGET_DIGITS_W + TARGET_SLASH_W;
constexpr int TARGET_NAME_X = NEXT_TARGET_X + BUTTON + 6;
constexpr int TARGET_BUTTON_Y = NAME_Y + (NAME_ROW_H - BUTTON) / 2;
constexpr RECT PREVIOUS_TARGET_RECT{MARGIN, TARGET_BUTTON_Y, MARGIN + BUTTON, TARGET_BUTTON_Y + BUTTON};
constexpr RECT NEXT_TARGET_RECT{NEXT_TARGET_X, TARGET_BUTTON_Y, NEXT_TARGET_X + BUTTON, TARGET_BUTTON_Y + BUTTON};
constexpr int DEATH_ROW_H = 20;				  // death-marker row (rank labels) height
constexpr int DEATH_ROW_GAP = 2;			  // gap between the death row and the HP bar
constexpr int DEATH_SKULL = 16;				  // death skull icon, centred in the death row
constexpr int DEATH_SKULL_GAP = 3;			  // gap between the rank digits and the skull
constexpr int HP_BAR_Y = NAME_Y + NAME_ROW_H; // 52: death-row top (also the no-row HP bar position)
constexpr int HP_BAR_H = 22;
// Embedded animation tiles keep their source size when the HP bar changes width.
constexpr int HP_TEXTURE_W = DEFAULT_WIDTH - MARGIN - DPS_W - COLUMN_GAP - MARGIN;
// The death row is always reserved once combat is shown, so the HP bar and the
// list below it never shift when the first marker appears.
constexpr int HP_BAR_Y_WITH_DEATH = HP_BAR_Y + DEATH_ROW_H + DEATH_ROW_GAP; // 74
constexpr int HEADER_HEIGHT = HP_BAR_Y_WITH_DEATH + HP_BAR_H + 4;			// 100: header with the reserved death row
constexpr float HP_PERCENT_GAP = 6.0f;
constexpr int DEFAULT_HEIGHT = 340;
constexpr int RESIZE_EDGE = MARGIN;
constexpr int MIN_ZOOM = 50;
constexpr int MAX_ZOOM = 150;
constexpr int DEFAULT_ZOOM = 100;
constexpr int ZOOM_CONTROL_W = 128;
constexpr int ZOOM_LABEL_W = 40;
constexpr int ZOOM_THUMB_RADIUS = 5;
constexpr int MIN_ZOOM_TRACK_PX = 30;
static_assert((ZOOM_CONTROL_W - ZOOM_LABEL_W - 2 * ZOOM_THUMB_RADIUS) * MIN_ZOOM >= MIN_ZOOM_TRACK_PX * 100);

int physical_extent(int logical, int zoom)
{
	const auto pixels = (static_cast<long long>(logical) * zoom + 99) / 100;

	if (pixels > std::numeric_limits<int>::max())
	{
		throw std::runtime_error("Overlay dimensions exceed Windows coordinates");
	}

	return static_cast<int>(pixels);
}

int logical_extent(int physical, int zoom)
{
	return static_cast<int>(std::min(static_cast<long long>(physical) * 100 / zoom, static_cast<long long>(std::numeric_limits<int>::max())));
}

RECT physical_rect(const RECT &logical, int zoom)
{
	return RECT{static_cast<LONG>(static_cast<long long>(logical.left) * zoom / 100), static_cast<LONG>(static_cast<long long>(logical.top) * zoom / 100), physical_extent(logical.right, zoom), physical_extent(logical.bottom, zoom)};
}

POINT logical_point(POINT physical, int zoom)
{
	return POINT{static_cast<LONG>(std::floor(static_cast<double>(physical.x) * 100 / zoom)), static_cast<LONG>(std::floor(static_cast<double>(physical.y) * 100 / zoom))};
}

int skill_table_height(std::size_t lines)
{
	return lines ? static_cast<int>(lines) * SKILL_HEIGHT + SKILL_GAP : 0;
}

struct ContributionLabels
{
	RectF percent;
	RectF damage;
	RectF healing;
};

struct Layout
{
	int width;
	int contribution_width = BAR_W;

	int dps_x() const
	{
		return width - MARGIN - DPS_W;
	}

	int bar_x() const
	{
		return dps_x() - COLUMN_GAP - contribution_width;
	}

	int name_width() const
	{
		return bar_x() - COLUMN_GAP - NAME_X;
	}

	int hp_right() const
	{
		return bar_x() + contribution_width;
	}

	ContributionLabels contribution_labels(float y, float height) const
	{
		const float scale = static_cast<float>(contribution_width) / BAR_W;
		const float percent = DAMAGE_PERCENT_W * scale;
		const float amount = (BAR_W - DAMAGE_PERCENT_W) * 0.5f * scale;
		const float x = bar_x() + BAR_LABEL_INSET;

		return {
			RectF(x, y, percent - 2.0f * BAR_LABEL_INSET, height),
			RectF(x + percent, y, amount - 2.0f * BAR_LABEL_INSET, height),
			RectF(x + percent + amount, y, amount - 2.0f * BAR_LABEL_INSET, height)};
	}

	RectF metric_cell(float y, float height) const
	{
		return RectF(static_cast<float>(dps_x()), y, DPS_W, height);
	}
};

HCURSOR window_resize_cursor(LRESULT edge)
{
	int cursor = 0;

	switch (edge)
	{
		case HTLEFT:
		case HTRIGHT:
			cursor = 32644; // IDC_SIZEWE
			break;
		case HTTOP:
		case HTBOTTOM:
			cursor = 32645; // IDC_SIZENS
			break;
		case HTTOPLEFT:
		case HTBOTTOMRIGHT:
			cursor = 32642; // IDC_SIZENWSE
			break;
		case HTTOPRIGHT:
		case HTBOTTOMLEFT:
			cursor = 32643; // IDC_SIZENESW
			break;
		default:
			return nullptr;
	}

	return LoadCursorW(nullptr, MAKEINTRESOURCEW(cursor));
}

bool splitter_hit_test(const RECT &rect, POINT point)
{
	const LONG center = rect.left + (rect.right - rect.left) / 2;
	const RECT hit{center - SPLITTER_HIT_HALF_WIDTH, rect.top, center + SPLITTER_HIT_HALF_WIDTH, rect.bottom};

	return PtInRect(&hit, point) != FALSE;
}

LRESULT resize_hit_test(POINT point, int width, int height, int edge = RESIZE_EDGE)
{
	const bool left = point.x < edge;
	const bool right = point.x >= width - edge;
	const bool top = point.y < edge;
	const bool bottom = point.y >= height - edge;

	if (top)
	{
		return left ? HTTOPLEFT : (right ? HTTOPRIGHT : HTTOP);
	}

	if (bottom)
	{
		return left ? HTBOTTOMLEFT : (right ? HTBOTTOMRIGHT : HTBOTTOM);
	}

	return left ? HTLEFT : (right ? HTRIGHT : HTCLIENT);
}

// Rounded-corner radii: a medium rounding — neither square nor a pill. The small
// controls and bars share one radius; the large unlocked backdrop gets a bigger one.
constexpr float CORNER_RADIUS = 5.0f;
constexpr float BAR_CORNER_RADIUS = BAR_H * 0.5f;
constexpr float PANEL_CORNER_RADIUS = 10.0f;

void draw_text_label(Graphics &g, const wchar_t *text, const FontFamily *family, float size, Color color, const RectF &layout, const StringFormat *format)
{
	const Font font(family, size, TEXT_STYLE, UnitPixel);
	const SolidBrush fill(color);
	const SolidBrush outline(OUTLINE_COLOR);
	constexpr float OUTLINE_OFFSETS[][2] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {0.0f, 1.0f}};

	// Use the same text layout for both passes to preserve wrapping and font fallback.
	for (const auto &[dx, dy] : OUTLINE_OFFSETS)
	{
		RectF shifted = layout;
		shifted.X += dx;
		shifted.Y += dy;
		g.DrawString(text, -1, &font, shifted, format, &outline);
	}

	g.DrawString(text, -1, &font, layout, format, &fill);
}

// Width of a single-line label at `size` in `family`, measured with the same
// GDI+ line box the outlined draw pass uses, so measured and drawn widths agree.
float measure_label(Graphics &g, const wchar_t *text, const FontFamily *family, float size)
{
	const Font font(family, size, TEXT_STYLE, UnitPixel);
	RectF bounds;
	g.MeasureString(text, -1, &font, PointF{}, &bounds);

	return bounds.Width;
}

float fit_bold_text(Graphics &g, const wchar_t *text, const FontFamily *family, float width)
{
	const Font font(family, TEXT_SIZE, TEXT_STYLE, UnitPixel);
	RectF bounds;
	g.MeasureString(text, -1, &font, PointF{}, &bounds);

	return TEXT_SIZE * std::min(1.0f, width / std::max(1.0f, bounds.Width));
}

// GDI+ StringAlignmentCenter centres the font's full line box, including the
// descent that digit-only labels never use, so a number reads high by half the
// descent — about 0.1x the font size for the embedded font. Return the downward
// shift that centres the glyph ink instead of the line box.
float center_nudge(float size)
{
	constexpr float RATIO = 0.1f;
	return size * RATIO;
}

// A rounded-rectangle path. `radius` is clamped to at most half the shorter side
// so a very small or very narrow shape degrades to a pill instead of breaking.
void rounded_rect(GraphicsPath &path, const RectF &rect, float radius)
{
	const float r = std::min(radius, std::min(rect.Width, rect.Height) * 0.5f);
	const float d = r * 2.0f;

	path.Reset();
	path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);						   // top-left
	path.AddArc(rect.GetRight() - d, rect.Y, d, d, 270.0f, 90.0f);			   // top-right
	path.AddArc(rect.GetRight() - d, rect.GetBottom() - d, d, d, 0.0f, 90.0f); // bottom-right
	path.AddArc(rect.X, rect.GetBottom() - d, d, d, 90.0f, 90.0f);			   // bottom-left
	path.CloseFigure();
}

void fill_rounded(Graphics &g, const Color &color, const RectF &rect, float radius)
{
	GraphicsPath path;
	rounded_rect(path, rect, radius);
	const SolidBrush brush(color);
	g.FillPath(&brush, &path);
}

// One bar drawn as a rounded shape: a dark track, a proportional fill clipped to
// the rounded outline (so its leading edge stays straight), and a dark outline.
void draw_rounded_bar(Graphics &g, const RectF &bar, float radius, float fraction, const Color &fill_color)
{
	GraphicsPath shape;
	rounded_rect(shape, bar, radius);

	const SolidBrush track(Color(140, 20, 22, 26));
	g.FillPath(&track, &shape);

	if (fraction > 0.0f)
	{
		const GraphicsState state = g.Save();
		g.SetClip(&shape);
		const SolidBrush fill(fill_color);
		g.FillRectangle(&fill, bar.X, bar.Y, bar.Width * fraction, bar.Height);
		g.Restore(state);
	}

	Pen border(OUTLINE_COLOR, 1.0f);
	g.DrawPath(&border, &shape);
}

std::wstring format_timer(double elapsed)
{
	const auto seconds = static_cast<std::uint64_t>(std::max(0.0, elapsed));

	return std::format(L"{:02}m {:02}s", seconds / 60, seconds % 60);
}

PointF q_center(const RectF &hp_bar)
{
	return PointF(hp_bar.GetRight() + HP_PERCENT_GAP + 6.0f, hp_bar.Y + hp_bar.Height * 0.5f);
}

void draw_q_indicator(Graphics &g, const RectF &hp_bar, Bitmap &vortex, double age, double now)
{
	const float t = static_cast<float>(std::clamp(age / Q_IMPACT_SECONDS, 0.0, 1.0));
	// Start large, push toward the viewer, then settle into the normal indicator.
	const float pulse = t < 0.25f ? 1.0f + 0.3f * (t / 0.25f) : (1.0f - t) / 0.75f;
	const float diameter = 12.0f + 12.0f * pulse;
	// The blades span 50 px of the 64 px sprite. The remaining margin holds the glow.
	const float size = diameter * (64.0f / 50.0f);
	const RectF sprite(-size * 0.5f, -size * 0.5f, size, size);
	const PointF center = q_center(hp_bar);
	// Beat age resets every pulse, but rotation must stay continuous.
	const float angle = static_cast<float>(360.0 * std::fmod(now, Q_ROTATION_SECONDS) / Q_ROTATION_SECONDS);
	const GraphicsState saved = g.Save();
	g.TranslateTransform(center.X, center.Y);
	g.RotateTransform(angle);
	g.DrawImage(&vortex, sprite);
	g.Restore(saved);
}

void draw_q_ripple(Graphics &g, const RectF &hp_bar, Bitmap &atlas, int width, int height, double age)
{
	if (age < 0.0 || age >= Q_RIPPLE_SECONDS)
	{
		return;
	}

	const PointF center = q_center(hp_bar);
	const float edge = std::min({center.X - MARGIN, width - MARGIN - center.X, center.Y - 2.0f, static_cast<float>(height) - 2.0f - center.Y});
	const float size = std::min(Q_RIPPLE_SIZE, edge * 2.0f);

	if (size <= 24.0f)
	{
		return;
	}

	// Each frame includes all three waves and their bloom. Skip missed frames on a late tick.
	const int frame = std::min(Q_RIPPLE_FRAMES - 1, static_cast<int>(age * Q_RIPPLE_FRAMES / Q_RIPPLE_SECONDS + 0.5));
	const RectF dest(center.X - size * 0.5f, center.Y - size * 0.5f, size, size);

	// The soft edges are baked in. Avoid filtering the entire translucent area on every tick.
	const GraphicsState saved = g.Save();
	g.SetInterpolationMode(InterpolationModeNearestNeighbor);
	g.SetPixelOffsetMode(PixelOffsetModeHalf);
	g.DrawImage(&atlas, dest, 0.0f, static_cast<float>(frame * Q_RIPPLE_FRAME_SIZE), Q_RIPPLE_FRAME_SIZE, Q_RIPPLE_FRAME_SIZE, UnitPixel);
	g.Restore(saved);
}

Color target_color(NpcRank rank)
{
	switch (rank)
	{
		case NpcRank::ELITE:
			return TARGET_ELITE_ORANGE;
		case NpcRank::BOSS:
			return TARGET_BOSS_RED;
		default:
			return TARGET_DEFAULT_WHITE;
	}
}

void draw_target_line(Graphics &g, const wchar_t *target, NpcRank rank, double elapsed, const FontFamily *family, const Layout &layout)
{
	const float content_width = static_cast<float>(layout.width - 2 * MARGIN);
	const std::wstring timer = format_timer(elapsed);
	Color timer_color = WHITE_TEXT;

	if (elapsed > 15 * 60)
	{
		timer_color = Color(255, 230, 112, 110);
	} else if (elapsed > 10 * 60)
	{
		timer_color = Color(255, 234, 166, 102);
	}

	// Centre on the HP slash until the controls force the label to the right.
	constexpr float TIMER_GAP = 8.0f;
	const float hp_center = (MARGIN + layout.hp_right()) * 0.5f;
	const float target_x = std::max(static_cast<float>(TARGET_NAME_X), hp_center - measure_label(g, target, family, TEXT_SIZE) * 0.5f);
	const float timer_x = layout.width - MARGIN - std::ceil(measure_label(g, timer.c_str(), family, TEXT_SIZE));
	const float target_width = timer_x - TIMER_GAP - target_x;

	StringFormat target_format(StringFormatFlagsNoWrap);
	target_format.SetTrimming(StringTrimmingEllipsisCharacter);
	target_format.SetLineAlignment(StringAlignmentCenter);
	draw_text_label(g, target, family, TEXT_SIZE, target_color(rank), RectF(target_x, NAME_Y + center_nudge(TEXT_SIZE), target_width, NAME_ROW_H), &target_format);

	StringFormat timer_format(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
	timer_format.SetAlignment(StringAlignmentFar);
	timer_format.SetLineAlignment(StringAlignmentCenter);
	draw_text_label(g, timer.c_str(), family, TEXT_SIZE, timer_color, RectF(MARGIN, NAME_Y + center_nudge(TEXT_SIZE), content_width, HP_BAR_Y - NAME_Y), &timer_format);
}

// Shared edge spacing keeps rendering and both windows' hit rectangles aligned.
RECT close_rect(int width)
{
	const int right = width - BUTTON_EDGE;

	return RECT{right - BUTTON, BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

RECT pin_rect(int width)
{
	const int right = close_rect(width).left - BUTTON_GAP;

	return RECT{right - BUTTON, BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

RECT mode_rect(int width)
{
	const int right = pin_rect(width).left - BUTTON_GAP;

	return RECT{right - BUTTON, BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

int label_button_width(const auto &labels, int width)
{
	std::size_t longest = 0;

	for (std::wstring_view label : labels)
	{
		longest = std::max(longest, label.size());
	}

	// Reclaim padding in narrow windows to keep the zoom track usable.
	constexpr int COMPACT_WIDTH = 420;
	const int padding = 14 - std::clamp((COMPACT_WIDTH - width) / 2, 0, 8);

	return static_cast<int>(longest) * 8 + padding;
}

RECT filter_rect(int width)
{
	const int right = mode_rect(width).left - BUTTON_GAP;
	const int button_width = label_button_width(FILTER_LABELS, width);

	return RECT{right - button_width, BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

RECT sort_rect(int width)
{
	const int right = filter_rect(width).left - BUTTON_GAP;
	const int button_width = label_button_width(SORT_LABELS, width);

	return RECT{right - button_width, BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

RECT expand_rect()
{
	return RECT{BUTTON_EDGE, BUTTON_ROW_TOP, BUTTON_EDGE + BUTTON, BUTTON_ROW_TOP + BUTTON};
}

RECT deaths_rect()
{
	const int left = expand_rect().right + BUTTON_GAP;

	return RECT{left, BUTTON_ROW_TOP, left + BUTTON, BUTTON_ROW_TOP + BUTTON};
}

RECT screenshot_rect()
{
	const int left = deaths_rect().right + BUTTON_GAP;

	return RECT{left, BUTTON_ROW_TOP, left + BUTTON, BUTTON_ROW_TOP + BUTTON};
}

RECT reset_rect()
{
	const int left = screenshot_rect().right + BUTTON_GAP;

	return RECT{left, BUTTON_ROW_TOP, left + BUTTON, BUTTON_ROW_TOP + BUTTON};
}

auto header_buttons(int width, bool show_cycle)
{
	const RECT previous = show_cycle ? PREVIOUS_TARGET_RECT : RECT{};
	const RECT next = show_cycle ? NEXT_TARGET_RECT : RECT{};

	return std::array{expand_rect(), deaths_rect(), screenshot_rect(), reset_rect(), sort_rect(width), filter_rect(width), mode_rect(width), pin_rect(width), close_rect(width), previous, next};
}

RECT zoom_rect(int width)
{
	constexpr int COUNTDOWN_W = 26; // Two digits and their outlines at the minimum window width.
	const int right = sort_rect(width).left - BUTTON_GAP;
	const int min_left = reset_rect().right + 2 * BUTTON_GAP + COUNTDOWN_W;

	return RECT{std::max(min_left, right - ZOOM_CONTROL_W), BUTTON_ROW_TOP, right, BUTTON_ROW_TOP + BUTTON};
}

RECT zoom_track_rect(int width)
{
	RECT rect = zoom_rect(width);
	rect.left += ZOOM_LABEL_W;
	// Leave room for the thumb at both ends without reducing the hit height.
	rect.left += ZOOM_THUMB_RADIUS;
	rect.right -= ZOOM_THUMB_RADIUS;

	return rect;
}

void draw_zoom(Graphics &g, const FontFamily *family, int width, int zoom)
{
	const RECT rect = zoom_rect(width);
	const RECT track = zoom_track_rect(width);
	const auto label = std::to_wstring(zoom) + L'%';
	StringFormat format(StringFormatFlagsNoWrap);
	format.SetLineAlignment(StringAlignmentCenter);
	const float size = DAMAGE_PERCENT_SIZE;
	draw_text_label(g, label.c_str(), family, size, WHITE_TEXT, RectF(static_cast<float>(rect.left), rect.top + center_nudge(size), ZOOM_LABEL_W, BUTTON), &format);
	const float left = static_cast<float>(track.left);
	const float y = (track.top + track.bottom) * 0.5f;
	const float thumb_x = left + static_cast<float>(track.right - track.left) * (zoom - MIN_ZOOM) / (MAX_ZOOM - MIN_ZOOM);
	const Pen rail(Color(255, 92, 102, 116), 2.0f);
	const Pen filled(Color(255, 125, 194, 232), 2.0f);
	g.DrawLine(&rail, left, y, static_cast<float>(track.right), y);
	g.DrawLine(&filled, left, y, thumb_x, y);
	const SolidBrush thumb(WHITE_TEXT);
	const Pen outline(OUTLINE_COLOR, 1.0f);
	g.FillEllipse(&thumb, thumb_x - 4.0f, y - 4.0f, 8.0f, 8.0f);
	g.DrawEllipse(&outline, thumb_x - 4.0f, y - 4.0f, 8.0f, 8.0f);
}

std::wstring grouped(std::uint64_t value)
{
	std::wstring text = std::to_wstring(value);

	for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3)
	{
		text.insert(static_cast<std::size_t>(i), 1, L' ');
	}

	return text;
}

void draw_hp_bar(Graphics &g, const CombatSummary &summary, const FontFamily *family, float bar_y, const Layout &layout, const Color &fill_color)
{
	const RectF bar(MARGIN, bar_y, static_cast<float>(layout.hp_right() - MARGIN), HP_BAR_H);

	const bool has_fraction = summary.has_target_hp && summary.target_max_hp > 0;
	const double fraction = has_fraction
								? std::min(1.0, static_cast<double>(summary.target_hp) / static_cast<double>(summary.target_max_hp))
								: 0.0;

	// Rounded bar: dark track, HP fill clipped to the rounded outline, dark border.
	draw_rounded_bar(g, bar, CORNER_RADIUS, static_cast<float>(fraction), fill_color);

	StringFormat format(StringFormatFlagsNoWrap);
	format.SetLineAlignment(StringAlignmentCenter);

	const std::wstring percent = has_fraction ? std::to_wstring(std::llround(fraction * 100.0)) + L"%" : L"—";
	format.SetAlignment(StringAlignmentFar);
	// Right-align the percent to the content edge, like the DPS column and the
	// combat timer, while leaving the shortened HP bar's right edge clear.
	const float percent_left = bar.GetRight() + HP_PERCENT_GAP;
	const RectF percent_layout(percent_left, bar.Y + center_nudge(TEXT_SIZE), layout.width - MARGIN - percent_left, bar.Height);
	draw_text_label(g, percent.c_str(), family, TEXT_SIZE, WHITE_TEXT, percent_layout, &format);
}

// Keep the slash centred independently of the two values. Draw last above the
// damage-share outlines and death-marker lines that cross the HP bar.
void draw_hp_values(Graphics &g, const CombatSummary &summary, const FontFamily *family, float bar_y, const Layout &layout)
{
	const RectF bar(MARGIN, bar_y, static_cast<float>(layout.hp_right() - MARGIN), HP_BAR_H);

	if (!summary.has_target_hp && !summary.target_max_hp)
	{
		return;
	}

	const std::wstring current = summary.has_target_hp ? grouped(summary.target_hp) : L"—";
	std::wstring maximum = summary.target_max_hp ? grouped(summary.target_max_hp) : L"—";

	if (summary.target_max_hp && !summary.target_max_hp_exact)
	{
		maximum += L'+';
	}

	StringFormat format(StringFormat::GenericTypographic());
	format.SetFormatFlags(format.GetFormatFlags() | StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
	format.SetLineAlignment(StringAlignmentCenter);
	const Font font(family, TEXT_SIZE, TEXT_STYLE, UnitPixel);
	RectF current_bounds, maximum_bounds, separator_bounds;
	g.MeasureString(current.c_str(), -1, &font, PointF{}, &format, &current_bounds);
	g.MeasureString(maximum.c_str(), -1, &font, PointF{}, &format, &maximum_bounds);
	g.MeasureString(L" / ", -1, &font, PointF{}, &format, &separator_bounds);

	// Reserve equal halves using the longer value, including the maximum's '+'.
	constexpr float LABEL_PADDING = 8.0f;
	const float width = 2.0f * std::max(current_bounds.Width, maximum_bounds.Width) + separator_bounds.Width;
	const float scale = std::min(1.0f, (bar.Width - 2.0f * LABEL_PADDING) / std::max(1.0f, width));
	const float size = TEXT_SIZE * scale;
	const float separator_width = separator_bounds.Width * scale;
	const float value_width = (bar.Width - separator_width) * 0.5f - LABEL_PADDING;
	const float y = bar.Y + center_nudge(size);
	const RectF current_layout(bar.X + LABEL_PADDING, y, value_width, bar.Height);
	const RectF separator_layout(current_layout.GetRight(), y, separator_width, bar.Height);
	const RectF maximum_layout(separator_layout.GetRight(), y, value_width, bar.Height);

	format.SetAlignment(StringAlignmentFar);
	draw_text_label(g, current.c_str(), family, size, WHITE_TEXT, current_layout, &format);
	format.SetAlignment(StringAlignmentCenter);
	draw_text_label(g, L" / ", family, size, WHITE_TEXT, separator_layout, &format);
	format.SetAlignment(StringAlignmentNear);
	draw_text_label(g, maximum.c_str(), family, size, WHITE_TEXT, maximum_layout, &format);
}

// Twelve player colours, one per rank, repeating after the twelfth. The hues are
// hand-picked so the first twelve read apart even at pastel saturation: warm and
// cool hues interleave so neighbouring ranks never collide, and the twelve cover
// the wheel without two landing in the same family. Red (~0°) and green
// (90°..150°) and their shades stay out of the set so no player colour ever reads
// as the target HP-bar red or the healing green; pink (~338°) and magenta
// (~298°) are kept because they sit clearly apart from both. The bar fill uses a
// slightly lower value than the old sweep so it reads a touch darker, and the
// number lightens it further toward white.
std::vector<Color> build_rank_palette()
{
	const auto hsv = [](double hue, double saturation, double value) {
		const double chroma = value * saturation;
		const double sector = std::fmod(hue, 360.0) / 60.0;
		const double x = chroma * (1.0 - std::abs(std::fmod(sector, 2.0) - 1.0));

		double r = 0.0, g = 0.0, b = 0.0;

		if (sector < 1.0)
		{
			r = chroma;
			g = x;
		} else if (sector < 2.0)
		{
			r = x;
			g = chroma;
		} else if (sector < 3.0)
		{
			g = chroma;
			b = x;
		} else if (sector < 4.0)
		{
			g = x;
			b = chroma;
		} else if (sector < 5.0)
		{
			r = x;
			b = chroma;
		} else
		{
			r = chroma;
			b = x;
		}

		const double m = value - chroma;
		const auto byte = [](double channel) {
			return static_cast<BYTE>(std::clamp(channel * 255.0 + 0.5, 0.0, 255.0));
		};

		return Color(255, byte(r + m), byte(g + m), byte(b + m));
	};

	constexpr double hues[] = {
		25.0,  // orange
		190.0, // cyan
		265.0, // violet
		55.0,  // yellow
		298.0, // magenta
		210.0, // azure
		72.0,  // lime
		338.0, // pink
		160.0, // mint
		40.0,  // amber
		238.0, // blue
		318.0, // magenta-pink
	};

	constexpr double BAR_SATURATION = 0.40;
	constexpr double BAR_VALUE = 0.75;

	std::vector<Color> palette;
	palette.reserve(12);

	for (const double hue : hues)
	{
		palette.push_back(hsv(hue, BAR_SATURATION, BAR_VALUE));
	}

	return palette;
}

const Color &rank_color(int rank)
{
	static const std::vector<Color> palette = build_rank_palette();
	return palette[static_cast<std::size_t>(std::max(0, rank - 1)) % palette.size()];
}

// Mix `color` toward white so a label drawn on top of its own bar fill stays
// readable while keeping the same hue.
Color lighten(const Color &color, float amount)
{
	const auto toward = [&](BYTE channel) {
		return static_cast<BYTE>(std::clamp(channel + (255.0f - channel) * amount + 0.5f, 0.0f, 255.0f));
	};
	return Color(color.GetA(), toward(color.GetR()), toward(color.GetG()), toward(color.GetB()));
}

void draw_hp_glow(Graphics &g, const RectF &bar)
{
	GraphicsPath shape;
	rounded_rect(shape, bar, CORNER_RADIUS);

	// Keep the halo outside the bar so the damage-share outlines retain their colours.
	const GraphicsState saved = g.Save();
	g.SetClip(&shape, CombineModeExclude);
	constexpr BYTE GLOW_ALPHA[] = {24, 55, 105, 175};
	constexpr float WIDTH_STEP = 2.0f * MARGIN / std::size(GLOW_ALPHA);
	float width = 2.0f * MARGIN;
	const Color color = Q_INDICATOR_VIOLET;

	for (const BYTE alpha : GLOW_ALPHA)
	{
		const Pen glow(Color(alpha, color.GetR(), color.GetG(), color.GetB()), width);
		g.DrawPath(&glow, &shape);
		width -= WIDTH_STEP;
	}

	g.Restore(saved);
	const Pen rim(lighten(color, 0.35f), 1.5f);
	g.DrawPath(&rim, &shape);
}

// Adds a rectangle outline to `path` with per-corner rounding. A sharp corner is
// just the two adjacent edges meeting at the vertex; a rounded corner is a 90° arc.
// The damage-share segments use this so only the corners that reach the HP bar's
// own rounded edge are rounded, while interior corners stay square.
void add_outline_rect(GraphicsPath &path, const RectF &rect, float radius, bool round_tl, bool round_tr, bool round_bl, bool round_br)
{
	const float r = std::min(radius, std::min(rect.Width, rect.Height) * 0.5f);
	const float d = r * 2.0f;
	const float left = rect.X;
	const float top = rect.Y;
	const float right = rect.GetRight();
	const float bottom = rect.GetBottom();

	// Edge endpoints stop at the arc tangent when their corner is rounded and run
	// all the way to the vertex otherwise. Every consecutive primitive therefore
	// shares a point, so GDI+ chains them into one closed figure without extra moves.
	const float top_x0 = round_tl ? left + r : left;
	const float top_x1 = round_tr ? right - r : right;
	const float right_y0 = round_tr ? top + r : top;
	const float right_y1 = round_br ? bottom - r : bottom;
	const float bottom_x0 = round_br ? right - r : right;
	const float bottom_x1 = round_bl ? left + r : left;
	const float left_y0 = round_bl ? bottom - r : bottom;
	const float left_y1 = round_tl ? top + r : top;

	path.AddLine(top_x0, top, top_x1, top); // top edge, also sets the figure start

	if (round_tr)
	{
		path.AddArc(right - d, top, d, d, 270.0f, 90.0f);
	}

	path.AddLine(right, right_y0, right, right_y1); // right edge

	if (round_br)
	{
		path.AddArc(right - d, bottom - d, d, d, 0.0f, 90.0f);
	}

	path.AddLine(bottom_x0, bottom, bottom_x1, bottom); // bottom edge

	if (round_bl)
	{
		path.AddArc(left, bottom - d, d, d, 90.0f, 90.0f);
	}

	path.AddLine(left, left_y0, left, left_y1); // left edge

	if (round_tl)
	{
		path.AddArc(left, top, d, d, 180.0f, 90.0f);
	}

	path.CloseFigure();
}

// Damage-share outlines on the HP bar's empty (already removed) portion. Each
// visible caster contributes one outlined, unfilled segment sized by its share of
// the target's total damage, always laid left to right in damage-rank order.
struct DamageShareSegment
{
	double start_fraction;
	double end_fraction;
	Color color;
};

// Hidden rows leave gaps at their original damage-ranked positions.
void draw_hp_damage_shares(Graphics &g, const RectF &bar, float hp_fraction, const std::vector<DamageShareSegment> &segments)
{
	if (segments.empty() || hp_fraction >= 1.0f)
	{
		return;
	}

	const float empty_start = bar.X + bar.Width * hp_fraction;
	const float empty_width = bar.Width * (1.0f - hp_fraction);

	// Keep the thin outline inside the black border, with matching outer corners.
	constexpr float INSET = 1.5f;
	const float top = bar.Y + INSET;
	const float bottom = bar.GetBottom() - INSET;
	const float corner_radius = CORNER_RADIUS - INSET;
	constexpr float SEG_GAP = 1.0f; // keep adjacent outlines from merging into one line

	for (const auto &[start_fraction, end_fraction, color] : segments)
	{
		const float x = empty_start + empty_width * static_cast<float>(std::clamp(start_fraction, 0.0, 1.0));
		const float end = empty_start + empty_width * static_cast<float>(std::clamp(end_fraction, 0.0, 1.0));
		const float width = end - x;

		if (width > SEG_GAP)
		{
			const bool first = start_fraction <= 0.0;
			// Hidden players still own the remaining portion of the bar.
			const bool on_right_edge = end_fraction >= 1.0;
			// The first segment touches the bar's rounded left edge only at 0 HP,
			// when the empty region starts at the bar's own left border.
			const bool on_left_edge = first && hp_fraction <= 0.0f;

			// The first segment otherwise starts 1 px right of the HP fill so its
			// 1 px stroke does not cover the red fill; interior boundaries keep a
			// half-gap from the neighbouring outline.
			const float left = on_left_edge ? bar.X + INSET
											: (first ? x + 1.0f : x + SEG_GAP * 0.5f);
			const float right = on_right_edge ? bar.GetRight() - INSET : end - SEG_GAP * 0.5f;

			if (right > left)
			{
				GraphicsPath outline;
				add_outline_rect(outline, RectF(left, top, right - left, bottom - top), corner_radius, on_left_edge, on_right_edge, on_left_edge, on_right_edge);
				Pen pen(color, 1.0f);
				g.DrawPath(&pen, &outline);
			}
		}
	}
}

// round halfway values up so 2,050 displays as 2.1k
std::wstring compact_value(std::uint64_t value)
{
	if (value < 1000)
	{
		return std::to_wstring(value);
	}

	struct Tier
	{
		std::uint64_t divisor;
		wchar_t suffix;
	};
	static constexpr Tier TIERS[] = {
		{1'000'000'000, L'b'},
		{1'000'000, L'm'},
		{1'000, L'k'},
	};

	for (const Tier &tier : TIERS)
	{
		if (value < tier.divisor)
		{
			continue;
		}

		const long long tenths = std::llround(static_cast<double>(value) * 10.0 / static_cast<double>(tier.divisor));
		return std::to_wstring(tenths / 10) + L'.' + std::to_wstring(tenths % 10) + tier.suffix;
	}

	return std::to_wstring(value); // unreachable: value >= 1000 always matches a tier
}

double share_fraction(std::uint64_t damage, std::uint64_t total)
{
	if (total == 0)
	{
		return 0.0;
	}

	return static_cast<double>(damage) / static_cast<double>(total);
}

bool shows_dps(SortMode mode)
{
	return mode == SortMode::AUTO || mode == SortMode::DPS;
}

SortMode cycle_sort(SortMode current, bool next)
{
	const auto it = std::find(SORT_ORDER.begin(), SORT_ORDER.end(), current);
	const auto index = static_cast<std::size_t>(it - SORT_ORDER.begin());
	const auto step = next ? 1 : SORT_ORDER.size() - 1;

	return SORT_ORDER[(index + step) % SORT_ORDER.size()];
}

double row_metric(const CasterStat &stat, SortMode mode, const SkillStat *skill = nullptr)
{
	const HitStats &attacks = skill ? skill->attacks : static_cast<const HitStats &>(stat);

	switch (mode)
	{
		case SortMode::HEAL:
			return skill ? static_cast<double>(skill->healing) / std::max(1.0, stat.healing_active_seconds) : stat.hps;
		case SortMode::CRITICAL:
			return attacks.criticalPercent();
		case SortMode::HEAVY:
			return attacks.heavyPercent();
		case SortMode::HITS:
			return static_cast<double>(attacks.hitCount());
		case SortMode::MAX_HIT:
			return static_cast<double>(attacks.peakHit());
		default:
			return skill ? static_cast<double>(skill->total()) / std::max(1.0, stat.active_seconds) : stat.dps;
	}
}

void sort_skills(CasterStat &stat, SortMode mode)
{
	// All skills share the player's clocks. Damage order is already DPS order.
	if (shows_dps(mode))
	{
		return;
	}

	std::stable_sort(stat.skills.begin(), stat.skills.end(), [&](const SkillStat &a, const SkillStat &b) {
		if (mode == SortMode::MAX_HIT)
		{
			return a.attacks.peakHit() > b.attacks.peakHit();
		}

		return row_metric(stat, mode, &a) > row_metric(stat, mode, &b);
	});
}

std::vector<CasterKey> casters_by_damage(const CombatSummary &summary)
{
	std::vector<CasterKey> order;
	order.reserve(summary.casters.size());

	for (const auto &[key, stat] : summary.casters)
	{
		order.push_back(key);
	}

	std::sort(order.begin(), order.end(), [&](const CasterKey &a, const CasterKey &b) {
		const auto left = summary.casters.at(a).damage;
		const auto right = summary.casters.at(b).damage;

		return left != right ? left > right : a < b;
	});

	return order;
}

bool matches_filter(Affiliation affiliation, PlayerFilter filter)
{
	switch (filter)
	{
		case PlayerFilter::PARTY:
			return affiliation == Affiliation::SELF || affiliation == Affiliation::PARTY;
		case PlayerFilter::RAID:
			return affiliation != Affiliation::UNKNOWN;
		case PlayerFilter::NEUTRAL:
			return affiliation == Affiliation::UNKNOWN;
		default:
			return true;
	}
}

std::vector<CasterKey> list_order(const CombatSummary &summary, std::vector<CasterKey> order, SortMode mode, PlayerFilter filter)
{
	// Keep the full damage order for colours and HP gaps, even for hidden players.
	if (filter != PlayerFilter::ALL)
	{
		std::erase_if(order, [&](const CasterKey &key) {
			return !matches_filter(summary.casters.at(key).affiliation, filter);
		});
	}

	if (mode != SortMode::AUTO)
	{
		// Equal metrics retain damage rank, then identity: no arbitrary row jitter.
		std::stable_sort(order.begin(), order.end(), [&](const CasterKey &a, const CasterKey &b) {
			if (mode == SortMode::MAX_HIT)
			{
				return summary.casters.at(a).peakHit() > summary.casters.at(b).peakHit();
			}

			return row_metric(summary.casters.at(a), mode) > row_metric(summary.casters.at(b), mode);
		});
	}

	return order;
}

std::vector<DamageShareSegment> hp_damage_segments(const CombatSummary &summary, const std::vector<CasterKey> &damage_order, std::span<const CasterKey> visible)
{
	std::vector<DamageShareSegment> segments;
	std::uint64_t accumulated_damage = 0;
	int damage_rank = 0;

	for (const auto &key : damage_order)
	{
		++damage_rank;
		const auto damage = summary.casters.at(key).damage;
		const auto start = accumulated_damage;
		accumulated_damage += damage;

		if (damage > 0 && std::find(visible.begin(), visible.end(), key) != visible.end())
		{
			segments.push_back({share_fraction(start, summary.total_damage), share_fraction(accumulated_damage, summary.total_damage), rank_color(damage_rank)});
		}
	}

	if (summary.unassigned_damage)
	{
		segments.push_back({share_fraction(accumulated_damage, summary.total_damage), 1.0, ERROR_TEXT});
	}

	return segments;
}

Color sort_color(SortMode mode)
{
	switch (mode)
	{
		case SortMode::DPS:
			return SORT_DPS_BLUE;
		case SortMode::HEAL:
			return HEAL_TEXT_GREEN;
		case SortMode::CRITICAL:
			return SORT_CRITICAL_ORANGE;
		case SortMode::HEAVY:
			return Q_INDICATOR_VIOLET;
		case SortMode::MAX_HIT:
			return SORT_MAX_RED;
		case SortMode::HITS:
			return WHITE_TEXT;
		default:
			return STALE_GRAY;
	}
}

Color filter_color(PlayerFilter filter)
{
	switch (filter)
	{
		case PlayerFilter::PARTY:
			return SORT_DPS_BLUE;
		case PlayerFilter::RAID:
			return HEAL_TEXT_GREEN;
		case PlayerFilter::NEUTRAL:
			return WHITE_TEXT;
		default:
			return STALE_GRAY;
	}
}

// The font is monospaced. Cache outlined numeric glyphs once per colour instead
// of rasterizing every changing counter five times per animation frame.
class NumericAtlas
{
public:
	void setDensity(int value)
	{
		if (density != value)
		{
			colors.clear();
			density = value;
		}
	}

	void draw(Graphics &g, const std::wstring &text, const FontFamily *family, Color color, const RectF &layout, StringAlignment alignment, float text_size = TEXT_SIZE)
	{
		if (advance == 0.0f)
		{
			Font font(family, TEXT_SIZE, TEXT_STYLE, UnitPixel);
			RectF bounds;
			g.MeasureString(L"0", 1, &font, PointF{}, StringFormat::GenericTypographic(), &bounds);
			advance = bounds.Width;
		}

		auto &atlas = colors[color.GetValue()];

		if (!atlas)
		{
			auto next = std::make_unique<Bitmap>(CELL_W * static_cast<int>(GLYPHS.size()) * density, CELL_H * density, PixelFormat32bppPARGB);

			if (next->GetLastStatus() != Ok)
			{
				throw std::runtime_error("Numeric atlas allocation failed");
			}

			Graphics paint(next.get());
			paint.Clear(Color(0, 0, 0, 0));
			paint.ScaleTransform(static_cast<float>(density), static_cast<float>(density));
			paint.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
			StringFormat format(StringFormat::GenericTypographic());
			format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
			format.SetLineAlignment(StringAlignmentCenter);

			for (std::size_t i = 0; i < GLYPHS.size(); ++i)
			{
				const wchar_t glyph[] = {GLYPHS[i], 0};
				draw_text_label(paint, glyph, family, TEXT_SIZE, color, RectF(static_cast<float>(i * CELL_W + 2), center_nudge(TEXT_SIZE), CELL_W, CELL_H), &format);
			}

			atlas = std::move(next);
		}

		const float width = advance * static_cast<float>(text.size());
		const float scale = std::min(text_size / TEXT_SIZE, (layout.Width - 2.0f) / std::max(1.0f, width));
		float x = layout.X + 1.0f;

		if (alignment == StringAlignmentFar)
		{
			x = layout.GetRight() - width * scale - 1.0f;
		} else if (alignment == StringAlignmentCenter)
		{
			x = layout.X + (layout.Width - width * scale) * 0.5f;
		}

		const float top = layout.Y + (layout.Height - CELL_H * scale) * 0.5f;

		for (wchar_t glyph : text)
		{
			const auto index = GLYPHS.find(glyph);

			if (index != std::wstring_view::npos)
			{
				g.DrawImage(atlas.get(), RectF(x - 2.0f * scale, top, CELL_W * scale, CELL_H * scale), static_cast<float>(index * CELL_W * density), 0.0f, static_cast<float>(CELL_W * density), static_cast<float>(CELL_H * density), UnitPixel);
			}

			x += advance * scale;
		}
	}

private:
	static constexpr std::wstring_view GLYPHS = L"0123456789.kmb/s%";
	static constexpr int CELL_W = 16;
	static constexpr int CELL_H = 26;
	float advance = 0.0f;
	int density = 1;
	std::map<ARGB, std::unique_ptr<Bitmap>> colors;
};

void draw_soft_glint(Graphics &g, const RectF &area, float center, float width, float slant, Color peak)
{
	const float left = center - width * 0.5f;
	const float slope = slant / area.Height;
	const float dx = width / (1.0f + slope * slope);
	// Align the gradient perpendicular to the slanted band so both edges fade to zero.
	LinearGradientBrush light(PointF(left, area.Y), PointF(left + dx, area.Y + dx * slope), Color(0, peak.GetR(), peak.GetG(), peak.GetB()), peak);
	light.SetBlendBellShape(0.5f);
	const PointF band[] = {{left, area.Y}, {left + width, area.Y}, {left + width - slant, area.GetBottom()}, {left - slant, area.GetBottom()}};
	g.FillPolygon(&light, band, 4);
}

void draw_bar_glint(Graphics &g, const RectF &bar, float fraction, double phase)
{
	if (fraction <= 0.0f || phase >= GLINT_SWEEP_SECONDS)
	{
		return;
	}

	const float filled_width = bar.Width * fraction;
	constexpr float BAND_WIDTH = 24.0f;
	const float x = bar.X - BAND_WIDTH + static_cast<float>(phase / GLINT_SWEEP_SECONDS) * (filled_width + 2.0f * BAND_WIDTH);
	GraphicsPath shape;
	rounded_rect(shape, bar, BAR_CORNER_RADIUS);
	const GraphicsState saved = g.Save();
	g.SetClip(&shape, CombineModeIntersect);
	g.SetClip(RectF(bar.X, bar.Y, filled_width, bar.Height), CombineModeIntersect);
	draw_soft_glint(g, bar, x + BAND_WIDTH * 0.5f, BAND_WIDTH, 6.0f, Color(108, 255, 255, 255));
	g.Restore(saved);
}

std::wstring damage_percentage(double share)
{
	return std::to_wstring(std::lround(share * 100.0)) + L'%';
}

void draw_contributions(Graphics &g, const FontFamily *family, const CasterStat &stat, std::uint64_t total_damage, std::uint64_t total_healing, Color player_color, float row_y, NumericAtlas &numbers, double glint_phase, double damage_share, const Layout &layout, float damage_size = TEXT_SIZE)
{
	const RectF damage_bar(static_cast<float>(layout.bar_x()), row_y + BAR_LABEL_H, static_cast<float>(layout.contribution_width), static_cast<float>(BAR_H));
	const RectF heal_bar(damage_bar.X, damage_bar.Y + BAR_H + BAR_GAP, damage_bar.Width, damage_bar.Height);
	const float damage_fraction = static_cast<float>(std::clamp(share_fraction(stat.damage, total_damage), 0.0, 1.0));
	const float heal_fraction = static_cast<float>(std::clamp(share_fraction(stat.healing, total_healing), 0.0, 1.0));
	draw_rounded_bar(g, damage_bar, BAR_CORNER_RADIUS, damage_fraction, player_color);
	draw_bar_glint(g, damage_bar, damage_fraction, glint_phase);
	const Color damage_text = lighten(player_color, DAMAGE_TEXT_LIGHTEN);
	const auto labels = layout.contribution_labels(row_y, BAR_LABEL_H);
	numbers.draw(g, compact_value(stat.damage), family, damage_text, labels.damage, StringAlignmentNear, damage_size);
	numbers.draw(g, damage_percentage(damage_share), family, damage_text, labels.percent, StringAlignmentNear, DAMAGE_PERCENT_SIZE);

	if (stat.healing > 0)
	{
		draw_rounded_bar(g, heal_bar, BAR_CORNER_RADIUS, heal_fraction, HEAL_BAR_GREEN);
		draw_bar_glint(g, heal_bar, heal_fraction, glint_phase < 0.08 ? GLINT_PERIOD_SECONDS : glint_phase - 0.08);
		numbers.draw(g, compact_value(stat.healing), family, HEAL_TEXT_GREEN, labels.healing, StringAlignmentFar);
	}
}

std::wstring utf8_to_wide(const std::string &text)
{
	if (text.empty())
	{
		return {};
	}

	const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);

	if (needed <= 0)
	{
		return {};
	}

	std::wstring result(static_cast<std::size_t>(needed), L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), needed);

	return result;
}

std::wstring overlay_message(const std::wstring &body, CaptureMode mode, const std::string &recording, bool large_scale)
{
	std::wstring message;
	const auto append = [&](std::wstring_view text) {
		if (text.empty())
		{
			return;
		}

		if (!message.empty())
		{
			message += L'\n';
		}

		message += text;
	};

	// Mode notices are rebuilt every frame from the current view.
	if (mode == CaptureMode::RawSocket)
	{
		append(L"Безопасный режим отключён.\nОверлей работает, но для безопасности вы можете сменить режим кнопкой со щитом вверху.");
	}

	append(utf8_to_wide(recording));

	if (large_scale)
	{
		append(L"Массовый бой: часть урона может быть пропущена.");
	}

	append(body);

	return message;
}

// Draw a pen stroke twice: first in OUTLINE_COLOR 2 px wider, then in the icon
// colour. The extra width spreads 1 px on each side, producing the same near-black
// 1 px outline the text glyphs carry, so every control reads as an outlined glyph.
void outlined_stroke(const std::function<void(const Pen &)> &draw, float width, const Color &color)
{
	Pen outline(OUTLINE_COLOR, width + 2.0f);
	outline.SetStartCap(LineCapRound);
	outline.SetEndCap(LineCapRound);
	draw(outline);

	Pen fg(color, width);
	fg.SetStartCap(LineCapRound);
	fg.SetEndCap(LineCapRound);
	draw(fg);
}

// Fill a closed shape with the same 1 px near-black outline: four 1 px offset
// copies in OUTLINE_COLOR, then the icon colour on top — mirroring draw_text_label.
void outlined_fill(Graphics &g, const std::function<void(const SolidBrush &)> &fill, const Color &color)
{
	const SolidBrush outline(OUTLINE_COLOR);
	const SolidBrush fg(color);
	constexpr float OUTLINE_OFFSETS[][2] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {0.0f, 1.0f}};

	for (const auto &[dx, dy] : OUTLINE_OFFSETS)
	{
		const GraphicsState state = g.Save();
		g.TranslateTransform(dx, dy);
		fill(outline);
		g.Restore(state);
	}

	fill(fg);
}

void draw_screenshot_icon(Graphics &g, int left, int top)
{
	const float cx = static_cast<float>(left) + BUTTON * 0.5f;
	const float cy = static_cast<float>(top) + BUTTON * 0.5f;
	const PointF body[] = {{cx - 6.0f, cy - 3.0f}, {cx - 3.0f, cy - 3.0f}, {cx - 2.0f, cy - 5.0f}, {cx + 2.0f, cy - 5.0f}, {cx + 3.0f, cy - 3.0f}, {cx + 6.0f, cy - 3.0f}, {cx + 6.0f, cy + 5.0f}, {cx - 6.0f, cy + 5.0f}};

	outlined_stroke([&](const Pen &p) {
		g.DrawPolygon(&p, body, 8);
		g.DrawEllipse(&p, cx - 2.0f, cy - 1.0f, 4.0f, 4.0f);
	}, 1.5f, Color(255, 205, 210, 215));
}

void draw_button_label(Graphics &g, const FontFamily *family, const RECT &bounds, const wchar_t *label, Color color)
{
	StringFormat format(StringFormatFlagsNoWrap);
	format.SetAlignment(StringAlignmentCenter);
	format.SetLineAlignment(StringAlignmentCenter);
	const float available = static_cast<float>(bounds.right - bounds.left - 4);
	const float size = std::min(DAMAGE_PERCENT_SIZE, fit_bold_text(g, label, family, available));
	const RectF rect(static_cast<float>(bounds.left), bounds.top + center_nudge(size), static_cast<float>(bounds.right - bounds.left), static_cast<float>(bounds.bottom - bounds.top));
	draw_text_label(g, label, family, size, color, rect, &format);
}

void draw_reset_icon(Graphics &g, int left, int top)
{
	const float cx = static_cast<float>(left) + BUTTON / 2.0f;
	const float cy = static_cast<float>(top) + BUTTON / 2.0f;
	const float r = (CONTROL_GLYPH_SIZE - CONTROL_STROKE) * 0.5f;
	const Color color(255, 205, 210, 215);

	// The clockwise tangent points into the right-hand gap, keeping the head distinct.
	outlined_stroke([&](const Pen &p) {
		g.DrawArc(&p, cx - r, cy - r, 2.0f * r, 2.0f * r, 45.0f, 270.0f);
	}, CONTROL_STROKE, color);

	const PointF head[] = {
		PointF(cx + 5.0f, cy - 1.0f),
		PointF(cx + 0.5f, cy - 1.5f),
		PointF(cx + 4.5f, cy - 5.5f),
	};
	outlined_fill(g, [&](const SolidBrush &b) {
		g.FillPolygon(&b, head, 3);
	}, color);
}

void draw_lock_icon(Graphics &g, int left, int top, bool locked)
{
	const float cx = static_cast<float>(left) + BUTTON * 0.5f;
	const float cy = static_cast<float>(top) + BUTTON * 0.5f;
	const Color color = locked ? Color(255, 255, 210, 80) : Color(255, 225, 230, 235);

	outlined_stroke([&](const Pen &p) {
		g.DrawLine(&p, cx - 3.0f, cy + 1.0f, cx - 3.0f, cy - 2.0f);
		g.DrawArc(&p, cx - 3.0f, cy - 5.0f, 6.0f, 6.0f, 180.0f, locked ? 180.0f : 135.0f);

		if (locked)
		{
			g.DrawLine(&p, cx + 3.0f, cy - 2.0f, cx + 3.0f, cy + 1.0f);
		}

		g.DrawRectangle(&p, cx - 5.0f, cy, 10.0f, 5.0f);
	}, CONTROL_STROKE, color);

	const SolidBrush fill(color);
	g.FillRectangle(&fill, cx - 0.5f, cy + 2.0f, 1.0f, 1.0f);
}

void draw_close_icon(Graphics &g, int left, int top)
{
	const float cx = static_cast<float>(left) + BUTTON * 0.5f;
	const float cy = static_cast<float>(top) + BUTTON * 0.5f;
	const Color color(255, 230, 100, 100);

	outlined_stroke([&](const Pen &p) {
		g.DrawLine(&p, cx - 5.0f, cy - 5.0f, cx + 5.0f, cy + 5.0f);
		g.DrawLine(&p, cx + 5.0f, cy - 5.0f, cx - 5.0f, cy + 5.0f);
	}, CONTROL_STROKE, color);
}

void draw_cycle_icon(Graphics &g, const RECT &button, bool next)
{
	const Color color(255, 205, 210, 215);
	const float cx = (button.left + button.right) * 0.5f;
	const float cy = (button.top + button.bottom) * 0.5f;
	constexpr float R = CONTROL_GLYPH_SIZE * 0.5f;
	const float tip = next ? R : -R;

	PointF triangle[3] = {
		PointF(cx - tip, cy - R),
		PointF(cx - tip, cy + R),
		PointF(cx + tip, cy),
	};
	outlined_fill(g, [&](const SolidBrush &b) {
		g.FillPolygon(&b, triangle, 3);
	}, color);
}

void draw_expand_icon(Graphics &g, const RECT &button, bool expanded)
{
	const float x = (button.left + button.right) * 0.5f;
	const float y = (button.top + button.bottom) * 0.5f;
	const Pen stroke(expanded ? SORT_DPS_BLUE : WHITE_TEXT, 1.8f);

	for (const float offset : {-2.5f, 2.5f})
	{
		const float top = y + offset - 2.0f;
		const PointF points[] = {{x - 5, top}, {x, top + 4}, {x + 5, top}};
		g.DrawLines(&stroke, points, 3);
	}
}

void draw_mode_icon(Graphics &g, int left, int top, CaptureMode mode)
{
	const float cx = static_cast<float>(left) + BUTTON * 0.5f;
	const float cy = static_cast<float>(top) + BUTTON * 0.5f;

	// One shield shape for both capture modes: the checkmark marks the default
	// Npcap state, while raw socket keeps the same shield in grey without it.
	const bool npcap = (mode == CaptureMode::Npcap);
	GraphicsPath shield;
	shield.AddLine(cx, cy - 6.0f, cx + 4.5f, cy - 4.5f);
	shield.AddBezier(cx + 4.5f, cy - 4.5f, cx + 4.5f, cy + 1.5f, cx + 3.5f, cy + 4.0f, cx, cy + 6.0f);
	shield.AddBezier(cx, cy + 6.0f, cx - 3.5f, cy + 4.0f, cx - 4.5f, cy + 1.5f, cx - 4.5f, cy - 4.5f);
	shield.CloseFigure();
	outlined_fill(g, [&](const SolidBrush &fill) {
		g.FillPath(&fill, &shield);
	}, npcap ? Color(255, 44, 125, 77) : Color(255, 100, 110, 120));
	const Pen rim(npcap ? CONTROL_ON_GREEN : Color(255, 159, 170, 181), 1.2f);
	g.DrawPath(&rim, &shield);

	if (npcap)
	{
		const PointF check[] = {{cx - 2.5f, cy}, {cx - 0.5f, cy + 2.0f}, {cx + 2.5f, cy - 1.5f}};
		const Pen tick(Color(255, 187, 240, 204), 1.2f);
		g.DrawLines(&tick, check, 3);
	}
}

// These assets already carry their colours and outlines; no extra tint pass is needed.
void draw_icon(Graphics &g, Gdiplus::Bitmap *bitmap, int left, int top, int size)
{
	if (!bitmap)
	{
		return;
	}

	const INT w = static_cast<INT>(bitmap->GetWidth());
	const INT h = static_cast<INT>(bitmap->GetHeight());
	const Rect dest(left, top, size, size);
	g.DrawImage(bitmap, dest, 0, 0, w, h, UnitPixel);
}

void draw_deaths_icon(Graphics &g, Bitmap *skull, bool open)
{
	const RECT button = deaths_rect();
	constexpr int inset = (BUTTON - DEATH_SKULL) / 2;
	const Rect dest(button.left + inset, button.top + inset, DEATH_SKULL, DEATH_SKULL);
	ColorMatrix tint = {};
	tint.m[0][0] = tint.m[1][1] = tint.m[2][2] = open ? 1.0f : 0.55f;
	tint.m[3][3] = tint.m[4][4] = 1.0f;
	ImageAttributes attributes;
	attributes.SetColorMatrix(&tint);
	g.DrawImage(skull, dest, 0, 0, skull->GetWidth(), skull->GetHeight(), UnitPixel, &attributes);
}

struct DeathLabel
{
	std::wstring text;
	float x = 0.0f;
	float text_width = 0.0f;
	float width = 0.0f;
	bool skull = false;
	bool left = false;
};

// Prefer independent numbers over decoration. Keeping every possible last
// placement lets a later marker move its neighbour left instead of merging it.
std::vector<DeathLabel> layout_death_labels(Graphics &g, const std::vector<std::pair<float, int>> &markers, const FontFamily *family, const RectF &bar, bool has_skull)
{
	if (markers.empty())
	{
		return {};
	}

	constexpr float GAP = 3.0f; // includes the text outline and separation from ticks
	std::vector<std::size_t> sorted(markers.size());

	for (std::size_t i = 0; i < sorted.size(); ++i)
	{
		sorted[i] = i;
	}

	std::stable_sort(sorted.begin(), sorted.end(), [&](auto a, auto b) {
		return markers[a].first < markers[b].first;
	});

	struct Placement
	{
		DeathLabel label;
		// Lexicographic score: fewer merges, more skulls, tighter groups, right side.
		std::tuple<int, int, float, int> score;
		int previous = -1;
	};
	std::vector<Placement> placements;
	std::vector<std::vector<int>> ending(markers.size() + 1);
	const auto text_width = [&](const std::wstring &text) {
		return std::ceil(measure_label(g, text.c_str(), family, TEXT_SIZE)) + 2.0f;
	};

	// Adding another comma and rank can only widen a group. Once it overflows,
	// no later group starting here or earlier can fit, even without a skull.
	std::size_t first_possible = 0;

	for (std::size_t end = 1; end <= sorted.size(); ++end)
	{
		while (first_possible != 0 && first_possible < end && ending[first_possible].empty())
		{
			++first_possible;
		}

		if (first_possible == end)
		{
			break;
		}

		for (std::size_t first = first_possible; first < end; ++first)
		{
			if (first != 0 && ending[first].empty())
			{
				continue;
			}

			std::vector<std::size_t> chronology(sorted.begin() + first, sorted.begin() + end);
			std::sort(chronology.begin(), chronology.end());
			std::wstring text;

			for (auto index : chronology)
			{
				text += (text.empty() ? L"" : L",") + std::to_wstring(markers[index].second);
			}

			const float digits = text_width(text);

			if (digits > bar.Width)
			{
				first_possible = first + 1;
				continue;
			}

			const float first_x = std::round(markers[sorted[first]].first);
			const float last_x = std::round(markers[sorted[end - 1]].first);

			for (bool with_skull : {true, false})
			{
				if (with_skull && !has_skull)
				{
					continue;
				}

				const float width = digits + (with_skull ? DEATH_SKULL_GAP + DEATH_SKULL : 0);

				if (width > bar.Width)
				{
					continue;
				}

				for (bool left : {false, true})
				{
					const float x = std::clamp(left ? first_x - GAP - width : last_x + GAP, bar.X, bar.GetRight() - width);
					Placement candidate{{text, x, digits, width, with_skull, left}, {static_cast<int>(end - first - 1), with_skull ? -1 : 0, last_x - first_x, left ? 1 : 0}};
					bool found = first == 0;

					for (int previous : ending[first])
					{
						const auto &prior = placements[previous];

						if (prior.label.x + prior.label.width + GAP > x)
						{
							continue;
						}

						const auto &[merges, skulls, span, sides] = prior.score;
						const auto score = std::make_tuple(merges + static_cast<int>(end - first - 1), skulls - static_cast<int>(with_skull), span + last_x - first_x, sides + static_cast<int>(left));

						if (!found || score < candidate.score)
						{
							candidate.score = score;
							candidate.previous = previous;
							found = true;
						}
					}

					if (found)
					{
						ending[end].push_back(static_cast<int>(placements.size()));
						placements.push_back(std::move(candidate));
					}
				}
			}
		}
	}

	std::vector<DeathLabel> labels;

	if (!ending.back().empty())
	{
		int best = *std::min_element(ending.back().begin(), ending.back().end(), [&](int a, int b) {
			return placements[a].score < placements[b].score;
		});

		while (best >= 0)
		{
			labels.push_back(placements[best].label);
			best = placements[best].previous;
		}

		std::reverse(labels.begin(), labels.end());
	} else
	{
		// A full wipe can exceed the entire row even without icons. Keep the font
		// readable and report omitted ranks explicitly rather than clipping them.
		std::wstring prefix;
		DeathLabel label;
		label.skull = has_skull;

		for (std::size_t count = 0; count < markers.size(); ++count)
		{
			const std::wstring text = prefix + (prefix.empty() ? L"" : L" ") + L"+" + std::to_wstring(markers.size() - count);
			const float digits = text_width(text);
			const float width = digits + (has_skull ? DEATH_SKULL_GAP + DEATH_SKULL : 0);

			if (width > bar.Width)
			{
				break;
			}

			label = {text, std::clamp(markers.front().first + GAP, bar.X, bar.GetRight() - width), digits, width, has_skull, false};
			prefix += (prefix.empty() ? L"" : L",") + std::to_wstring(markers[count].second);
		}

		labels.push_back(std::move(label));
	}

	return labels;
}

std::optional<int> death_slash_frame(const CombatSummary &summary, const DeathMark &mark)
{
	// A rank change or a late profile must not restart a historical death.
	const double age = summary.snapshot_seconds - mark.seconds;

	if (summary.suspended || age < 0.0 || age >= DEATH_SLASH_SECONDS)
	{
		return std::nullopt;
	}

	return static_cast<int>(age * DEATH_SLASH_FRAMES / DEATH_SLASH_SECONDS);
}

struct DeathLayout
{
	std::vector<std::pair<float, int>> markers;
	std::vector<DeathLabel> labels;
	float x = 0;
	float width = 0;
	int zoom = 0;
};

void draw_death_markers(Graphics &g, const DeathLayout &layout, const FontFamily *family, const RectF &bar, float row_y, int row_h, Gdiplus::Bitmap *skull)
{
	Pen pen(STALE_GRAY, 2.0f);
	pen.SetStartCap(LineCapRound);
	pen.SetEndCap(LineCapRound);

	for (const auto &[x, rank] : layout.markers)
	{
		const float line_x = std::round(x);
		// Extend beside the rank label so its HP tick remains easy to follow.
		g.DrawLine(&pen, line_x, row_y, line_x, bar.GetBottom());
	}

	StringFormat format(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
	format.SetLineAlignment(StringAlignmentCenter);

	for (const auto &label : layout.labels)
	{
		const float icon_space = label.skull ? static_cast<float>(DEATH_SKULL_GAP + DEATH_SKULL) : 0.0f;
		const float text_x = label.x + (label.left ? icon_space : 0);
		draw_text_label(g, label.text.c_str(), family, TEXT_SIZE, WHITE_TEXT, RectF(text_x + 1.0f, row_y + center_nudge(TEXT_SIZE), label.text_width, static_cast<float>(row_h)), &format);

		if (label.skull)
		{
			const int skull_x = static_cast<int>(label.left ? label.x : label.x + label.text_width + DEATH_SKULL_GAP);
			draw_icon(g, skull, skull_x, static_cast<int>(row_y) + (row_h - DEATH_SKULL) / 2, DEATH_SKULL);
		}
	}
}

enum class RoleIcon
{
	TANK,
	HEALER,
	DAMAGE
};

RoleIcon role_for(const WeaponPair &weapons)
{
	const auto has = [&](WeaponType type) {
		const auto id = static_cast<std::uint8_t>(type);
		return weapons.first == id || weapons.second == id;
	};

	if (has(WeaponType::SWORD_AND_SHIELD) && (has(WeaponType::GREATSWORD) || has(WeaponType::WAND)))
	{
		return RoleIcon::TANK;
	}

	if (has(WeaponType::WAND) && has(WeaponType::LONGBOW))
	{
		return RoleIcon::HEALER;
	}

	return RoleIcon::DAMAGE;
}

Color role_color(RoleIcon role)
{
	switch (role)
	{
		case RoleIcon::TANK:
			return Color(255, 120, 175, 255); // lighter blue
		case RoleIcon::HEALER:
			return Color(255, 120, 240, 150); // lighter green
		case RoleIcon::DAMAGE:
			return Color(255, 255, 140, 140); // lighter red
	}

	return WHITE_TEXT;
}

void draw_weapon_icon(Graphics &g, Gdiplus::Bitmap *bitmap, int left, int top, Color color)
{
	if (!bitmap)
	{
		return;
	}

	// Tint the weapon to the role color while preserving its shading: bright
	// highlights stay bright and the source's dark edges/internal lines stay dark,
	// so each weapon reads as an outlined glyph instead of a flat silhouette.
	const float cr = static_cast<float>(color.GetR()) / 255.0f;
	const float cg = static_cast<float>(color.GetG()) / 255.0f;
	const float cb = static_cast<float>(color.GetB()) / 255.0f;

	// Map source luminance (Rec.601) onto [floor, 1.0] of the role color so the
	// darkest source pixels become a darker role shade, never pure black.
	constexpr float floor = 0.45f;
	constexpr float slope = 0.55f;

	// GDI+ multiplies a row vector [R,G,B,A,1] by this matrix, so the translation
	// (the floor) sits in the last row.
	ColorMatrix tint = {
		cr * slope * 0.299f,
		cg * slope * 0.299f,
		cb * slope * 0.299f,
		0.0f,
		0.0f,
		cr * slope * 0.587f,
		cg * slope * 0.587f,
		cb * slope * 0.587f,
		0.0f,
		0.0f,
		cr * slope * 0.114f,
		cg * slope * 0.114f,
		cb * slope * 0.114f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		1.0f,
		0.0f,
		cr * floor,
		cg * floor,
		cb * floor,
		0.0f,
		1.0f,
	};

	ImageAttributes tint_attr;
	tint_attr.SetColorMatrix(&tint, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);

	// A near-black outline, matching the text, keeps the icon readable on a light
	// background: draw the silhouette solid OUTLINE_COLOR shifted 1 px in each
	// cardinal direction, then the colored icon on top.
	const float or_ = static_cast<float>(OUTLINE_COLOR.GetR()) / 255.0f;
	const float og_ = static_cast<float>(OUTLINE_COLOR.GetG()) / 255.0f;
	const float ob_ = static_cast<float>(OUTLINE_COLOR.GetB()) / 255.0f;
	ColorMatrix outline = {
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		0.0f,
		1.0f,
		0.0f,
		or_,
		og_,
		ob_,
		0.0f,
		1.0f,
	};

	ImageAttributes outline_attr;
	outline_attr.SetColorMatrix(&outline, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);

	const INT w = static_cast<INT>(bitmap->GetWidth());
	const INT h = static_cast<INT>(bitmap->GetHeight());
	constexpr int OFF[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};

	for (const auto &[dx, dy] : OFF)
	{
		const Rect outline_dest(left + dx, top + dy, WEAPON_ICON, WEAPON_ICON);
		g.DrawImage(bitmap, outline_dest, 0, 0, w, h, UnitPixel, &outline_attr);
	}

	const Rect dest(left, top, WEAPON_ICON, WEAPON_ICON);
	g.DrawImage(bitmap, dest, 0, 0, w, h, UnitPixel, &tint_attr);
}

// Settings persist under LOCALAPPDATA instead of HKCU so the overlay leaves no
// identifiable registry key; the values survive restarts and the location is neutral.
std::wstring settings_path()
{
	std::wstring path(MAX_PATH, L'\0');
	const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path.data(), static_cast<DWORD>(path.size()));

	if (!length || length >= path.size())
	{
		return {};
	}

	path.resize(length);
	path += L"\\overlay_window\\settings.cfg";
	return path;
}

// Optional trailing values keep older configs compatible: mode, reserved DoT field, size, zoom, column, sort, filter.
struct Settings
{
	int x = 24;
	int y = 24;
	bool locked = false;
	CaptureMode mode = CaptureMode::Npcap;
	int reserved_dot = 0;
	int width = DEFAULT_WIDTH;
	int height = DEFAULT_HEIGHT;
	int zoom = DEFAULT_ZOOM;
	int contribution_width = BAR_W;
	SortMode sort = SortMode::AUTO;
	PlayerFilter filter = PlayerFilter::ALL;
};

// The capture thread's startup fallback can overlap window-thread setting changes.
std::mutex settings_mutex;

bool read_settings(Settings &settings)
{
	const std::wstring path = settings_path();

	if (path.empty())
	{
		return false;
	}

	const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

	if (file == INVALID_HANDLE_VALUE)
	{
		return false;
	}

	char buffer[128];
	DWORD read = 0;
	const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
	CloseHandle(file);

	if (!ok)
	{
		return false;
	}

	buffer[read] = '\0';
	int parsed_x = 0, parsed_y = 0, parsed_locked = 0, parsed_mode = 0, parsed_dot = 0;
	long long parsed_width = DEFAULT_WIDTH, parsed_height = DEFAULT_HEIGHT;
	long long parsed_zoom = DEFAULT_ZOOM;
	long long parsed_contribution_width = BAR_W;
	long long parsed_sort = 0, parsed_filter = 0;
	const int count = sscanf_s(buffer, "%d %d %d %d %d %lld %lld %lld %lld %lld %lld", &parsed_x, &parsed_y, &parsed_locked, &parsed_mode, &parsed_dot, &parsed_width, &parsed_height, &parsed_zoom, &parsed_contribution_width, &parsed_sort, &parsed_filter);

	if (count < 3)
	{
		return false;
	}

	settings.x = parsed_x;
	settings.y = parsed_y;
	settings.locked = parsed_locked != 0;
	settings.mode = (count >= 4 && parsed_mode == 1) ? CaptureMode::RawSocket : CaptureMode::Npcap;
	settings.reserved_dot = parsed_dot;
	settings.width = static_cast<int>(std::clamp(parsed_width, 1LL, static_cast<long long>(std::numeric_limits<int>::max())));
	settings.height = static_cast<int>(std::clamp(parsed_height, 1LL, static_cast<long long>(std::numeric_limits<int>::max())));
	settings.zoom = static_cast<int>(std::clamp(parsed_zoom, static_cast<long long>(MIN_ZOOM), static_cast<long long>(MAX_ZOOM)));
	settings.contribution_width = static_cast<int>(std::clamp(parsed_contribution_width, static_cast<long long>(BAR_W), static_cast<long long>(std::numeric_limits<int>::max())));
	settings.sort = parsed_sort >= 0 && parsed_sort < static_cast<long long>(SortMode::COUNT) ? static_cast<SortMode>(parsed_sort) : SortMode::AUTO;
	settings.filter = parsed_filter >= 0 && parsed_filter < static_cast<long long>(PlayerFilter::COUNT) ? static_cast<PlayerFilter>(parsed_filter) : PlayerFilter::ALL;
	return true;
}

void write_settings(const Settings &settings)
{
	const std::wstring path = settings_path();

	if (path.empty())
	{
		return;
	}

	const std::wstring directory = path.substr(0, path.find_last_of(L'\\'));
	CreateDirectoryW(directory.c_str(), nullptr); // already-exists is fine

	const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

	if (file == INVALID_HANDLE_VALUE)
	{
		return;
	}

	char buffer[128];
	const int length = std::snprintf(buffer, sizeof(buffer), "%d %d %d %d %d %d %d %d %d %d %d", settings.x, settings.y, settings.locked ? 1 : 0, settings.mode == CaptureMode::RawSocket ? 1 : 0, settings.reserved_dot, settings.width, settings.height, settings.zoom, settings.contribution_width, static_cast<int>(settings.sort), static_cast<int>(settings.filter));
	DWORD written = 0;
	WriteFile(file, buffer, static_cast<DWORD>(length), &written, nullptr);
	CloseHandle(file);
}

POINT load_window_position()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	POINT pos{settings.x, settings.y};

	// recover the controls after a monitor is unplugged
	const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
	const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
	const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
	const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

	if (pos.x < vx || pos.x >= vx + vw || pos.y < vy || pos.y >= vy + vh)
	{
		pos = POINT{24, 24};
	}

	return pos;
}

SIZE load_window_size()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);

	return SIZE{settings.width, settings.height};
}

int load_zoom()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);

	return settings.zoom;
}

int load_contribution_width()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);

	return settings.contribution_width;
}

void save_window_geometry(const RECT &rect, int zoom, int contribution_width)
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	settings.x = rect.left;
	settings.y = rect.top;
	settings.width = rect.right - rect.left;
	settings.height = rect.bottom - rect.top;
	settings.zoom = zoom;
	settings.contribution_width = contribution_width;
	write_settings(settings);
}

// Restores the drag-lock state; unlocked on first run so the overlay can be dragged.
bool load_locked()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	return settings.locked;
}

void save_locked(bool locked)
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	settings.locked = locked;
	write_settings(settings);
}

CaptureMode load_mode()
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	return settings.mode;
}

void save_mode(CaptureMode mode)
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	settings.mode = mode;
	write_settings(settings);
}

void load_list_settings(SortMode &sort, PlayerFilter &filter)
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);

	sort = settings.sort;
	filter = settings.filter;
}

void save_list_settings(SortMode sort, PlayerFilter filter)
{
	std::lock_guard lock(settings_mutex);
	Settings settings;
	read_settings(settings);
	settings.sort = sort;
	settings.filter = filter;
	write_settings(settings);
}

std::vector<std::uint8_t> load_resource(int id)
{
	// RT_RCDATA resolves to the ANSI form without UNICODE; use the wide form.
	const auto type = MAKEINTRESOURCEW(10);
	const HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), type);

	if (!res)
	{
		return {};
	}

	const HGLOBAL handle = LoadResource(nullptr, res);

	if (!handle)
	{
		return {};
	}

	const void *data = LockResource(handle);
	const DWORD size = SizeofResource(nullptr, res);

	if (!data || !size)
	{
		return {};
	}

	const auto *begin = static_cast<const std::uint8_t *>(data);

	return std::vector<std::uint8_t>(begin, begin + size);
}

// Resource id per WeaponType (index 0 unused).
constexpr int WEAPON_RESOURCE[] = {
	0,
	IDR_WEAPON_DAGGER,
	IDR_WEAPON_SWORD,
	IDR_WEAPON_SWORD2H,
	IDR_WEAPON_STAFF,
	IDR_WEAPON_BOW,
	IDR_WEAPON_CROSSBOW,
	IDR_WEAPON_WAND,
	IDR_WEAPON_SPEAR,
	IDR_WEAPON_ORB,
};

static_assert(std::size(WEAPON_RESOURCE) == MAX_WEAPON_ID + 1);

constexpr int CHARGE_RESOURCE[] = {0, IDR_CHARGE_EMPTY, IDR_CHARGE_10, IDR_CHARGE_15};

// Decodes an embedded PNG into a GDI+ bitmap. Bitmap::FromStream reads lazily,
// so the returned stream must outlive the bitmap and is returned in stream_out.
Gdiplus::Bitmap *load_bitmap(const std::vector<std::uint8_t> &bytes, IStream *&stream_out)
{
	stream_out = nullptr;

	if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream_out)))
	{
		return nullptr;
	}

	ULONG written = 0;
	stream_out->Write(bytes.data(), static_cast<ULONG>(bytes.size()), &written);
	LARGE_INTEGER zero{};
	stream_out->Seek(zero, STREAM_SEEK_SET, nullptr);

	Gdiplus::Bitmap *bitmap = Gdiplus::Bitmap::FromStream(stream_out);

	if (!bitmap || bitmap->GetLastStatus() != Ok)
	{
		delete bitmap;
		stream_out->Release();
		stream_out = nullptr;
		return nullptr;
	}

	return bitmap;
}

std::unique_ptr<Bitmap> load_pargb_bitmap(int resource_id)
{
	IStream *stream = nullptr;
	std::unique_ptr<Bitmap> png(load_bitmap(load_resource(resource_id), stream));

	if (!png)
	{
		return {};
	}

	// Convert the whole PNG once, even when drawing a single cropped or rotated icon.
	const Rect bounds(0, 0, png->GetWidth(), png->GetHeight());
	std::unique_ptr<Bitmap> bitmap(png->Clone(bounds, PixelFormat32bppPARGB));
	png.reset();
	stream->Release();

	if (!bitmap || bitmap->GetLastStatus() != Ok)
	{
		return {};
	}

	return bitmap;
}

} // namespace

struct PlayerExpansion
{
	std::vector<CasterKey> skill_players;
	std::vector<CasterKey> incoming_players;
	std::optional<CasterKey> selected;
	std::optional<CasterKey> shown;
	ControlButton mode = ControlButton::EXPAND;

	const std::vector<CasterKey> &candidates() const
	{
		return mode == ControlButton::DEATHS ? incoming_players : skill_players;
	}

	void step(ControlButton button, bool next)
	{
		if (button == ControlButton::DEATHS && incoming_players.empty())
		{
			return;
		}

		if (mode != button)
		{
			mode = button;
			selected.reset();
			shown.reset();
		}

		const auto &players = candidates();
		const auto current = std::find(players.begin(), players.end(), selected);
		const auto count = static_cast<int>(players.size());
		const auto index = static_cast<int>(current - players.begin());
		// The extra slot between last and first is the collapsed state.
		const int slot = (index + (next ? 1 : count)) % (count + 1);

		if (slot == count)
		{
			selected.reset();
		} else
		{
			selected = players[slot];
		}
	}

	void update(const CombatSummary &summary, std::span<const CasterKey> order, bool filter_changed)
	{
		skill_players.clear();
		incoming_players.clear();
		bool has_hits = false;

		for (const auto &key : order)
		{
			const auto &stat = summary.casters.at(key);
			has_hits = has_hits || !stat.incoming_hits.empty();

			if (!stat.skills.empty())
			{
				skill_players.push_back(key);
			}
		}

		// One hit enables browsing every player, including empty rows.
		if (has_hits)
		{
			incoming_players.assign(order.begin(), order.end());
		} else if (mode == ControlButton::DEATHS)
		{
			selected.reset();
		}

		const auto &players = candidates();

		// A late profile replaces an anonymous key. Once known, follow the character
		// even if the server assigns a new entity ID, never a new owner of the old ID.
		if (selected && !summary.casters.contains(*selected))
		{
			const auto owner = std::find_if(summary.casters.begin(), summary.casters.end(), [&](const auto &entry) {
				const auto &key = entry.first;

				return selected->char_id ? key.char_id == selected->char_id : key.entity_id == selected->entity_id;
			});

			if (owner != summary.casters.end())
			{
				selected = owner->first;
			}
		}

		const bool visible = selected && std::find(players.begin(), players.end(), selected) != players.end();

		// A different target may temporarily lack this player. A filter exclusion closes the table.
		if (!summary.started || (selected && !visible && (filter_changed || summary.casters.contains(*selected))))
		{
			selected.reset();
		}

		shown = visible ? selected : std::nullopt;
	}
};

struct OverlayAnimation
{
	std::array<double, static_cast<std::size_t>(ControlButton::COUNT)> button_pressed_at{};

	void press(ControlButton button, double now)
	{
		button_pressed_at[static_cast<std::size_t>(button)] = now;
	}

	struct Identity
	{
		int rank = 0;
		std::wstring name;
		bool stale = false;
		std::uint8_t first_weapon = 0;
		std::uint8_t second_weapon = 0;
		Charge charge = Charge::UNKNOWN;
		Affiliation affiliation = Affiliation::UNKNOWN;
		bool operator==(const Identity &) const = default;
	};

	struct DpsTrend
	{
		AnimatedValue intensity;
		double sampled_dps = 0.0;
		double sampled_at = -1.0;
	};

	struct SkillNumbers
	{
		AnimatedValue total;
		AnimatedValue healing;
		AnimatedValue metric;
		AnimatedValue share;
		DpsTrend dps_trend;
		double last_draw = 0.0;
	};

	struct PeakHit
	{
		std::uint64_t best = 0;
		double started = -MAX_HIT_SECONDS;
		bool repeat = false;
		std::unique_ptr<Bitmap> label;

		bool active(double now) const
		{
			return now >= started && now < started + MAX_HIT_SECONDS;
		}

		bool fast_frame(double now) const
		{
			// Only the collision and the return to normal need more than the ambient 20 Hz.
			const double age = now - started;
			return active(now) && (age < 0.8 || age >= MAX_HIT_FADE_START);
		}
	};

	struct Row
	{
		// Damage order can change between frames. Each skill keeps its own transition.
		std::map<std::uint64_t, SkillNumbers> skills;
		AnimatedValue position;
		AnimatedValue table_height;
		int table_pixels = 0;
		AnimatedValue damage;
		AnimatedValue healing;
		AnimatedValue metric;
		AnimatedValue damage_share;
		DpsTrend dps_trend;
		double green_since = -1.0;
		double rush_level = 0.0;
		PeakHit peak;
		Identity identity;
		std::unique_ptr<Bitmap> image;
	};

	struct HpFill
	{
		Color color;
		std::unique_ptr<Bitmap> liquid;
	};

	struct HpTrail
	{
		struct Loss
		{
			double at;
			double fraction;
		};

		std::vector<Loss> losses;
		std::uint64_t previous = 0;
		std::uint64_t maximum = 0;
		double impact_at = -1.0;
		double impact_fraction = 0.0;
	};

	struct IndexedAtlas
	{
		std::array<WICColor, 256> palette{};
		std::vector<BYTE> indices;
		std::vector<WICColor> pixels;
		int current_tile = -1;
		// The bitmap borrows pixels and must be destroyed first.
		std::unique_ptr<Bitmap> frame;
	};

	struct IconGlint
	{
		std::vector<std::uint8_t> alpha;
		std::vector<std::uint32_t> pixels;
		// This bitmap references pixels; destroy it before releasing the buffer.
		std::unique_ptr<Bitmap> image;
	};

	std::map<Affiliation, std::unique_ptr<Bitmap>> member_icons;
	std::map<Bitmap *, IconGlint> icon_glints;
	std::map<std::uint16_t, IconGlint> skill_glints;
	std::vector<std::uint8_t> button_pixels;
	std::map<CasterKey, Row> rows;
	NumericAtlas numbers;
	std::unique_ptr<Bitmap> skill_icons;
	std::unique_ptr<Bitmap> q_vortex;
	std::unique_ptr<Bitmap> q_ripple;
	std::unique_ptr<IndexedAtlas> dps_rush;
	std::unique_ptr<IndexedAtlas> death_slash;
	std::unique_ptr<IndexedAtlas> defense_glass;
	std::unique_ptr<IndexedAtlas> max_hit;
	std::unique_ptr<Bitmap> fading_contributions;
	std::wstring measured_message;
	int message_width = 0;
	int message_height = 0;
	int unassigned_height = 0;
	PlayerExpansion expansion;
	AnimatedValue hp;
	AnimatedValue elapsed;
	AnimatedValue reset_countdown;
	bool countdown_visible = false;
	AnimatedValue damage;
	AnimatedValue healing;
	std::uint64_t target = 0;
	std::uint64_t last_damage = 0;
	SortMode sort_mode = SortMode::AUTO;
	PlayerFilter filter = PlayerFilter::ALL;
	bool q_visible = false;
	double q_started = 0.0;
	double q_previous = 0.0;
	UINT frame_ms = IDLE_FRAME_MS;
	double ambient_time = 0.0;
	double last_frame = 0.0;
	HpFill normal_hp;
	HpFill q_hp;
	HpTrail hp_trail;
	DeathLayout death_layout;
	std::unique_ptr<Bitmap> hp_impact;
	std::unique_ptr<Bitmap> muted_liquid;
	IStream *liquid_stream = nullptr;

	~OverlayAnimation()
	{
		if (liquid_stream)
		{
			liquid_stream->Release();
		}
	}
};

namespace
{

double animation_seconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void draw_button_background(Graphics &g, const RECT &bounds, ControlButton button, const OverlayAnimation &visual, double now)
{
	const double pressed_at = visual.button_pressed_at[static_cast<std::size_t>(button)];
	const double remaining = std::clamp(1.0 - (now - pressed_at) / BUTTON_PRESS_SECONDS, 0.0, 1.0);
	const double strength = remaining * remaining;
	const RectF rect(static_cast<float>(bounds.left), static_cast<float>(bounds.top), static_cast<float>(bounds.right - bounds.left), static_cast<float>(bounds.bottom - bounds.top));
	const Color background(static_cast<BYTE>(120 + 100 * strength), static_cast<BYTE>(30 + 65 * strength), static_cast<BYTE>(34 + 65 * strength), static_cast<BYTE>(40 + 65 * strength));
	fill_rounded(g, background, rect, CORNER_RADIUS);

	if (strength > 0.0)
	{
		GraphicsPath border;
		rounded_rect(border, RectF(rect.X + 0.5f, rect.Y + 0.5f, rect.Width - 1.0f, rect.Height - 1.0f), CORNER_RADIUS);
		const Pen pen(Color(static_cast<BYTE>(150 * strength), 215, 225, 235), 1.0f);
		g.DrawPath(&pen, &border);
	}
}

void draw_target_controls(Graphics &g, const FontFamily *family, const CombatSummary &summary, OverlayAnimation &visual, double now)
{
	draw_button_background(g, PREVIOUS_TARGET_RECT, ControlButton::PREVIOUS_TARGET, visual, now);
	draw_button_background(g, NEXT_TARGET_RECT, ControlButton::NEXT_TARGET, visual, now);
	draw_cycle_icon(g, PREVIOUS_TARGET_RECT, false);
	draw_cycle_icon(g, NEXT_TARGET_RECT, true);

	const RectF current(TARGET_COUNTER_X, NAME_Y, TARGET_DIGITS_W, NAME_ROW_H);
	const RectF slash(current.GetRight(), NAME_Y, TARGET_SLASH_W, NAME_ROW_H);
	const RectF total(slash.GetRight(), NAME_Y, TARGET_DIGITS_W, NAME_ROW_H);
	visual.numbers.draw(g, std::to_wstring(summary.target_position), family, target_color(summary.target_rank), current, StringAlignmentFar);
	visual.numbers.draw(g, L"/", family, WHITE_TEXT, slash, StringAlignmentCenter);
	visual.numbers.draw(g, std::to_wstring(summary.target_count), family, WHITE_TEXT, total, StringAlignmentNear);
}

std::uint64_t rounded_count(double value)
{
	const double visible = std::max(0.0, value);

	if (visible >= static_cast<double>(std::numeric_limits<std::uint64_t>::max()))
	{
		return std::numeric_limits<std::uint64_t>::max();
	}

	return static_cast<std::uint64_t>(visible + 0.5);
}

std::uint64_t animated_count(const AnimatedValue &value, std::uint64_t exact, double now)
{
	return value.active(now) ? rounded_count(value.value(now)) : exact;
}

std::wstring metric_label(double value, SortMode mode, std::uint64_t max_hit)
{
	// Never interpolate a maximum between snapshots.
	if (mode == SortMode::MAX_HIT)
	{
		return compact_value(max_hit);
	}

	if (mode == SortMode::HEAVY || mode == SortMode::CRITICAL)
	{
		return std::format(L"{:.1f}%", value);
	}

	if (mode == SortMode::HITS)
	{
		return std::to_wstring(rounded_count(value));
	}

	return compact_value(rounded_count(value)) + L"/s";
}

void update_dps_trend(OverlayAnimation::DpsTrend &trend, double dps, double now, bool inactive)
{
	if (trend.sampled_at < 0.0 || inactive)
	{
		trend.sampled_dps = dps;
		trend.sampled_at = now;
		trend.intensity.set(0.0, now, DPS_COLOR_SECONDS, true);

		return;
	}

	const double elapsed = now - trend.sampled_at;

	if (elapsed < DPS_TREND_SAMPLE_SECONDS)
	{
		return;
	}

	// Measure the raw counter over time, independently of animated number updates.
	const double change = (dps - trend.sampled_dps) / std::max(1.0, trend.sampled_dps) / elapsed;
	const double full_change = change > 0.0 ? DPS_FULL_RISE_CHANGE : DPS_FULL_FALL_CHANGE;
	const double strength = std::clamp((std::abs(change) - DPS_STABLE_CHANGE) / (full_change - DPS_STABLE_CHANGE), 0.0, 1.0);
	trend.intensity.set(std::copysign(strength, change), now, DPS_COLOR_SECONDS);
	trend.sampled_dps = dps;
	trend.sampled_at = now;
}

void update_peak_hit(OverlayAnimation::PeakHit &peak, const CasterStat &stat, const CombatSummary &summary, double now)
{
	const bool ranked = summary.target_rank == NpcRank::ELITE || summary.target_rank == NpcRank::BOSS;
	const auto current = stat.peakHit();

	if (!ranked || summary.suspended || current < peak.best)
	{
		// A late NPC rank or a corrected DoT estimate must not replay an old peak.
		peak.best = std::max(peak.best, current);
		peak.started = -MAX_HIT_SECONDS;
	} else if (current > peak.best)
	{
		// Two hits can arrive before the first snapshot. A historical row may only
		// resume an actual recent record, never replay its first hit.
		const double age = summary.snapshot_seconds - stat.record_seconds;
		const bool recent = stat.record_seconds >= 0.0 && age >= 0.0 && age < MAX_HIT_SECONDS;
		const bool estimated = stat.estimated_max_hit > stat.max_hit;

		if ((estimated && peak.best > 0) || (!estimated && recent))
		{
			peak.repeat = peak.active(now);
			peak.started = peak.best > 0 ? now : now - age;
		} else
		{
			peak.started = -MAX_HIT_SECONDS;
		}

		peak.best = current;
		peak.label.reset();
	}

	if (!peak.active(now))
	{
		peak.label.reset();
	}
}

void update_dps_rush(OverlayAnimation::Row &row, double now, double elapsed, bool changed_sort)
{
	if (changed_sort)
	{
		row.green_since = -1.0;
		row.rush_level = 0.0;

		return;
	}

	const bool green = row.dps_trend.intensity.value(now) > 0.0;

	if (!green && row.green_since >= 0.0)
	{
		row.green_since = -1.0;

		return;
	}

	if (green && row.green_since < 0.0)
	{
		row.green_since = now;
	}

	// A new green streak starts at zero while the previous rush can still be fading.
	const double cooling = row.rush_level - elapsed / DPS_RUSH_STEP_SECONDS;
	const double growth = green ? (now - row.green_since) / DPS_RUSH_STEP_SECONDS : 0.0;
	row.rush_level = std::min<double>(DPS_RUSH_LEVELS, std::max(growth, cooling));
}

std::unique_ptr<OverlayAnimation::IndexedAtlas> load_indexed_atlas(int resource_id, UINT width, UINT height, UINT frames)
{
	// GDI+ expands a transparent indexed PNG on decode. WIC exposes the original palette.
	using Microsoft::WRL::ComPtr;
	const ComApartment com;
	auto bytes = load_resource(resource_id);
	ComPtr<IWICImagingFactory> factory;
	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapDecoder> decoder;
	ComPtr<IWICBitmapFrameDecode> image;

	if (FAILED(com.result) || bytes.empty() ||
		FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()))) ||
		FAILED(factory->CreateStream(&stream)) ||
		FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) ||
		FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
		FAILED(decoder->GetFrame(0, &image)))
	{
		throw std::runtime_error("Embedded animation decode failed");
	}

	UINT columns = 0, rows = 0;
	WICPixelFormatGUID format{};

	if (FAILED(image->GetSize(&columns, &rows)) || FAILED(image->GetPixelFormat(&format)) || format != GUID_WICPixelFormat8bppIndexed)
	{
		throw std::runtime_error("Invalid indexed animation format");
	}

	// DPS rush stores one frame per scanline so PNG filters can compare adjacent levels.
	const bool vertical_strip = columns == width && rows == height * frames;
	const bool frame_per_line = columns == width * height && rows == frames;

	if (!vertical_strip && !frame_per_line)
	{
		throw std::runtime_error("Invalid indexed animation dimensions");
	}

	auto atlas = std::make_unique<OverlayAnimation::IndexedAtlas>();
	ComPtr<IWICPalette> palette;
	UINT count = 0;

	if (FAILED(factory->CreatePalette(&palette)) || FAILED(image->CopyPalette(palette.Get())) ||
		FAILED(palette->GetColors(static_cast<UINT>(atlas->palette.size()), atlas->palette.data(), &count)) || count != atlas->palette.size())
	{
		throw std::runtime_error("Invalid animation palette");
	}

	// Match GDI+ rounding once per colour instead of multiplying every pixel on every draw.
	for (auto &entry : atlas->palette)
	{
		const Color color(entry);
		const BYTE alpha = color.GetA();
		const auto premultiply = [alpha](BYTE channel) {
			return static_cast<BYTE>((channel * alpha + 127) / 255);
		};
		entry = Color(alpha, premultiply(color.GetR()), premultiply(color.GetG()), premultiply(color.GetB())).GetValue();
	}

	atlas->indices.resize(columns * rows);

	if (FAILED(image->CopyPixels(nullptr, columns, static_cast<UINT>(atlas->indices.size()), atlas->indices.data())))
	{
		throw std::runtime_error("Animation pixels unavailable");
	}

	atlas->pixels.resize(width * height);
	atlas->frame = std::make_unique<Bitmap>(width, height, width * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE *>(atlas->pixels.data()));

	if (atlas->frame->GetLastStatus() != Ok)
	{
		throw std::runtime_error("Animation frame allocation failed");
	}

	return atlas;
}

void prepare_dps_rush(OverlayAnimation &visual, int zoom)
{
	// Upsampling every visible row is costly. Keep only the atlas for the current zoom range.
	const bool large = zoom > DEFAULT_ZOOM;
	const UINT width = large ? DPS_RUSH_WIDTH * 3 / 2 : DPS_RUSH_WIDTH;
	const UINT height = large ? ROW_HEIGHT * 3 / 2 : ROW_HEIGHT;

	if (!visual.dps_rush || visual.dps_rush->frame->GetWidth() != width)
	{
		visual.dps_rush = load_indexed_atlas(large ? IDR_DPS_RUSH_150 : IDR_DPS_RUSH, width, height, DPS_RUSH_STEPS * DPS_RUSH_FRAMES);
	}
}

void draw_atlas_frame(Graphics &g, OverlayAnimation::IndexedAtlas &atlas, const RectF &cell, int tile, InterpolationMode interpolation)
{
	// Simultaneous hits and deaths often use the same frame across several rows.
	if (tile != atlas.current_tile)
	{
		const BYTE *indices = atlas.indices.data() + tile * atlas.pixels.size();

		std::transform(indices, indices + atlas.pixels.size(), atlas.pixels.data(), [&](BYTE index) {
			return atlas.palette[index];
		});
		atlas.current_tile = tile;
	}

	const GraphicsState saved = g.Save();
	g.SetInterpolationMode(interpolation);
	g.SetPixelOffsetMode(PixelOffsetModeHalf);
	g.DrawImage(atlas.frame.get(), cell);
	g.Restore(saved);
}

void draw_defense_glass(Graphics &g, float row_y, const DefenseIndicator &indicator, const Layout &layout, OverlayAnimation::IndexedAtlas &atlas)
{
	if (indicator.remaining <= 0.0)
	{
		return;
	}

	const bool active = indicator.phase == DefensePhase::ACTIVE;
	const double fade = std::clamp((DEFENSE_FLASH_SECONDS - indicator.age) / (DEFENSE_FLASH_SECONDS - DEFENSE_FLASH_HOLD_SECONDS), 0.0, 1.0);
	const double flash = fade * fade;
	Color base;

	switch (indicator.phase)
	{
		case DefensePhase::ACTIVE:
			base = Color(130, 255, 213, 103);
			break;
		case DefensePhase::PERFECT:
			base = Color(static_cast<BYTE>(155 + 75 * flash), Q_INDICATOR_VIOLET.GetR(), Q_INDICATOR_VIOLET.GetG(), Q_INDICATOR_VIOLET.GetB());
			break;
		case DefensePhase::DEFENCE:
			base = Color(static_cast<BYTE>(118 + 95 * flash), 255, 188, 42);
			break;
		case DefensePhase::BROKEN:
			base = Color(static_cast<BYTE>(108 + 135 * flash), 255, 35, 26);
			break;
		default:
			return;
	}

	// Only the pending block loops. Each time step stores the effects in DefensePhase order.
	const double age = active ? std::fmod(indicator.age, DEFENSE_GLINT_SECONDS) : indicator.age;
	const int frame = std::clamp(static_cast<int>(age * DEFENSE_FRAMES / DEFENSE_RESULT_SECONDS), 0, DEFENSE_FRAMES - 1);
	const int tile = frame * DEFENSE_PHASES + static_cast<int>(indicator.phase);

	const float name_x = NAME_X + NAME_ICON_W;
	const RectF pane(name_x, row_y + 2.0f, static_cast<float>(layout.name_width() - NAME_ICON_W), ROW_HEIGHT - 4.0f);
	GraphicsPath shape;
	rounded_rect(shape, RectF(pane.X + 0.5f, pane.Y + 0.5f, pane.Width - 1.0f, pane.Height - 1.0f), 4.0f);
	const GraphicsState saved = g.Save();
	g.SetClip(&shape, CombineModeIntersect);
	const SolidBrush glass(base);
	g.FillRectangle(&glass, pane);
	draw_atlas_frame(g, atlas, pane, tile, InterpolationModeNearestNeighbor);
	g.Restore(saved);
}

void draw_dps_rush(Graphics &g, OverlayAnimation::IndexedAtlas &atlas, const RectF &cell, double level, double seconds)
{
	const int step = static_cast<int>(std::lround(level * DPS_RUSH_STEPS / DPS_RUSH_LEVELS));

	if (step == 0)
	{
		return;
	}

	// The chevrons keep moving forward as the effect subsides.
	const int frame = static_cast<int>(std::fmod(seconds * DPS_RUSH_FRAMES, DPS_RUSH_FRAMES));
	const RectF arrows(cell.X, cell.Y, DPS_RUSH_WIDTH, cell.Height);
	draw_atlas_frame(g, atlas, arrows, frame * DPS_RUSH_STEPS + step - 1, InterpolationModeNearestNeighbor);
}

double smooth_step(double t)
{
	t = std::clamp(t, 0.0, 1.0);
	return t * t * (3.0 - 2.0 * t);
}

void draw_peak_background(Graphics &g, OverlayAnimation::IndexedAtlas &atlas, const OverlayAnimation::PeakHit &peak, double age, const RectF &area)
{
	// On a second record skip the transparent lead-in, keeping the red glass lit.
	const int first = peak.repeat ? 2 : 0;
	const int frame = std::clamp(static_cast<int>(age * MAX_HIT_FRAMES / MAX_HIT_SECONDS), first, MAX_HIT_FRAMES - 1);
	draw_atlas_frame(g, atlas, area, frame, InterpolationModeNearestNeighbor);
}

void draw_peak_layer(Graphics &g, Bitmap &image, const RectF &dest, double opacity, double flash = 0.0)
{
	const GraphicsState saved = g.Save();
	g.SetInterpolationMode(InterpolationModeNearestNeighbor);
	g.SetPixelOffsetMode(PixelOffsetModeHalf);

	// Once the flash is below one colour step the cached label needs no colour matrix.
	if (opacity >= 1.0 && flash < 1.0 / 255.0)
	{
		g.DrawImage(&image, dest);
	} else
	{
		ColorMatrix matrix = {};
		matrix.m[0][0] = matrix.m[4][4] = 1.0f;
		matrix.m[1][1] = static_cast<float>(1.0 + 0.14 * flash);
		matrix.m[2][2] = static_cast<float>(1.0 + 0.71 * flash);
		matrix.m[3][3] = static_cast<float>(opacity);
		ImageAttributes attributes;
		attributes.SetColorMatrix(&matrix);
		g.DrawImage(&image, dest, 0.0f, 0.0f, static_cast<float>(image.GetWidth()), static_cast<float>(image.GetHeight()), UnitPixel, &attributes);
	}

	g.Restore(saved);
}

void draw_peak_label(Graphics &g, OverlayAnimation::PeakHit &peak, double age, const FontFamily *family, const RectF &cell, int zoom)
{
	// Repeat the impact without hiding the new value or bringing back the damage bar.
	const double enter = peak.repeat ? 1.0 : smooth_step((age - 0.18) / 0.13);
	const double exit = smooth_step((age - MAX_HIT_FADE_START) / 0.21);
	const double opacity = enter * (1.0 - exit);

	if (opacity <= 0.0)
	{
		return;
	}

	constexpr int WIDTH = 144; // Fits the 178 px minimum contribution cell even at peak scale.
	const int width = physical_extent(WIDTH, zoom);

	if (!peak.label || peak.label->GetWidth() != static_cast<UINT>(width))
	{
		auto image = std::make_unique<Bitmap>(width, physical_extent(ROW_HEIGHT, zoom), PixelFormat32bppPARGB);

		if (image->GetLastStatus() != Ok)
		{
			throw std::runtime_error("Peak label allocation failed");
		}

		Graphics paint(image.get());
		paint.Clear(Color(0, 0, 0, 0));
		paint.ScaleTransform(zoom / 100.0f, zoom / 100.0f);
		paint.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
		StringFormat format(StringFormat::GenericTypographic());
		format.SetLineAlignment(StringAlignmentCenter);
		format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
		const auto text = compact_value(peak.best);
		const float size = 21.0f * std::min(1.0f, 100.0f / measure_label(paint, text.c_str(), family, 21.0f));
		draw_text_label(paint, L"МАКС", family, 14.0f, Color(255, 255, 202, 127), RectF(0, 1.0f + center_nudge(14.0f), 44, ROW_HEIGHT), &format);
		draw_text_label(paint, text.c_str(), family, size, Color(255, 255, 223, 147), RectF(42, center_nudge(size), 100, ROW_HEIGHT), &format);
		peak.label = std::move(image);
	}

	// The chevrons meet at 0.34 s. Scale around the left end of the damage bar.
	const double impact = (age - 0.338) / 0.082;
	const double light = (age - 0.35) / 0.154;
	const float scale = static_cast<float>(1.0 + 0.135 * std::exp(-impact * impact) - 0.20 * (1.0 - enter) - 0.06 * exit);
	const float height = cell.Height * scale;
	const RectF dest(cell.X, cell.Y + (cell.Height - height) * 0.5f, WIDTH * scale, height);
	draw_peak_layer(g, *peak.label, dest, opacity, std::exp(-light * light));
}

void draw_player_contributions(Graphics &g, const FontFamily *family, OverlayAnimation &visual, OverlayAnimation::Row &row, const CasterStat &stat, std::uint64_t total_damage, std::uint64_t total_healing, Color color, float row_y, double phase, const Layout &layout, double now, int zoom)
{
	const auto draw = [&](Graphics &target, float y) {
		draw_contributions(target, family, stat, total_damage, total_healing, color, y, visual.numbers, phase, row.damage_share.value(now), layout);
	};

	if (!row.peak.active(now))
	{
		draw(g, row_y);

		return;
	}

	const double age = now - row.peak.started;
	const double enter = row.peak.repeat ? 1.0 : smooth_step((age - 0.05) / 0.145);
	const double opacity = 1.0 - enter + smooth_step((age - 2.77) / 0.23);
	const RectF cell(static_cast<float>(layout.bar_x()), row_y, static_cast<float>(layout.contribution_width), ROW_HEIGHT);

	if (opacity >= 1.0)
	{
		draw(g, row_y);
	} else if (opacity > 0.0)
	{
		// Share a single transparent surface for the brief cross-fades, regardless of party size.
		auto &image = visual.fading_contributions;
		const int width = physical_extent(layout.contribution_width, zoom);
		const int height = physical_extent(ROW_HEIGHT, zoom);

		if (!image || image->GetWidth() != static_cast<UINT>(width) || image->GetHeight() != static_cast<UINT>(height))
		{
			auto next = std::make_unique<Bitmap>(width, height, PixelFormat32bppPARGB);

			if (next->GetLastStatus() != Ok)
			{
				throw std::runtime_error("Contribution fade allocation failed");
			}

			image = std::move(next);
		}

		{
			Graphics paint(image.get());
			paint.Clear(Color(0, 0, 0, 0));
			paint.ScaleTransform(zoom / 100.0f, zoom / 100.0f);
			paint.TranslateTransform(-cell.X, 0.0f);
			paint.SetSmoothingMode(SmoothingModeAntiAlias);
			paint.SetInterpolationMode(InterpolationModeHighQualityBicubic);
			draw(paint, 0.0f);
		}

		draw_peak_layer(g, *image, cell, opacity);
	}

	draw_peak_label(g, row.peak, age, family, cell, zoom);
}

Color dps_trend_color(double trend)
{
	// NumericAtlas caches by ARGB; 65 palette entries keep smooth transitions bounded.
	const double strength = std::ceil(std::clamp(std::abs(trend), 0.0, 1.0) * 32.0) / 32.0;
	const auto blend = [](Color from, Color to, double amount) {
		const auto channel = [amount](BYTE a, BYTE b) {
			return static_cast<BYTE>(std::lround(a + (b - a) * amount));
		};

		return Color(255, channel(from.GetR(), to.GetR()), channel(from.GetG(), to.GetG()), channel(from.GetB(), to.GetB()));
	};

	if (strength == 0.0)
	{
		return WHITE_TEXT;
	}

	if (trend > 0.0)
	{
		return blend(Color(255, 164, 230, 174), Color(255, 65, 168, 96), strength);
	}

	return blend(Color(255, 242, 182, 114), Color(255, 230, 96, 92), strength);
}

// Multiply the smooth highlight by the icon alpha, keeping transparent holes intact.
void draw_icon_glint(Graphics &g, Bitmap *icon, const RectF &dest, double phase, OverlayAnimation &visual, std::uint16_t slot, const RectF &source)
{
	if (!icon || phase < 0.0 || phase >= GLINT_SWEEP_SECONDS)
	{
		return;
	}

	const int size = static_cast<int>(dest.Width);
	auto &cache = slot ? visual.skill_glints[slot] : visual.icon_glints[icon];

	if (!cache.image || cache.image->GetWidth() != static_cast<UINT>(size))
	{
		OverlayAnimation::IconGlint prepared;
		prepared.pixels.assign(static_cast<std::size_t>(size) * size, 0);
		prepared.image = std::make_unique<Bitmap>(size, size, size * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE *>(prepared.pixels.data()));

		if (prepared.image->GetLastStatus() != Ok)
		{
			throw std::runtime_error("Icon glint bitmap allocation failed");
		}

		{
			Graphics mask(prepared.image.get());

			const RectF area(0, 0, dest.Width, dest.Height);
			const auto status = slot ? mask.DrawImage(icon, area, source.X, source.Y, source.Width, source.Height, UnitPixel) : mask.DrawImage(icon, 0, 0, size, size);

			if (status != Ok)
			{
				throw std::runtime_error("Icon glint mask rendering failed");
			}
		}

		prepared.alpha.resize(prepared.pixels.size());

		for (std::size_t i = 0; i < prepared.pixels.size(); ++i)
		{
			prepared.alpha[i] = static_cast<std::uint8_t>(prepared.pixels[i] >> 24);
		}

		// Publish only a complete mask; the old bitmap must release its buffer first.
		cache.image.reset();
		cache = std::move(prepared);
	}

	const double sweep = phase / GLINT_SWEEP_SECONDS * (size + 18) - 7.0;
	const double sigma = size * 0.16;

	for (int row = 0; row < size; ++row)
	{
		for (int column = 0; column < size; ++column)
		{
			const auto index = static_cast<std::size_t>(row) * size + column;
			const double distance = (column + 0.5 - sweep + 9.0 * (row + 0.5) / size) / sigma;
			const auto alpha = static_cast<std::uint32_t>(cache.alpha[index] * 0.45 * std::exp(-0.5 * distance * distance) + 0.5);
			// White in premultiplied ARGB has the same value in all four channels.
			cache.pixels[index] = alpha * 0x01010101u;
		}
	}

	g.DrawImage(cache.image.get(), dest, 0.0f, 0.0f, dest.Width, dest.Height, UnitPixel);
}

void draw_icon_glint(Graphics &g, Bitmap *icon, int x, int y, int size, double phase, OverlayAnimation &visual)
{
	const float extent = static_cast<float>(size);
	draw_icon_glint(g, icon, RectF(static_cast<float>(x), static_cast<float>(y), extent, extent), phase, visual, 0, {});
}

std::pair<const wchar_t *, Color> damage_type_label(DamageType type)
{
	switch (type)
	{
		case DamageType::MELEE:
			return {L"ближний", DAMAGE_MELEE_RED};
		case DamageType::RANGED:
			return {L"дальний", DAMAGE_RANGED_GREEN};
		case DamageType::MAGIC:
			return {L"магия", DAMAGE_MAGIC_BLUE};
		default:
			return {nullptr, WHITE_TEXT};
	}
}

void draw_player_table(Graphics &g, const FontFamily *family, Bitmap *skull, OverlayAnimation &visual, double phase, const CasterStat &stat, OverlayAnimation::Row &row, double now, Color color, const Layout &layout, float top, int visible_lines, SortMode mode, bool changed_sort)
{
	auto &numbers = visual.numbers;
	auto *icons = visual.skill_icons.get();
	constexpr float BORDER_X = RANK_X + (RANK_W - 2) * 0.5f;
	constexpr float ICON_X = BORDER_X + 7.0f;
	constexpr float ICON_SIZE = 16.0f;
	constexpr float NAME_LEFT = ICON_X + ICON_SIZE + ICON_NAME_GAP;
	// Repeated edge pixels keep bicubic scaling from sampling adjacent skills.
	constexpr int SPRITE = 32;
	constexpr int PADDING = 2;
	constexpr int TILE = SPRITE + 2 * PADDING;
	const int columns = icons ? icons->GetWidth() / TILE : 0;
	const int capacity = icons ? columns * (icons->GetHeight() / TILE) : 0;
	constexpr float SIZE = 12.0f;
	const float name_width = layout.bar_x() - COLUMN_GAP - NAME_LEFT;
	const Color accent = lighten(color, DAMAGE_TEXT_LIGHTEN);
	const bool damage_metric = shows_dps(mode);
	const SolidBrush border(accent);
	g.FillRectangle(&border, RectF(BORDER_X, top, 2.0f, static_cast<float>(visible_lines * SKILL_HEIGHT)));

	const bool incoming = visual.expansion.mode == ControlButton::DEATHS;

	if (incoming && stat.incoming_hits.empty())
	{
		return;
	}

	StringFormat name_format(StringFormatFlagsNoWrap);
	name_format.SetLineAlignment(StringAlignmentCenter);
	name_format.SetTrimming(StringTrimmingEllipsisCharacter);

	for (int i = 0; i < visible_lines; ++i)
	{
		const float line = top + i * SKILL_HEIGHT;
		const RectF name_cell(NAME_LEFT, line, name_width, SKILL_HEIGHT);
		const auto labels = layout.contribution_labels(line, SKILL_HEIGHT);

		if (incoming)
		{
			// Keep the most recent hit visible even in a short window.
			const auto &hit = stat.incoming_hits[stat.incoming_hits.size() - 1 - i];
			const auto attacker = hit.attacker_name.empty() ? L"#" + std::to_wstring(hit.attacker_id) : utf8_to_wide(hit.attacker_name);
			const Color default_color = hit.falling ? STALE_GRAY : WHITE_TEXT;
			const Color attacker_color = hit.attacker_rank == NpcRank::OTHER ? default_color : target_color(hit.attacker_rank);
			draw_text_label(g, attacker.c_str(), family, SIZE, attacker_color, name_cell, &name_format);

			if (hit.killing_blow)
			{
				const int skull_x = static_cast<int>(labels.percent.X + (labels.percent.Width - DEATH_SKULL) * 0.5f);
				draw_icon(g, skull, skull_x, static_cast<int>(line) + (SKILL_HEIGHT - DEATH_SKULL) / 2, DEATH_SKULL);
			}

			const Color number_color = hit.killing_blow ? KILLING_BLOW_RED : WHITE_TEXT;
			numbers.draw(g, compact_value(hit.damage), family, number_color, labels.damage, StringAlignmentNear, SIZE);

			const auto [type, type_color] = damage_type_label(hit.damage_type);

			if (type)
			{
				draw_text_label(g, type, family, SIZE, type_color, labels.healing, &name_format);
			}

			numbers.draw(g, format_timer(hit.elapsed), family, number_color, layout.metric_cell(line, SKILL_HEIGHT), StringAlignmentFar, SIZE);

			continue;
		}

		const auto &skill = stat.skills[i];
		const auto label = skillLabel(skill.variant.id, skill.variant.traits);

		if (label.icon > 0 && label.icon <= capacity)
		{
			const int index = label.icon - 1;
			const float x = static_cast<float>(index % columns * TILE + PADDING);
			const float y = static_cast<float>(index / columns * TILE + PADDING);
			const RectF dest(ICON_X, line + (SKILL_HEIGHT - ICON_SIZE) * 0.5f, ICON_SIZE, ICON_SIZE);
			g.DrawImage(icons, dest, x, y, SPRITE, SPRITE, UnitPixel);

			if (phase < GLINT_PERIOD_SECONDS)
			{
				const double delay = std::fmod(i * ICON_GLINT_DELAY, GLINT_PERIOD_SECONDS);
				const double sweep = std::fmod(phase + GLINT_PERIOD_SECONDS - delay, GLINT_PERIOD_SECONDS);
				draw_icon_glint(g, icons, dest, sweep, visual, label.icon, RectF(x, y, SPRITE, SPRITE));
			}
		}

		if (label.name)
		{
			draw_text_label(g, label.name, family, SIZE, WHITE_TEXT, name_cell, &name_format);
		} else if (skill.variant.id)
		{
			numbers.draw(g, std::to_wstring(skill.variant.id), family, WHITE_TEXT, name_cell, StringAlignmentNear, SIZE);
		} else
		{
			draw_text_label(g, L"Нет ID", family, SIZE, WHITE_TEXT, name_cell, &name_format);
		}

		auto &values = row.skills[skill.id];
		values.last_draw = now;
		const bool snap = stat.stale || stat.stopped;
		values.total.set(static_cast<double>(skill.total()), now, NUMBER_SECONDS, snap);
		values.healing.set(static_cast<double>(skill.healing), now, NUMBER_SECONDS, snap);
		const double metric = row_metric(stat, mode, &skill);
		values.metric.set(metric, now, NUMBER_SECONDS, changed_sort || snap || mode == SortMode::MAX_HIT);
		update_dps_trend(values.dps_trend, metric, now, changed_sort || !damage_metric || snap);
		values.share.set(share_fraction(skill.total(), stat.damage), now, NUMBER_SECONDS, snap);

		if (skill.total())
		{
			numbers.draw(g, damage_percentage(values.share.value(now)), family, accent, labels.percent, StringAlignmentNear, SIZE);
			numbers.draw(g, compact_value(animated_count(values.total, skill.total(), now)), family, accent, labels.damage, StringAlignmentNear, SIZE);
		}

		if (skill.healing)
		{
			numbers.draw(g, compact_value(animated_count(values.healing, skill.healing, now)), family, HEAL_TEXT_GREEN, labels.healing, StringAlignmentFar, SIZE);
		}

		const Color metric_color = damage_metric ? dps_trend_color(values.dps_trend.intensity.value(now)) : sort_color(mode);
		numbers.draw(g, metric_label(values.metric.value(now), mode, skill.attacks.peakHit()), family, metric_color, layout.metric_cell(line, SKILL_HEIGHT), StringAlignmentFar, SIZE);
	}
}

void paint_liquid_tiles(Graphics &cache, Bitmap &source, const ColorMatrix &matrix, int source_x = 0)
{
	// Two adjacent tiles let a scrolling crop cross the seam in one draw call.
	const Rect atlas(0, 0, HP_TEXTURE_W, HP_BAR_H * LIQUID_FRAMES);
	ImageAttributes grade;

	if (grade.SetColorMatrix(&matrix) != Ok)
	{
		throw std::runtime_error("HP animation color matrix failed");
	}

	for (int tile = 0; tile < 2; ++tile)
	{
		const Rect destination(tile * atlas.Width, 0, atlas.Width, atlas.Height);

		if (cache.DrawImage(&source, destination, source_x, 0, atlas.Width, atlas.Height, UnitPixel, &grade) != Ok)
		{
			throw std::runtime_error("HP animation cache failed");
		}
	}
}

std::unique_ptr<Bitmap> cache_liquid(Bitmap &source, const ColorMatrix &matrix)
{
	auto image = std::make_unique<Bitmap>(2 * HP_TEXTURE_W, HP_BAR_H * LIQUID_FRAMES, PixelFormat32bppPARGB);
	Graphics cache(image.get());
	cache.Clear(Color(0, 0, 0, 0));
	paint_liquid_tiles(cache, source, matrix);

	return image;
}

OverlayAnimation::HpFill make_hp_fill(Bitmap &source, Bitmap &plasma, bool q_attack)
{
	// Mid-grey maps to the chosen colour. Both fills keep the same light and shadow offsets.
	const Color color = q_attack ? HP_BAR_Q_VIOLET : HP_BAR_RED;
	ColorMatrix tint = {};
	tint.m[0][0] = tint.m[1][1] = tint.m[2][2] = tint.m[3][3] = tint.m[4][4] = 1.0f;
	tint.m[4][0] = (color.GetR() - 128) / 255.0f;
	tint.m[4][1] = (color.GetG() - 128) / 255.0f;
	tint.m[4][2] = (color.GetB() - 128) / 255.0f;

	// Bake the moving filaments into both scrolling tiles. Removed HP keeps the original texture.
	auto liquid = cache_liquid(source, tint);
	Graphics cache(liquid.get());
	ColorMatrix light = {};
	light.m[4][4] = 1.0f;

	if (q_attack)
	{
		light.m[0][0] = 239.0f / 255.0f;
		light.m[1][1] = 157.0f / 255.0f;
		light.m[2][2] = light.m[3][3] = 1.0f;
	} else
	{
		// The atlas stores black shadows and grey filaments. Bring green up before
		// blue so the soft edges stay amber and only the brightest cores turn white.
		light.m[0][0] = light.m[1][1] = light.m[2][2] = 2.0f;
		light.m[3][0] = 0.8f;
		light.m[3][1] = 1.6f;
		light.m[3][2] = 1.75f;
		light.m[3][3] = 2.1f;
		light.m[4][1] = -1.17f;
		light.m[4][2] = -1.54f;
	}

	// Only the right half of the plasma atlas includes the travelling rim highlights.
	paint_liquid_tiles(cache, plasma, light, q_attack ? HP_TEXTURE_W : 0);

	return {color, std::move(liquid)};
}

void update_hp_trail(OverlayAnimation::HpTrail &trail, const CombatSummary &summary, double now, bool reset)
{
	const auto hp = summary.target_hp;
	const auto maximum = summary.has_target_hp && !summary.suspended ? summary.target_max_hp : 0;

	if (reset || !maximum || !hp || maximum != trail.maximum || hp > trail.previous)
	{
		trail.losses.clear();
		trail.impact_at = -1.0;
	} else if (hp < trail.previous)
	{
		const double loss = static_cast<double>(trail.previous - hp) / static_cast<double>(maximum);

		// Even large regular ticks should not strobe. Allow a new burst after a pause
		// or when a single drop is at least twice as large as the recent ticks.
		if (loss >= HP_IMPACT_THRESHOLD && now - trail.impact_at >= HP_IMPACT_COOLDOWN)
		{
			const bool surge = std::none_of(trail.losses.begin(), trail.losses.end(), [&](const auto &previous) {
				return now - previous.at < HP_IMPACT_WINDOW && 2.0 * previous.fraction > loss;
			});

			if (surge)
			{
				trail.impact_at = now;
				trail.impact_fraction = loss;
			}
		}

		// Let each drop drain independently. A stream of small ticks must not hold an old hit open.
		if (!trail.losses.empty() && now - trail.losses.back().at < 1.0 / LIQUID_FPS)
		{
			trail.losses.back().fraction += loss;
		} else
		{
			trail.losses.push_back({now, loss});
		}
	}

	trail.previous = hp;
	trail.maximum = maximum;
	std::erase_if(trail.losses, [now](const auto &loss) {
		return now - loss.at >= HP_TRAIL_HOLD + HP_TRAIL_FADE;
	});
}

float hp_trail_end(const OverlayAnimation::HpTrail &trail, float displayed, double now)
{
	if (trail.losses.empty())
	{
		return displayed;
	}

	// Healing can leave the animated fill behind the real HP. Never show that gap as damage.
	double fraction = std::min<double>(displayed, static_cast<double>(trail.previous) / static_cast<double>(trail.maximum));

	for (const auto &loss : trail.losses)
	{
		fraction += loss.fraction * (1.0 - smooth_step((now - loss.at - HP_TRAIL_HOLD) / HP_TRAIL_FADE));
	}

	return std::clamp(static_cast<float>(fraction), displayed, 1.0f);
}

float hp_pulse(double phase, bool q_attack)
{
	const auto beat = [phase](double center, double width) {
		const double distance = std::remainder(phase - center, 1.0) / width;
		return std::exp(-distance * distance);
	};

	if (q_attack)
	{
		return static_cast<float>(beat(0.08, 0.17));
	}

	return static_cast<float>(beat(0.06, 0.078) + 0.63 * beat(0.28, 0.08));
}

void draw_hp_effects(Graphics &g, const OverlayAnimation &visual, const RectF &bar, float fraction, double now)
{
	const auto &trail = visual.hp_trail;
	const bool q = visual.q_visible;
	const float filled = fraction * bar.Width;
	const float edge = bar.X + filled;
	const float width = (hp_trail_end(trail, fraction, now) - fraction) * bar.Width;

	if (width >= 0.5f)
	{
		const auto alpha = static_cast<BYTE>(180.0f * std::min(1.0f, width / 6.0f));
		const Color start = q ? Color(alpha, 255, 182, 251) : Color(alpha, 255, 205, 101);
		const Color end = q ? Color(alpha, 165, 57, 244) : Color(alpha, 228, 69, 21);
		const LinearGradientBrush glow(PointF(edge, bar.Y), PointF(edge + width, bar.Y), start, end);
		g.FillRectangle(&glow, edge, bar.Y, width, bar.Height);
	}

	const double phase = q ? (now - visual.q_started) / Q_BEAT_SECONDS : std::fmod(visual.ambient_time / HP_AMBIENT_BEAT_SECONDS, 1.0);
	const auto strength = static_cast<BYTE>(hp_pulse(phase, q) * (q ? 145.0f : 48.0f));

	if (strength)
	{
		const SolidBrush light(q ? Color(strength, 233, 146, 255) : Color(strength, 255, 134, 55));
		g.FillRectangle(&light, bar.X, bar.Y, filled, bar.Height);
	}

	const float source_x = q ? static_cast<float>(HP_IMPACT_WIDTH) : 0.0f;
	const auto accent = [&](int frame, float x, float scale) {
		const RectF dest(x, bar.Y, HP_IMPACT_WIDTH * scale, bar.Height);
		g.DrawImage(visual.hp_impact.get(), dest, source_x, static_cast<float>(frame * HP_BAR_H), HP_IMPACT_WIDTH, HP_BAR_H, UnitPixel);
	};

	if (fraction < 1.0f)
	{
		const double age = now - trail.impact_at;
		const bool impact = trail.impact_at >= 0.0 && age >= 0.0 && age < HP_IMPACT_FRAMES / LIQUID_FPS;

		// The last impact frame is the steady edge. Settle back to its native width.
		int frame = HP_IMPACT_FRAMES - 1;
		float scale = 1.0f;

		if (impact)
		{
			frame = static_cast<int>(age * LIQUID_FPS);
			const float spread = std::clamp(static_cast<float>(trail.impact_fraction * bar.Width / HP_IMPACT_ORIGIN), 0.4f, 1.5f);
			scale = std::lerp(spread, 1.0f, static_cast<float>(smooth_step(age / HP_TRAIL_FADE)));
		}

		accent(frame, edge - HP_IMPACT_ORIGIN * scale, scale);
	}

	if (q)
	{
		const float position = (1.0f - static_cast<float>(phase)) * (bar.Width + 48.0f) - 24.0f;
		accent(HP_SWEEP_FRAME, bar.X + position - HP_IMPACT_WIDTH * 0.5f, 1.0f);
	}
}

void draw_liquid(Graphics &g, const OverlayAnimation &visual, const RectF &bar, float fraction, double now)
{
	const int frame = static_cast<int>(std::fmod(visual.ambient_time * LIQUID_FPS, LIQUID_FRAMES));
	const float offset = HP_TEXTURE_W - static_cast<float>(std::fmod(visual.ambient_time * LIQUID_SCROLL_PX_PER_SECOND, HP_TEXTURE_W));
	GraphicsPath shape;
	rounded_rect(shape, bar, CORNER_RADIUS);
	const GraphicsState saved = g.Save();
	g.SetClip(&shape);
	const auto draw_tiles = [&](Bitmap *image, float from, float to) {
		const float source_x = std::fmod(offset + from, static_cast<float>(HP_TEXTURE_W));

		for (float x = from; x < to; x += HP_TEXTURE_W)
		{
			const float width = std::min<float>(HP_TEXTURE_W, to - x);
			const RectF tile(bar.X + x, bar.Y, width, bar.Height);
			g.DrawImage(image, tile, source_x, static_cast<float>(frame * HP_BAR_H), width, bar.Height, UnitPixel);
		}
	};

	// The muted layer is only 22% opaque. Avoid filtering it and painting under the opaque fill.
	const float filled = bar.Width * fraction;
	const auto interpolation = g.GetInterpolationMode();
	g.SetInterpolationMode(InterpolationModeNearestNeighbor);
	draw_tiles(visual.muted_liquid.get(), filled, bar.Width);

	if (fraction > 0.0f)
	{
		g.SetInterpolationMode(interpolation);
		draw_tiles(visual.q_visible ? visual.q_hp.liquid.get() : visual.normal_hp.liquid.get(), 0.0f, filled);
		g.SetInterpolationMode(InterpolationModeNearestNeighbor);
		g.SetPixelOffsetMode(PixelOffsetModeHalf);
		draw_hp_effects(g, visual, bar, fraction, now);
	}

	g.Restore(saved);
	const Pen border(OUTLINE_COLOR, 1.0f);
	g.DrawPath(&border, &shape);
}

Color member_color(Affiliation affiliation, BYTE alpha = 255)
{
	if (affiliation == Affiliation::UNKNOWN)
	{
		return WHITE_TEXT;
	}

	return affiliation == Affiliation::RAID ? Color(alpha, 208, 208, 208) : Color(alpha, 108, 183, 255);
}

std::unique_ptr<Bitmap> make_member_icon(Affiliation affiliation)
{
	// A square at double density keeps the edges smooth up to 150% zoom.
	auto icon = std::make_unique<Bitmap>(ROW_HEIGHT * 2, ROW_HEIGHT * 2, PixelFormat32bppPARGB);

	if (icon->GetLastStatus() != Ok)
	{
		throw std::runtime_error("Member icon allocation failed");
	}

	constexpr float X = ROW_HEIGHT / 2.0f;
	constexpr float LEFT = X - MEMBER_W / 2.0f;
	constexpr float RIGHT = X + MEMBER_W / 2.0f;
	GraphicsPath shape;
	shape.AddBezier(X - 2.5f, 10.5f, X - 5.5f, 6.5f, X - 4.0f, 2.0f, X, 2.0f);
	shape.AddBezier(X, 2.0f, X + 4.0f, 2.0f, X + 5.5f, 6.5f, X + 2.5f, 10.5f);
	shape.AddBezier(X + 2.5f, 10.5f, X + 2.0f, 12.5f, RIGHT, 11.0f, RIGHT, 19.0f);
	shape.AddLine(RIGHT, 19.0f, RIGHT, 24.0f);
	shape.AddArc(RIGHT - 4.0f, 22.0f, 4.0f, 4.0f, 0.0f, 90.0f);
	shape.AddArc(LEFT, 22.0f, 4.0f, 4.0f, 90.0f, 90.0f);
	shape.AddLine(LEFT, 24.0f, LEFT, 19.0f);
	shape.AddBezier(LEFT, 19.0f, LEFT, 11.0f, X - 2.0f, 12.5f, X - 2.5f, 10.5f);
	shape.CloseFigure();

	constexpr BYTE FILL_ALPHA = 77; // 30%
	const bool raid = affiliation == Affiliation::RAID;
	const Color top = member_color(affiliation, FILL_ALPHA);
	const Color base = raid ? Color(FILL_ALPHA, 136, 136, 136) : Color(FILL_ALPHA, 29, 86, 185);
	const LinearGradientBrush fill(PointF(X, 1.0f), PointF(X, 27.0f), top, base);
	const Pen outline(OUTLINE_COLOR, 1.0f);
	Graphics g(icon.get());
	g.Clear(Color(0, 0, 0, 0));
	g.ScaleTransform(2.0f, 2.0f);
	g.SetSmoothingMode(SmoothingModeAntiAlias);

	if (affiliation == Affiliation::SELF)
	{
		// Overlapping strokes build up the glow towards the silhouette.
		constexpr BYTE GLOW_ALPHA[] = {8, 14, 24, 36, 54, 75, 101, 130};
		float width = 9.0f;

		for (const BYTE alpha : GLOW_ALPHA)
		{
			const Pen glow(Color(alpha, 255, 222, 54), width);
			g.DrawPath(&glow, &shape);
			width -= 1.0f;
		}
	}

	// Keep the translucent fill independent of the halo beneath it.
	g.SetCompositingMode(CompositingModeSourceCopy);
	g.FillPath(&fill, &shape);
	g.DrawPath(&outline, &shape);

	return icon;
}

void cache_row_identity(OverlayAnimation::Row &row, const CasterKey &caster, int rank, const CombatSummary &summary, const FontFamily *family, Bitmap *const *icons, Bitmap *charge_icon, const Layout &layout, int density)
{
	const auto &stat = summary.casters.at(caster);
	const auto named = summary.caster_names.find(caster);
	const std::wstring name = named != summary.caster_names.end() ? utf8_to_wide(named->second) : L"#" + std::to_wstring(caster.entity_id);
	const auto equipped = summary.caster_weapons.find(caster);
	const WeaponPair weapons = equipped != summary.caster_weapons.end() ? equipped->second : WeaponPair{};
	const OverlayAnimation::Identity identity{rank, name, stat.stale, weapons.first, weapons.second, stat.charge, stat.affiliation};
	const int image_width = physical_extent(layout.bar_x(), density * 100);
	const int image_height = ROW_HEIGHT * density;

	if (row.image && row.identity == identity && row.image->GetWidth() == static_cast<UINT>(image_width) && row.image->GetHeight() == static_cast<UINT>(image_height))
	{
		return;
	}

	auto image = std::make_unique<Bitmap>(image_width, image_height, PixelFormat32bppPARGB);

	if (image->GetLastStatus() != Ok)
	{
		throw std::runtime_error("Row cache allocation failed");
	}

	{
		Graphics g(image.get());
		g.Clear(Color(0, 0, 0, 0));
		g.ScaleTransform(static_cast<float>(density), static_cast<float>(density));
		g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
		StringFormat format(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
		format.SetLineAlignment(StringAlignmentCenter);
		format.SetAlignment(StringAlignmentCenter);

		const bool marked = stat.affiliation != Affiliation::UNKNOWN;
		const auto rank_text = std::to_wstring(rank);
		// Use the same two-digit reference for all ranks through 99, even without a silhouette.
		const float size = fit_bold_text(g, rank < 100 ? L"10" : rank_text.c_str(), family, MEMBER_W);
		const float rank_y = center_nudge(size) + (marked ? 3.0f : 0.0f);
		draw_text_label(g, rank_text.c_str(), family, size, member_color(stat.affiliation), RectF(RANK_X, rank_y, RANK_W, ROW_HEIGHT), &format);

		const Color role = role_color(role_for(weapons));
		const int icon_y = (ROW_HEIGHT - WEAPON_ICON) / 2;

		if (weapons.first != 0)
		{
			draw_weapon_icon(g, icons[weapons.first], NAME_X, icon_y, role);
		}

		if (weapons.second != 0)
		{
			draw_weapon_icon(g, icons[weapons.second], NAME_X + WEAPON_ICON + WEAPON_GAP, icon_y, role);
		}

		draw_icon(g, charge_icon, CHARGE_X, icon_y, WEAPON_ICON);
		format.SetFormatFlags(StringFormatFlagsNoWrap);
		format.SetAlignment(StringAlignmentNear);
		format.SetTrimming(StringTrimmingEllipsisCharacter);
		const RectF name_layout(NAME_X + NAME_ICON_W, center_nudge(TEXT_SIZE), static_cast<float>(layout.name_width() - NAME_ICON_W), ROW_HEIGHT);
		draw_text_label(g, name.c_str(), family, TEXT_SIZE, stat.stale ? STALE_GRAY : Color(255, 232, 236, 242), name_layout, &format);
	}

	row.identity = identity;
	row.image = std::move(image);
}

} // namespace

Overlay::Overlay()
{
	auto ready = ready_promise.get_future();
	window_thread = std::thread([this] {
		try
		{
			run();
		} catch (...)
		{
			try
			{
				ready_promise.set_exception(std::current_exception());
			} catch (...)
			{
			}
			stop_requested.store(true, std::memory_order_relaxed);
		}
	});

	try
	{
		ready.get();
	} catch (...)
	{
		if (window_thread.joinable())
		{
			window_thread.join();
		}

		throw;
	}
}

Overlay::~Overlay()
{
	if (!stop_requested.exchange(true, std::memory_order_relaxed))
	{
		if (const auto hwnd = window.load())
		{
			PostMessageW(hwnd, WM_CLOSE, 0, 0);
		}
	}

	if (window_thread.joinable())
	{
		window_thread.join();
	}
}

void Overlay::setCaptureMode(CaptureMode value)
{
	mode.store(value, std::memory_order_relaxed);
	save_mode(value);
}

void Overlay::toggleCaptureMode()
{
	const CaptureMode next = mode.load(std::memory_order_relaxed) == CaptureMode::Npcap ? CaptureMode::RawSocket : CaptureMode::Npcap;
	setCaptureMode(next);
}

void Overlay::update(const CombatSummary &summary)
{
	std::lock_guard lock(mutex);

	if (latest_summary.suspended != summary.suspended || summary.target_count < 2)
	{
		target_clicks.clear();
		// Invalidate the hold even if a new fight arrives before the window redraws.
		target_repeat_at = std::chrono::steady_clock::time_point::max();
	}

	latest_summary = summary;
	summary_updated_at = std::chrono::steady_clock::now();
}

void Overlay::press_target(HWND hwnd, TargetStep step)
{
	{
		std::lock_guard lock(mutex);

		if (latest_summary.target_count < 2)
		{
			return;
		}

		target_clicks.push_back(step);
		target_pressed_at = std::chrono::steady_clock::now();
		target_repeat_at = target_pressed_at + std::chrono::milliseconds(450);
	}

	SetCapture(hwnd);

	if (GetCapture() == hwnd)
	{
		std::lock_guard lock(mutex);
		target_capture = hwnd;
		held_target = step;
	}

	animation->press(step.forward ? ControlButton::NEXT_TARGET : ControlButton::PREVIOUS_TARGET, animation_seconds());
	render();
}

void Overlay::release_target()
{
	if (!target_capture)
	{
		return;
	}

	{
		std::lock_guard lock(mutex);
		held_target.reset();
	}

	// ReleaseCapture can synchronously send WM_CAPTURECHANGED.
	const HWND captured = target_capture;
	target_capture = nullptr;

	if (GetCapture() == captured)
	{
		ReleaseCapture();
	}
}

std::optional<TargetStep> Overlay::consumeTargetStep(bool suspended)
{
	std::lock_guard lock(mutex);

	// Never apply clicks from the retained roster to the first frame of a new fight.
	if (target_step_at || latest_summary.suspended != suspended)
	{
		return std::nullopt;
	}

	const auto now = std::chrono::steady_clock::now();

	if (!target_clicks.empty())
	{
		const auto step = target_clicks.front();
		target_clicks.pop_front();
		target_step_at = now;
		return step;
	}

	if (!held_target || now < target_repeat_at)
	{
		return std::nullopt;
	}

	target_step_at = now;
	return held_target;
}

void Overlay::target_frame_presented(std::chrono::steady_clock::time_point snapshot)
{
	using namespace std::chrono_literals;
	std::lock_guard lock(mutex);

	// A frame already being painted when the decoder took the step cannot acknowledge it.
	if (!target_step_at || snapshot <= *target_step_at)
	{
		return;
	}

	target_step_at.reset();

	if (held_target)
	{
		const auto now = std::chrono::steady_clock::now();
		// Start the dwell time at presentation, never catch up by skipping numbers.
		const auto held = now - target_pressed_at;
		const auto interval = held < 1s ? 300ms : (held < 2s ? 200ms : 150ms);
		target_repeat_at = std::max(target_repeat_at, now + interval);
	}
}

void Overlay::showError(std::string message)
{
	std::lock_guard lock(mutex);
	error_text = std::move(message);
}

void Overlay::clearError(std::string_view message)
{
	std::lock_guard lock(mutex);

	if (error_text == message)
	{
		error_text.clear();
	}
}

void Overlay::showRecordingError(std::string message)
{
	std::lock_guard lock(mutex);
	recording_error = std::move(message);
}

void Overlay::release_render_resources()
{
	animation.reset();
	release_render_target();
	delete font_family;
	font_family = nullptr;
	delete fonts;
	fonts = nullptr;

	const auto release_icon = [](Bitmap *&icon, IStream *&stream) {
		delete icon;
		icon = nullptr;

		if (stream)
		{
			stream->Release();
			stream = nullptr;
		}
	};

	for (int id = 1; id <= MAX_WEAPON_ID; ++id)
	{
		release_icon(weapon_icons[id], weapon_streams[id]);
	}

	for (std::size_t index = 1; index < std::size(charge_icons); ++index)
	{
		release_icon(charge_icons[index], charge_streams[index]);
	}

	release_icon(skull_icon, skull_stream);
}

void Overlay::release_render_target()
{
	delete frame;
	frame = nullptr;

	if (dib_dc)
	{
		if (dib && dib_old)
		{
			SelectObject(dib_dc, dib_old);
		}

		DeleteDC(dib_dc);
		dib_dc = nullptr;
	}

	if (dib)
	{
		DeleteObject(dib);
		dib = nullptr;
	}

	dib_old = nullptr;
	dib_bits = nullptr;
	dib_width = 0;
	dib_height = 0;
}

void Overlay::run()
{
	GdiplusStartupInput gdiplus_input;

	if (GdiplusStartup(&gdiplus_token, &gdiplus_input, nullptr) != Ok)
	{
		throw std::runtime_error("GDI+ startup failed");
	}

	try
	{
		// GDI+ keeps the embedded font in memory and simulates bold from regular.
		font_bytes = load_resource(IDR_FONT);

		if (font_bytes.empty())
		{
			throw std::runtime_error("Embedded font missing");
		}

		fonts = new PrivateFontCollection();
		font_family = new FontFamily();
		int found = 0;

		if (fonts->AddMemoryFont(font_bytes.data(), static_cast<INT>(font_bytes.size())) != Ok || fonts->GetFamilies(1, font_family, &found) != Ok || found != 1)
		{
			throw std::runtime_error("Font loading failed");
		}

		// Decode each embedded weapon icon once; the backing stream stays alive
		// for the bitmap's lifetime (Bitmap::FromStream reads lazily).
		for (int id = 1; id <= MAX_WEAPON_ID; ++id)
		{
			const std::vector<std::uint8_t> bytes = load_resource(WEAPON_RESOURCE[id]);

			if (bytes.empty())
			{
				throw std::runtime_error("Embedded weapon icon missing");
			}

			weapon_icons[id] = load_bitmap(bytes, weapon_streams[id]);

			if (!weapon_icons[id])
			{
				throw std::runtime_error("Embedded weapon icon decode failed");
			}
		}

		static_assert(std::size(CHARGE_RESOURCE) == CHARGE_ICON_COUNT);

		for (std::size_t index = 1; index < std::size(CHARGE_RESOURCE); ++index)
		{
			charge_icons[index] = load_bitmap(load_resource(CHARGE_RESOURCE[index]), charge_streams[index]);

			if (!charge_icons[index] || charge_icons[index]->GetWidth() != 32 || charge_icons[index]->GetHeight() != 32)
			{
				throw std::runtime_error("Embedded charge icon decode failed");
			}
		}

		// Shared bitmap for the death labels that have room for an icon.
		{
			const std::vector<std::uint8_t> bytes = load_resource(IDR_SKULL);

			if (bytes.empty())
			{
				throw std::runtime_error("Embedded skull icon missing");
			}

			skull_icon = load_bitmap(bytes, skull_stream);

			if (!skull_icon)
			{
				throw std::runtime_error("Embedded skull icon decode failed");
			}
		}

		// Window.
		animation = std::make_unique<OverlayAnimation>();
		animation->skill_icons = load_pargb_bitmap(IDR_SKILL_ICONS);
		animation->death_slash = load_indexed_atlas(IDR_DEATH_SLASH, 768, 45, DEATH_SLASH_FRAMES);
		animation->max_hit = load_indexed_atlas(IDR_MAX_HIT, 804, 45, MAX_HIT_FRAMES);
		animation->defense_glass = load_indexed_atlas(IDR_DEFENSE_GLASS, 204, 39, DEFENSE_PHASES * DEFENSE_FRAMES);
		animation->q_vortex = load_pargb_bitmap(IDR_Q_VORTEX);

		if (!animation->q_vortex)
		{
			throw std::runtime_error("Embedded Q vortex decode failed");
		}

		animation->q_ripple = load_pargb_bitmap(IDR_Q_RIPPLE);

		if (!animation->q_ripple || animation->q_ripple->GetWidth() != Q_RIPPLE_FRAME_SIZE || animation->q_ripple->GetHeight() != Q_RIPPLE_FRAME_SIZE * Q_RIPPLE_FRAMES)
		{
			throw std::runtime_error("Embedded Q ripple decode failed");
		}

		std::unique_ptr<Bitmap> decoded_liquid(load_bitmap(load_resource(IDR_HP_LIQUID), animation->liquid_stream));

		if (!decoded_liquid || decoded_liquid->GetWidth() != HP_TEXTURE_W || decoded_liquid->GetHeight() != HP_BAR_H * LIQUID_FRAMES)
		{
			throw std::runtime_error("Embedded HP animation decode failed");
		}

		auto plasma = load_pargb_bitmap(IDR_HP_PLASMA);
		animation->hp_impact = load_pargb_bitmap(IDR_HP_IMPACT);

		if (!plasma || plasma->GetWidth() != 2 * HP_TEXTURE_W || plasma->GetHeight() != HP_BAR_H * LIQUID_FRAMES ||
			!animation->hp_impact || animation->hp_impact->GetWidth() != HP_IMPACT_WIDTH * 2 || animation->hp_impact->GetHeight() != HP_BAR_H * (HP_SWEEP_FRAME + 1))
		{
			throw std::runtime_error("Embedded HP effects decode failed");
		}

		animation->normal_hp = make_hp_fill(*decoded_liquid, *plasma, false);
		animation->q_hp = make_hp_fill(*decoded_liquid, *plasma, true);
		plasma.reset();

		ColorMatrix muted = {};
		muted.m[0][0] = muted.m[0][1] = muted.m[0][2] = 1.6f;
		muted.m[4][0] = muted.m[4][1] = muted.m[4][2] = -0.4f;
		muted.m[3][3] = 0.22f;
		muted.m[4][4] = 1.0f;
		animation->muted_liquid = cache_liquid(*decoded_liquid, muted);

		decoded_liquid.reset();
		animation->liquid_stream->Release();
		animation->liquid_stream = nullptr;

		const HINSTANCE instance = GetModuleHandleW(nullptr);
		WNDCLASSEXW wc{};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = wndproc;
		wc.hInstance = instance;
		wc.lpszClassName = OVERLAY_WINDOW_CLASS;
		wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APPICON));
		wc.hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APPICON));
		wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW

		if (!RegisterClassExW(&wc))
		{
			throw std::runtime_error("Window registration failed");
		}

		const POINT pos = load_window_position();
		{
			const HDC screen = GetDC(nullptr);
			Status status;
			{
				Graphics measure(screen);
				Font font(font_family, TEXT_SIZE, TEXT_STYLE, UnitPixel);
				RectF bounds;
				status = measure.MeasureString(L"ШШ…", -1, &font, PointF{}, &bounds);
				minimum_logical_width = FIXED_ROW_W + static_cast<int>(std::ceil(bounds.Width));
				minimum_message_height = static_cast<int>(std::ceil(2.0f * font.GetHeight(&measure) + 2.0f * MESSAGE_INSET));
			}
			ReleaseDC(nullptr, screen);

			if (status != Ok)
			{
				throw std::runtime_error("Minimum window size measurement failed");
			}
		}

		zoom_percent = load_zoom();
		pinned = load_locked();
		preferred_contribution_width = load_contribution_width();
		minimum_height = physical_extent(HEADER_HEIGHT + minimum_message_height + ROW_HEIGHT + LIST_BOTTOM_PADDING, zoom_percent);
		const SIZE saved_size = load_window_size();
		const int width = std::max(minimum_window_width(), static_cast<int>(saved_size.cx));
		const int height = std::max(minimum_height, static_cast<int>(saved_size.cy));
		mode.store(load_mode(), std::memory_order_relaxed);
		load_list_settings(sort_mode, player_filter);
		window = CreateWindowExW(WINDOW_EX_STYLE, OVERLAY_WINDOW_CLASS, L"", WINDOW_STYLE, pos.x, pos.y, width, height, nullptr, nullptr, instance, this);

		if (!window)
		{
			UnregisterClassW(OVERLAY_WINDOW_CLASS, instance);
			throw std::runtime_error("Window creation failed");
		}

		const SIZE button_size{width, physical_extent(BUTTON_ROW_TOP + BUTTON, zoom_percent)};
		button_window = CreateWindowExW(WINDOW_EX_STYLE, OVERLAY_WINDOW_CLASS, L"", WINDOW_STYLE, pos.x, pos.y, button_size.cx, button_size.cy, window.load(), nullptr, instance, this);

		if (!button_window)
		{
			throw std::runtime_error("Button window creation failed");
		}

		SetWindowPos(window.load(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		SetTimer(window.load(), 1, IDLE_FRAME_MS, nullptr);
		ready_promise.set_value();

		MSG message{};

		while (!stop_requested.load(std::memory_order_relaxed) && GetMessageW(&message, nullptr, 0, 0) > 0)
		{
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
	} catch (...)
	{
		release_render_resources();

		if (const auto hwnd = window.exchange(nullptr))
		{
			DestroyWindow(hwnd);
		}

		UnregisterClassW(OVERLAY_WINDOW_CLASS, GetModuleHandleW(nullptr));
		GdiplusShutdown(gdiplus_token);
		stop_requested.store(true, std::memory_order_relaxed);
		throw;
	}

	release_render_resources();

	if (const auto hwnd = window.exchange(nullptr))
	{
		DestroyWindow(hwnd);
	}

	UnregisterClassW(OVERLAY_WINDOW_CLASS, GetModuleHandleW(nullptr));
	GdiplusShutdown(gdiplus_token);
	stop_requested.store(true, std::memory_order_relaxed);
}

bool Overlay::prepare_render_target(int width, int height)
{
	if (frame && dib_width == width && dib_height == height)
	{
		return true;
	}

	// Keep the last usable surface until every replacement resource is ready.
	std::unique_ptr<Bitmap> next_frame(new Bitmap(width, height, PixelFormat32bppPARGB));

	if (!next_frame || next_frame->GetLastStatus() != Ok)
	{
		return false;
	}

	BITMAPINFO bi{};
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = width;
	bi.bmiHeader.biHeight = -height;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *next_bits = nullptr;
	const HDC screen = GetDC(nullptr);
	const HBITMAP next_dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &next_bits, nullptr, 0);
	ReleaseDC(nullptr, screen);

	if (!next_dib)
	{
		return false;
	}

	const HDC next_dc = CreateCompatibleDC(nullptr);

	if (!next_dc)
	{
		DeleteObject(next_dib);

		return false;
	}

	const HGDIOBJ next_old = SelectObject(next_dc, next_dib);

	if (!next_old || next_old == HGDI_ERROR)
	{
		DeleteDC(next_dc);
		DeleteObject(next_dib);

		return false;
	}

	release_render_target();
	frame = next_frame.release();
	dib = next_dib;
	dib_dc = next_dc;
	dib_old = next_old;
	dib_bits = next_bits;
	dib_width = width;
	dib_height = height;

	return true;
}

bool Overlay::copy_screenshot()
{
	if (!frame || dib_width <= 0 || dib_height <= 0)
	{
		return false;
	}

	// Use the complete frame before moving locked-mode buttons into the popup.
	// An opaque background keeps text readable in applications that discard alpha.
	Bitmap screenshot(dib_width, dib_height, PixelFormat24bppRGB);
	{
		Graphics g(&screenshot);

		if (g.Clear(Color(255, 16, 18, 22)) != Ok || g.DrawImage(frame, 0, 0, dib_width, dib_height) != Ok)
		{
			return false;
		}
	}

	const std::size_t stride = (static_cast<std::size_t>(dib_width) * 3 + 3) & ~std::size_t{3};
	const std::size_t pixels_size = stride * static_cast<std::size_t>(dib_height);
	const HGLOBAL memory = GlobalAlloc(GHND, sizeof(BITMAPINFOHEADER) + pixels_size);
	void *contents = memory ? GlobalLock(memory) : nullptr;

	if (!contents)
	{
		if (memory)
		{
			GlobalFree(memory);
		}

		return false;
	}

	const Rect bounds(0, 0, dib_width, dib_height);
	BitmapData pixels{};

	if (screenshot.LockBits(&bounds, ImageLockModeRead, PixelFormat24bppRGB, &pixels) != Ok)
	{
		GlobalUnlock(memory);
		GlobalFree(memory);

		return false;
	}

	auto *header = static_cast<BITMAPINFOHEADER *>(contents);
	header->biSize = sizeof(BITMAPINFOHEADER);
	header->biWidth = dib_width;
	header->biHeight = dib_height;
	header->biPlanes = 1;
	header->biBitCount = 24;
	header->biCompression = BI_RGB;
	header->biSizeImage = static_cast<DWORD>(pixels_size);
	auto *destination = reinterpret_cast<std::uint8_t *>(header + 1);
	const auto *source = static_cast<const std::uint8_t *>(pixels.Scan0);

	for (int row = 0; row < dib_height; ++row)
	{
		// CF_DIB uses bottom-up scanlines; GDI+ exposes the top row with a signed stride.
		std::memcpy(destination + row * stride, source + static_cast<std::ptrdiff_t>(dib_height - 1 - row) * pixels.Stride, static_cast<std::size_t>(dib_width) * 3);
	}

	screenshot.UnlockBits(&pixels);
	GlobalUnlock(memory);

	if (!OpenClipboard(window.load()))
	{
		GlobalFree(memory);

		return false;
	}

	const bool copied = EmptyClipboard() && SetClipboardData(CF_DIB, memory) != nullptr;
	CloseClipboard();

	if (!copied)
	{
		GlobalFree(memory);
	}

	return copied;
}

void Overlay::render() noexcept
{
	// Layered-window presentation and size corrections can synchronously send WM_SIZE.
	if (rendering)
	{
		return;
	}

	rendering = true;
	// Exceptions must not cross the Windows callback boundary. The timer retries
	// rendering without interrupting capture or discarding the last presented frame.
	try
	{
		render_frame();
	} catch (const std::exception &error)
	{
		OutputDebugStringA(error.what());
	} catch (...)
	{
		OutputDebugStringA("Overlay rendering failed");
	}

	rendering = false;
}

int Overlay::minimum_window_width() const
{
	int width = minimum_logical_width;

	if (!pinned)
	{
		const int required = (MIN_ZOOM_TRACK_PX * 100 + zoom_percent - 1) / zoom_percent;

		// Widening the window can restore padding on both label buttons.
		for (;;)
		{
			const RECT track = zoom_track_rect(width);
			const int missing = required - (track.right - track.left);

			if (missing <= 0)
			{
				break;
			}

			width += missing;
		}
	}

	return physical_extent(width, zoom_percent);
}

void Overlay::update_zoom(int pointer_x)
{
	const int span = zoom_drag_track.right - zoom_drag_track.left;

	if (!zoom_dragging || span <= 0)
	{
		return;
	}

	const auto offset = std::clamp(static_cast<long long>(pointer_x) - zoom_drag_track.left, 0LL, static_cast<long long>(span));
	const int percent = MIN_ZOOM + static_cast<int>((offset * (MAX_ZOOM - MIN_ZOOM) + span / 2) / span);

	if (percent != pending_zoom_percent)
	{
		pending_zoom_percent = percent;
		render();
	}
}

void Overlay::finish_zoom_drag(bool apply)
{
	if (!zoom_dragging)
	{
		return;
	}

	zoom_dragging = false;

	if (apply)
	{
		zoom_percent = pending_zoom_percent;
	}

	if (GetCapture() == window.load())
	{
		ReleaseCapture();
	}

	render();
	RECT rect{};

	if (GetWindowRect(window.load(), &rect))
	{
		save_window_geometry(rect, zoom_percent, preferred_contribution_width);
	}
}

void Overlay::update_splitter(int pointer_x)
{
	if (!splitter_dragging)
	{
		return;
	}

	RECT client{};
	GetClientRect(window.load(), &client);
	const int width = std::max(minimum_logical_width, logical_extent(client.right, zoom_percent));
	const POINT point = logical_point(POINT{pointer_x, 0}, zoom_percent);
	const auto boundary = static_cast<long long>(point.x) - splitter_grab_offset;
	const auto requested = Layout{width}.dps_x() - COLUMN_GAP - boundary;
	const int maximum = BAR_W + (width - minimum_logical_width);
	const int next = static_cast<int>(std::clamp(requested, static_cast<long long>(BAR_W), static_cast<long long>(maximum)));

	if (next != preferred_contribution_width)
	{
		preferred_contribution_width = next;
		render();
	}
}

void Overlay::finish_splitter_drag()
{
	if (!splitter_dragging)
	{
		return;
	}

	splitter_dragging = false;

	if (GetCapture() == window.load())
	{
		ReleaseCapture();
	}

	RECT rect{};

	if (GetWindowRect(window.load(), &rect))
	{
		save_window_geometry(rect, zoom_percent, preferred_contribution_width);
	}
}

void Overlay::update_window_drag(POINT screen_point) noexcept
{
	if (!window_dragging)
	{
		return;
	}

	try
	{
		const auto dx = static_cast<long long>(screen_point.x) - window_drag_origin.x;
		const auto dy = static_cast<long long>(screen_point.y) - window_drag_origin.y;
		const bool from_left = resize_edge == HTLEFT || resize_edge == HTTOPLEFT || resize_edge == HTBOTTOMLEFT;
		const bool from_right = resize_edge == HTRIGHT || resize_edge == HTTOPRIGHT || resize_edge == HTBOTTOMRIGHT;
		const bool from_top = resize_edge == HTTOP || resize_edge == HTTOPLEFT || resize_edge == HTTOPRIGHT;
		const bool from_bottom = resize_edge == HTBOTTOM || resize_edge == HTBOTTOMLEFT || resize_edge == HTBOTTOMRIGHT;
		auto left = static_cast<long long>(window_drag_rect.left);
		auto top = static_cast<long long>(window_drag_rect.top);
		const auto right = static_cast<long long>(window_drag_rect.right) + (from_right ? dx : 0);
		const auto bottom = static_cast<long long>(window_drag_rect.bottom) + (from_bottom ? dy : 0);
		UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
		int width = 0;
		int height = 0;

		if (resize_edge == HTNOWHERE)
		{
			left += dx;
			top += dy;
			flags |= SWP_NOSIZE;
		} else
		{
			left += from_left ? dx : 0;
			top += from_top ? dy : 0;
			const auto maximum = static_cast<long long>(std::numeric_limits<int>::max());
			width = static_cast<int>(std::clamp(right - left, static_cast<long long>(minimum_window_width()), maximum));

			if (from_left)
			{
				left = right - width;
			}

			const int message_height = measure_message_height(animation->measured_message, logical_extent(width, zoom_percent));
			minimum_height = physical_extent(HEADER_HEIGHT + std::max(minimum_message_height, message_height + animation->unassigned_height) + ROW_HEIGHT + LIST_BOTTOM_PADDING, zoom_percent);
			height = static_cast<int>(std::clamp(bottom - top, static_cast<long long>(minimum_height), maximum));

			if (from_top)
			{
				top = bottom - height;
			}
		}

		const auto coordinate = [](long long value) {
			return static_cast<int>(std::clamp(value, static_cast<long long>(std::numeric_limits<int>::min()), static_cast<long long>(std::numeric_limits<int>::max())));
		};
		// Keep off-screen coordinates and large dimensions out of native frame validation.
		SetWindowPos(window.load(), nullptr, coordinate(left), coordinate(top), width, height, flags);
	} catch (const std::exception &error)
	{
		OutputDebugStringA(error.what());
	} catch (...)
	{
		OutputDebugStringA("Overlay drag failed");
	}
}

void Overlay::finish_window_drag()
{
	if (!window_dragging)
	{
		return;
	}

	window_dragging = false;
	resize_edge = HTNOWHERE;

	if (GetCapture() == window.load())
	{
		ReleaseCapture();
	}

	RECT rect{};

	if (GetWindowRect(window.load(), &rect))
	{
		save_window_geometry(rect, zoom_percent, preferred_contribution_width);
	}
}

int Overlay::measure_message_height(const std::wstring &message, int width)
{
	auto &visual = *animation;

	if (message == visual.measured_message && width == visual.message_width)
	{
		return visual.message_height;
	}

	int height = 0;

	if (!message.empty())
	{
		const HDC screen = GetDC(nullptr);
		Status status;
		{
			Graphics measure(screen);
			Font font(font_family, TEXT_SIZE, TEXT_STYLE, UnitPixel);
			StringFormat format;
			// Even one character per line fits; measurement has no fixed height ceiling.
			const float measure_height = 2.0f * static_cast<float>(message.size() + 1) * font.GetHeight(&measure);
			const RectF text_layout(0.0f, 0.0f, static_cast<float>(width - 2 * MARGIN), measure_height);
			RectF bounds;
			status = measure.MeasureString(message.c_str(), -1, &font, text_layout, &format, &bounds);
			const double text_height = std::ceil(bounds.Height + 2 * MESSAGE_INSET);
			const int max_text_height = std::numeric_limits<int>::max() - HEADER_HEIGHT - ROW_HEIGHT - LIST_BOTTOM_PADDING;

			if (status == Ok && (!std::isfinite(text_height) || text_height > max_text_height))
			{
				status = ValueOverflow;
			}

			if (status == Ok)
			{
				height = std::max(ROW_HEIGHT, static_cast<int>(text_height));
			}
		}
		ReleaseDC(nullptr, screen);

		if (status != Ok)
		{
			throw std::runtime_error("Message measurement failed");
		}
	}

	// Transient measurement failures never replace a usable cache entry.
	visual.measured_message = message;
	visual.message_width = width;
	visual.message_height = height;

	return height;
}

void Overlay::render_frame()
{
	const HWND hwnd = window.load();

	if (!hwnd || !font_family)
	{
		return;
	}

	RECT client{};
	GetClientRect(hwnd, &client);
	const float scale = zoom_percent / 100.0f;
	const int pixel_width = std::max(minimum_window_width(), static_cast<int>(client.right));
	const int width = logical_extent(pixel_width, zoom_percent);
	const int available_contribution_width = BAR_W + (width - minimum_logical_width);
	const Layout layout{width, std::clamp(preferred_contribution_width, BAR_W, available_contribution_width)};

	CombatSummary summary;
	std::chrono::steady_clock::time_point snapshot;
	std::string error;
	std::string recording;
	{
		std::lock_guard lock(mutex);
		summary = latest_summary;
		snapshot = summary_updated_at;

		// The snapshot and window refresh independently; age the countdown at draw time.
		const double age = std::chrono::duration<double>(std::chrono::steady_clock::now() - snapshot).count();
		summary.snapshot_seconds += age;

		if (summary.target_cast_remaining > 0.0)
		{
			summary.target_cast_remaining = std::max(0.0, summary.target_cast_remaining - age);
			summary.target_q_attack = summary.target_q_attack && summary.target_cast_remaining > 0.0;
		}

		for (auto &[key, defense] : summary.caster_defenses)
		{
			defense.age += age;
			defense.remaining = std::max(0.0, defense.remaining - age);
		}

		error = error_text;
		recording = recording_error;
	}

	if (mode.load(std::memory_order_relaxed) == CaptureMode::RawSocket && error.starts_with("Npcap не установлен."))
	{
		// The capture thread can still publish the old backend's error after a mode switch.
		error.clear();
	}

	const auto damage_order = casters_by_damage(summary);
	const auto order = list_order(summary, damage_order, sort_mode, player_filter);
	std::map<CasterKey, int> damage_ranks;

	for (std::size_t rank = 0; rank < damage_order.size(); ++rank)
	{
		damage_ranks.emplace(damage_order[rank], static_cast<int>(rank) + 1);
	}

	// A death-marker row sits between the target name and the HP bar. Its space
	// is always reserved while combat is shown, so the HP bar and the list below
	// never shift when the first marker appears; markers are drawn only when at
	// least one player died and the target's maximum HP is known.
	const bool has_death_row = summary.started && error.empty() && !summary.death_marks.empty() && summary.target_max_hp > 0;
	const bool show_cycle = summary.started && summary.target_count >= 2 && summary.target_position != 0;
	const float hp_bar_y = static_cast<float>(HP_BAR_Y_WITH_DEATH);
	const int header_height = static_cast<int>(hp_bar_y) + HP_BAR_H + 4;
	const RectF hp_bar(MARGIN, hp_bar_y, static_cast<float>(layout.hp_right() - MARGIN), HP_BAR_H);

	// While idle, put the error directly below the buttons.
	const int content_top = summary.started ? header_height : NAME_Y;
	// Capture errors replace the list. The name hint accompanies the ID rows.
	// Use the roster for warnings so resizing cannot toggle the warning and row count in a loop.
	const int candidates = error.empty() ? static_cast<int>(order.size()) : 0;
	const bool names_missing = candidates > 0 && std::none_of(order.begin(), order.begin() + candidates, [&](const CasterKey &caster) {
		return summary.caster_names.contains(caster);
	});
	const std::wstring body = names_missing
								  ? L"Имена и оружие игроков неизвестны.\nВступите в группу или перезайдите в подземелье."
								  : utf8_to_wide(error);
	// Filtering the list does not change capture limitations for this fight.
	const auto roster_size = error.empty() ? summary.casters.size() : 0;
	const std::wstring message = overlay_message(body, mode.load(std::memory_order_relaxed), recording, roster_size > 12);

	auto &visual = *animation;
	const int message_height = measure_message_height(message, width);
	const double unassigned_share = error.empty() ? share_fraction(summary.unassigned_damage, summary.total_damage) : 0.0;
	visual.unassigned_height = unassigned_share >= UNASSIGNED_MIN_SHARE ? UNASSIGNED_HEIGHT : 0;
	minimum_height = physical_extent(HEADER_HEIGHT + std::max(minimum_message_height, message_height + visual.unassigned_height) + ROW_HEIGHT + LIST_BOTTOM_PADDING, zoom_percent);
	const int pixel_height = std::max(minimum_height, static_cast<int>(client.bottom));
	const int height = logical_extent(pixel_height, zoom_percent);
	const double now = animation_seconds();
	const bool changed_sort = visual.sort_mode != sort_mode;
	const bool reset_animation = !summary.started || visual.target != summary.target_id || summary.total_damage < visual.last_damage;

	if (reset_animation)
	{
		visual.rows.clear();
		visual.q_visible = false;
		visual.q_started = 0.0;
		visual.q_previous = 0.0;
	}

	const int viewport = height - content_top - message_height - visual.unassigned_height - LIST_BOTTOM_PADDING;
	auto &expansion = visual.expansion;
	const auto previous = expansion.shown;
	expansion.update(summary, order, visual.filter != player_filter);
	visual.filter = player_filter;

	const bool show_incoming = expansion.mode == ControlButton::DEATHS;

	if (expansion.shown && !show_incoming)
	{
		sort_skills(summary.casters.at(*expansion.shown), sort_mode);
	}

	const bool changed_table = previous != expansion.shown;
	bool truncated = false;
	bool opening = false;
	bool follow_tables = changed_table;
	int row_top = 0;
	int end = 0;

	while (end < candidates && row_top + ROW_HEIGHT <= viewport)
	{
		const auto &key = order[end];
		auto &row = visual.rows[key];
		const auto &stat = summary.casters.at(key);
		std::size_t lines = 0;

		if (key == expansion.shown)
		{
			lines = show_incoming ? std::max<std::size_t>(1, stat.incoming_hits.size()) : stat.skills.size();
		}

		const int full_height = skill_table_height(lines);
		const int room = viewport - row_top - ROW_HEIGHT;
		truncated = truncated || full_height - SKILL_GAP > room;

		// Follow the expanding tables directly; only rank changes need a second transition.
		row.position.set(row_top, now, ROW_MOVE_SECONDS, follow_tables);

		if (!lines || changed_table)
		{
			row.table_height.set(0, now, SKILL_EXPAND_SECONDS, true);
		}

		row.table_height.set(std::min(full_height, room), now, SKILL_EXPAND_SECONDS);
		const int height_now = std::min({room, full_height, static_cast<int>(std::round(row.table_height.value(now)))});
		follow_tables = follow_tables || row.table_pixels != height_now;
		row.table_pixels = height_now;
		opening = opening || row.table_height.active(now);
		row_top += ROW_HEIGHT + height_now;
		++end;
	}

	const auto visible = std::span(order).first(end);
	splitter_rect = RECT{layout.bar_x() - COLUMN_GAP, std::max(HEADER_HEIGHT, content_top + message_height), layout.bar_x(), height - LIST_BOTTOM_PADDING};

	// Resolve each death to its visible list rank and place its mark at the
	// target's HP fraction at that death. Ranks beyond the visible list are skipped.
	std::vector<std::pair<float, int>> death_markers;
	std::map<int, int> death_slashes;

	if (has_death_row)
	{
		std::map<CasterKey, int> rank_by_caster;

		for (int rank = 1; rank <= end; ++rank)
		{
			rank_by_caster.try_emplace(order[rank - 1], rank);
		}

		for (const auto &mark : summary.death_marks)
		{
			const auto found = rank_by_caster.find(mark.caster);

			if (found == rank_by_caster.end())
			{
				continue;
			}

			const double fraction = std::clamp(static_cast<double>(mark.target_hp) / static_cast<double>(summary.target_max_hp), 0.0, 1.0);
			death_markers.emplace_back(hp_bar.X + static_cast<float>(fraction * hp_bar.Width), found->second);

			if (const auto tile = death_slash_frame(summary, mark))
			{
				death_slashes[found->second - 1] = *tile;
			}
		}
	}

	// Damage-share outlines on the HP bar's empty portion: one unfilled segment per
	// visible row, retaining damage order, positions and colours in every sort mode.
	std::vector<DamageShareSegment> hp_segments;

	if (summary.started && summary.has_target_hp && summary.target_max_hp > 0 && (!visible.empty() || unassigned_share > 0.0) && summary.total_damage > 0)
	{
		hp_segments = hp_damage_segments(summary, damage_order, visible);
	}

	visual.target = summary.target_id;
	visual.last_damage = summary.total_damage;
	visual.sort_mode = sort_mode;
	visual.damage.set(static_cast<double>(summary.total_damage), now, NUMBER_SECONDS, reset_animation);
	visual.healing.set(static_cast<double>(summary.total_healing), now, NUMBER_SECONDS, reset_animation);
	visual.hp.set(static_cast<double>(summary.target_hp), now, NUMBER_SECONDS, reset_animation || summary.target_hp == 0);
	update_hp_trail(visual.hp_trail, summary, now, reset_animation);
	visual.elapsed.set(summary.elapsed, now, NUMBER_SECONDS, reset_animation);
	visual.reset_countdown.set(summary.reset_countdown, now, NUMBER_SECONDS, reset_animation || !visual.countdown_visible || summary.reset_countdown == 0);
	visual.countdown_visible = summary.reset_countdown > 0;
	bool transitioning = visual.damage.active(now) || visual.healing.active(now) || visual.hp.active(now) || visual.elapsed.active(now) || visual.reset_countdown.active(now);
	bool moving = opening || !death_slashes.empty();

	// Raster text caches must have enough pixels for the selected zoom.
	const int density = (zoom_percent + 99) / 100;
	visual.numbers.setDensity(density);
	const bool damage_metric = shows_dps(sort_mode);

	if (damage_metric && !visible.empty())
	{
		prepare_dps_rush(visual, zoom_percent);
	}

	for (int rank = 0; rank < end; ++rank)
	{
		const CasterKey &key = order[rank];
		const CasterStat &stat = summary.casters.at(key);
		auto &row = visual.rows[key];
		row.damage.set(static_cast<double>(stat.damage), now, NUMBER_SECONDS, stat.stale || stat.stopped);
		row.healing.set(static_cast<double>(stat.healing), now, NUMBER_SECONDS, stat.stale || stat.stopped);
		row.metric.set(row_metric(stat, sort_mode), now, NUMBER_SECONDS, changed_sort || sort_mode == SortMode::MAX_HIT || (damage_metric && (stat.stale || stat.stopped)));
		row.damage_share.set(share_fraction(stat.damage, summary.total_damage), now, NUMBER_SECONDS);
		update_dps_trend(row.dps_trend, stat.dps, now, changed_sort || !damage_metric || stat.stale || stat.stopped);
		update_dps_rush(row, now, now - visual.last_frame, changed_sort);
		update_peak_hit(row.peak, stat, summary, now);
		transitioning = transitioning || row.position.active(now) || row.damage.active(now) || row.healing.active(now) || row.metric.active(now) || row.damage_share.active(now) || row.dps_trend.intensity.active(now);
		moving = moving || row.peak.fast_frame(now) || row.position.active(now);
		cache_row_identity(row, key, rank + 1, summary, font_family, weapon_icons, charge_icons[static_cast<std::size_t>(stat.charge)], layout, density);
	}

	// Keep only visible identities; target history and hidden rows do not grow a cache.
	std::erase_if(visual.rows, [&](const auto &entry) {
		return std::find(visible.begin(), visible.end(), entry.first) == visible.end();
	});
	const bool ambient = summary.started && (!visible.empty() || (summary.has_target_hp && summary.target_max_hp > 0));

	if (ambient && visual.last_frame > 0.0)
	{
		visual.ambient_time += now - visual.last_frame;
	}

	visual.last_frame = now;

	if (summary.target_q_attack && !visual.q_visible)
	{
		visual.q_previous = visual.q_started;
		visual.q_started = now;
	} else if (summary.target_q_attack && now - visual.q_started >= Q_BEAT_SECONDS)
	{
		// Stay on cadence after a delayed frame without replaying missed beats.
		visual.q_started = now - std::fmod(now - visual.q_started, Q_BEAT_SECONDS);
		visual.q_previous = visual.q_started - Q_BEAT_SECONDS;
	}

	visual.q_visible = summary.target_q_attack;
	const bool q_ripple = visual.q_started > 0.0 && now - visual.q_started < Q_RIPPLE_SECONDS;
	const bool button_feedback = std::any_of(visual.button_pressed_at.begin(), visual.button_pressed_at.end(), [&](double pressed_at) {
		return now - pressed_at < BUTTON_PRESS_SECONDS;
	});
	const bool defense_effect = std::any_of(visible.begin(), visible.end(), [&](const CasterKey &key) {
		const auto defense = summary.caster_defenses.find(key);

		return defense != summary.caster_defenses.end() && defense->second.remaining > 0.0;
	});
	moving = moving || q_ripple || button_feedback || defense_effect;
	const UINT frame_ms = moving ? FAST_FRAME_MS : (ambient || transitioning ? AMBIENT_FRAME_MS : IDLE_FRAME_MS);

	if (frame_ms != visual.frame_ms)
	{
		SetTimer(hwnd, 1, frame_ms, nullptr);
		visual.frame_ms = frame_ms;
	}

	CombatSummary displayed_hp;
	displayed_hp.has_target_hp = summary.has_target_hp;
	displayed_hp.target_hp = animated_count(visual.hp, summary.target_hp, now);
	displayed_hp.target_max_hp = summary.target_max_hp;
	displayed_hp.target_max_hp_exact = summary.target_max_hp_exact;
	const auto displayed_damage = animated_count(visual.damage, summary.total_damage, now);
	const auto displayed_healing = animated_count(visual.healing, summary.total_healing, now);

	if (!prepare_render_target(pixel_width, pixel_height))
	{
		return;
	}

	// Content may raise the minimum, but never shrink a user-selected viewport.
	if (client.right != pixel_width || client.bottom != pixel_height)
	{
		RECT rect{};
		GetWindowRect(hwnd, &rect);
		const bool from_top = resize_edge == HTTOP || resize_edge == HTTOPLEFT || resize_edge == HTTOPRIGHT;
		const int top = from_top ? rect.bottom - pixel_height : rect.top;
		SetWindowPos(hwnd, nullptr, rect.left, top, pixel_width, pixel_height, SWP_NOZORDER | SWP_NOACTIVATE);
		GetWindowRect(hwnd, &rect);
		save_window_geometry(rect, zoom_percent, preferred_contribution_width);
	}

	{
		Graphics g(frame);
		g.ScaleTransform(scale, scale);
		g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
		g.SetSmoothingMode(SmoothingModeAntiAlias);
		g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
		// Nonzero alpha also makes the rounded corners usable as resize handles.
		g.Clear(Color(pinned ? 0 : 1, 0, 0, 0));

		// The unlocked panel gives the entire area a nonzero alpha for dragging.
		if (!pinned)
		{
			fill_rounded(g, PANEL_BACKGROUND, RectF(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)), PANEL_CORNER_RADIUS);
			draw_zoom(g, font_family, width, zoom_dragging ? pending_zoom_percent : zoom_percent);
		}

		auto draw_label = [&](const wchar_t *text, Color color, const RectF &layout, StringAlignment alignment, float size = TEXT_SIZE) {
			StringFormat fmt;
			fmt.SetAlignment(alignment);
			fmt.SetLineAlignment(StringAlignmentCenter);
			fmt.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
			draw_text_label(g, text, font_family, size, color, layout, &fmt);
		};

		if (summary.started)
		{
			std::wstring target = L"—";

			if (summary.target_id)
			{
				if (!summary.target_name.empty())
				{
					target = utf8_to_wide(summary.target_name);
				} else
				{
					target = L"#" + std::to_wstring(summary.target_id);
				}
			}

			draw_target_line(g, target.c_str(), summary.target_rank, visual.elapsed.value(now), font_family, layout);

			if (show_cycle)
			{
				draw_target_controls(g, font_family, summary, visual, now);
			}

			const auto &hp_fill = summary.target_q_attack ? visual.q_hp : visual.normal_hp;
			draw_hp_bar(g, displayed_hp, font_family, hp_bar_y, layout, hp_fill.color);

			if (summary.has_target_hp && summary.target_max_hp > 0)
			{
				const float hp_fraction = static_cast<float>(std::min(1.0, static_cast<double>(displayed_hp.target_hp) / static_cast<double>(summary.target_max_hp)));
				draw_liquid(g, visual, hp_bar, hp_fraction, now);
				draw_hp_damage_shares(g, hp_bar, hp_fraction, hp_segments);
			}

			if (summary.target_q_attack)
			{
				draw_hp_glow(g, hp_bar);
			}

			if (has_death_row)
			{
				auto &deaths = visual.death_layout;

				if (deaths.markers != death_markers || deaths.x != hp_bar.X || deaths.width != hp_bar.Width || deaths.zoom != zoom_percent)
				{
					auto labels = layout_death_labels(g, death_markers, font_family, hp_bar, skull_icon != nullptr);
					deaths = {std::move(death_markers), std::move(labels), hp_bar.X, hp_bar.Width, zoom_percent};
				}

				draw_death_markers(g, deaths, font_family, hp_bar, static_cast<float>(HP_BAR_Y), DEATH_ROW_H, skull_icon);
			}

			// HP digits go on top of everything that crosses the bar.
			draw_hp_values(g, displayed_hp, font_family, hp_bar_y, layout);

			if (summary.target_q_attack)
			{
				draw_q_indicator(g, hp_bar, *visual.q_vortex, now - visual.q_started, now);
			}
		}

		int y = content_top;

		if (message_height > 0)
		{
			StringFormat fmt; // default: word wrap
			RectF message_layout(static_cast<float>(MARGIN), static_cast<float>(y) + MESSAGE_INSET, static_cast<float>(width - 2 * MARGIN), static_cast<float>(message_height) - 2 * MESSAGE_INSET);
			draw_text_label(g, message.c_str(), font_family, TEXT_SIZE, ERROR_TEXT, message_layout, &fmt);
			y += message_height;
		}

		if (visual.unassigned_height)
		{
			// This is a target-wide remainder, never a ranked or filterable player.
			constexpr auto label = L"Неучтенный урон";
			const float available = static_cast<float>(layout.name_width());
			const float size = UNASSIGNED_TEXT_SIZE * std::min(1.0f, available / measure_label(g, label, font_family, UNASSIGNED_TEXT_SIZE));
			draw_label(label, ERROR_TEXT, RectF(NAME_X, static_cast<float>(y) + center_nudge(size), available, UNASSIGNED_HEIGHT), StringAlignmentNear, size);

			CasterStat remainder;
			remainder.damage = summary.unassigned_damage;
			draw_contributions(g, font_family, remainder, summary.total_damage, 0, ERROR_TEXT, static_cast<float>(y), visual.numbers, visual.ambient_time, unassigned_share, layout, UNASSIGNED_TEXT_SIZE);
			y += visual.unassigned_height;
		}

		if (!visible.empty())
		{
			std::vector<int> paint_order;

			for (int rank = 0; rank < end; ++rank)
			{
				paint_order.push_back(rank);
			}

			// Rising rows pass in front; transparency is preserved during crossings.
			std::stable_sort(paint_order.begin(), paint_order.end(), [&](int a, int b) {
				const auto priority = [&](int index) {
					const auto &position = visual.rows.at(order[index]).position;

					return position.active(now) ? (position.rising() ? 2 : 1) : 0;
				};

				return priority(a) < priority(b);
			});
			const GraphicsState saved = g.Save();
			g.SetClip(RectF(0.0f, static_cast<float>(y), static_cast<float>(width), static_cast<float>(height - LIST_BOTTOM_PADDING - y)));

			for (int index : paint_order)
			{
				const CasterKey &caster = order[index];
				const CasterStat &stat = summary.casters.at(caster);
				auto &row = visual.rows.at(caster);
				const float row_y = std::round(static_cast<float>(y + row.position.value(now)));
				const Color player_color = rank_color(damage_ranks.at(caster));

				const double row_time = visual.ambient_time + static_cast<double>(caster.entity_id % 17) * 0.31;
				const double phase = ambient ? std::fmod(row_time, GLINT_PERIOD_SECONDS) : GLINT_PERIOD_SECONDS;

				if (row.table_pixels >= SKILL_HEIGHT)
				{
					const int lines = row.table_pixels / SKILL_HEIGHT;
					draw_player_table(g, font_family, skull_icon, visual, phase, stat, row, now, player_color, layout, row_y + ROW_HEIGHT, lines, sort_mode, changed_sort);
				}

				std::erase_if(row.skills, [&](const auto &entry) {
					return entry.second.last_draw != now;
				});

				const bool record = row.peak.active(now);
				const double peak_age = now - row.peak.started;

				if (record)
				{
					const RectF area(MARGIN, row_y, static_cast<float>(width - 2 * MARGIN), ROW_HEIGHT);
					draw_peak_background(g, *visual.max_hit, row.peak, peak_age, area);
				}

				if (const auto defense = summary.caster_defenses.find(caster); defense != summary.caster_defenses.end())
				{
					draw_defense_glass(g, row_y, defense->second, layout, *visual.defense_glass);
				}

				// Paint both the silhouette and its highlight behind the opaque rank.
				if (stat.affiliation != Affiliation::UNKNOWN)
				{
					auto &icon = visual.member_icons[stat.affiliation];

					if (!icon)
					{
						icon = make_member_icon(stat.affiliation);
					}

					constexpr int X = RANK_X + (RANK_W - ROW_HEIGHT) / 2;
					draw_icon(g, icon.get(), X, static_cast<int>(row_y), ROW_HEIGHT);
					draw_icon_glint(g, icon.get(), X, static_cast<int>(row_y), ROW_HEIGHT, phase, visual);
				}

				g.DrawImage(row.image.get(), 0, static_cast<int>(row_y), layout.bar_x(), ROW_HEIGHT);

				CasterStat displayed;
				displayed.damage = animated_count(row.damage, stat.damage, now);
				displayed.healing = animated_count(row.healing, stat.healing, now);
				draw_player_contributions(g, font_family, visual, row, displayed, displayed_damage, displayed_healing, player_color, row_y, phase, layout, now, zoom_percent);
				const RectF metric_cell = layout.metric_cell(row_y, ROW_HEIGHT);

				if (damage_metric)
				{
					draw_dps_rush(g, *visual.dps_rush, metric_cell, row.rush_level, row_time);
				}

				const Color metric_color = damage_metric ? dps_trend_color(row.dps_trend.intensity.value(now)) : sort_color(sort_mode);
				visual.numbers.draw(g, metric_label(row.metric.value(now), sort_mode, stat.peakHit()), font_family, metric_color, metric_cell, StringAlignmentFar);

				if (ambient)
				{
					const auto &identity = row.identity;

					const int icon_y = static_cast<int>(row_y) + (ROW_HEIGHT - WEAPON_ICON) / 2;
					draw_icon_glint(g, weapon_icons[identity.first_weapon], NAME_X, icon_y, WEAPON_ICON, phase, visual);
					draw_icon_glint(g, weapon_icons[identity.second_weapon], NAME_X + WEAPON_ICON + WEAPON_GAP, icon_y, WEAPON_ICON, phase - ICON_GLINT_DELAY, visual);
					draw_icon_glint(g, charge_icons[static_cast<std::size_t>(identity.charge)], CHARGE_X, icon_y, WEAPON_ICON, phase - 2 * ICON_GLINT_DELAY, visual);
				}

				if (const auto slash = death_slashes.find(index); slash != death_slashes.end())
				{
					const RectF area(MARGIN, row_y, static_cast<float>(width - 2 * MARGIN), ROW_HEIGHT);
					draw_atlas_frame(g, *visual.death_slash, area, slash->second, InterpolationModeBilinear);
				}
			}

			g.Restore(saved);
		}

		if (candidates > end || truncated)
		{
			const SolidBrush dots(WHITE_TEXT);
			const SolidBrush outline(OUTLINE_COLOR);
			const float center = RANK_X + RANK_W * 0.5f;
			const float dot_y = static_cast<float>(height) - LIST_BOTTOM_PADDING * 0.5f;
			// Keep a visible white core at low zoom instead of outlining over it.
			const float size = std::max(4.0f, 3.0f / scale);

			for (int dot = -1; dot <= 1; ++dot)
			{
				const float x = center + dot * 8.0f - size * 0.5f;
				const float top = dot_y - size * 0.5f;
				g.FillEllipse(&outline, x - 1.0f, top - 1.0f, size + 2.0f, size + 2.0f);
				g.FillEllipse(&dots, x, top, size, size);
			}
		}

		if (!pinned)
		{
			bool show_splitter = splitter_dragging;
			POINT pointer{};

			// Poll with the frame so leaving the client or covering the window cannot leave a stale highlight.
			if (!show_splitter && GetCursorPos(&pointer) && WindowFromPoint(pointer) == hwnd && ScreenToClient(hwnd, &pointer))
			{
				show_splitter = splitter_hit_test(splitter_rect, logical_point(pointer, zoom_percent));
			}

			if (show_splitter)
			{
				const SolidBrush divider(SPLITTER_COLOR);
				const int left = splitter_rect.left + (COLUMN_GAP - SPLITTER_WIDTH) / 2;
				g.FillRectangle(&divider, Rect(left, splitter_rect.top, SPLITTER_WIDTH, splitter_rect.bottom - splitter_rect.top));
			}
		}

		const RECT expand = expand_rect();
		const RECT deaths_button = deaths_rect();
		const RECT screenshot = screenshot_rect();
		const RECT reset = reset_rect();
		const RECT pin = pin_rect(width);
		const RECT mode_btn = mode_rect(width);
		const RECT sort = sort_rect(width);
		const RECT filter = filter_rect(width);
		const RECT close = close_rect(width);
		const int rx = static_cast<int>(reset.left);
		const int ry = static_cast<int>(reset.top);
		const int sx = static_cast<int>(screenshot.left);
		const int sy = static_cast<int>(screenshot.top);
		const int px = static_cast<int>(pin.left);
		const int py = static_cast<int>(pin.top);
		const int mx = static_cast<int>(mode_btn.left);
		const int my = static_cast<int>(mode_btn.top);
		const int cx = static_cast<int>(close.left);
		const int cy = static_cast<int>(close.top);
		draw_button_background(g, reset, ControlButton::RESET, visual, now);
		draw_button_background(g, screenshot, ControlButton::SCREENSHOT, visual, now);
		draw_button_background(g, pin, ControlButton::PIN, visual, now);
		draw_button_background(g, mode_btn, ControlButton::MODE, visual, now);
		draw_button_background(g, expand, ControlButton::EXPAND, visual, now);
		draw_button_background(g, deaths_button, ControlButton::DEATHS, visual, now);
		draw_button_background(g, sort, ControlButton::SORT, visual, now);
		draw_button_background(g, filter, ControlButton::FILTER, visual, now);
		draw_button_background(g, close, ControlButton::CLOSE, visual, now);

		draw_reset_icon(g, rx, ry);
		draw_screenshot_icon(g, sx, sy);

		// Idle-reset countdown, to the right of the reset button in the top row.
		if (summary.reset_countdown > 0)
		{
			const float countdown_x = static_cast<float>(reset.right + BUTTON_GAP);
			const int countdown_right = pinned ? sort.left : zoom_rect(width).left;
			const RectF countdown_layout(countdown_x, BUTTON_ROW_TOP + center_nudge(TEXT_SIZE), static_cast<float>(countdown_right - BUTTON_GAP) - countdown_x, BUTTON);
			draw_label(std::to_wstring(animated_count(visual.reset_countdown, summary.reset_countdown, now)).c_str(), Color(255, 236, 158, 74), countdown_layout, StringAlignmentNear);
		}

		draw_lock_icon(g, px, py, pinned);
		draw_mode_icon(g, mx, my, this->mode.load(std::memory_order_relaxed));
		draw_expand_icon(g, expand, expansion.shown && !show_incoming);
		draw_deaths_icon(g, skull_icon, expansion.shown && show_incoming);
		draw_button_label(g, font_family, sort, SORT_LABELS[static_cast<std::size_t>(sort_mode)], sort_color(sort_mode));
		draw_button_label(g, font_family, filter, FILTER_LABELS[static_cast<std::size_t>(player_filter)], filter_color(player_filter));
		draw_close_icon(g, cx, cy);

		if (q_ripple)
		{
			// Only the current and previous beat can overlap at this cadence.
			draw_q_ripple(g, hp_bar, *visual.q_ripple, width, height, now - visual.q_previous);
			draw_q_ripple(g, hp_bar, *visual.q_ripple, width, height, now - visual.q_started);
		}
	}

	// Copy the premultiplied-alpha frame into the DIB and present.
	if (!frame || !dib_dc || !dib_bits)
	{
		return;
	}

	Rect lock_rect(0, 0, dib_width, dib_height);
	BitmapData data{};

	if (frame->LockBits(&lock_rect, ImageLockModeRead, PixelFormat32bppPARGB, &data) != Ok)
	{
		return;
	}

	const std::uint8_t *src = static_cast<const std::uint8_t *>(data.Scan0);
	std::uint8_t *dst = static_cast<std::uint8_t *>(dib_bits);
	const std::size_t row_bytes = static_cast<std::size_t>(dib_width) * 4;

	for (int row = 0; row < dib_height; ++row)
	{
		std::memcpy(dst + static_cast<std::size_t>(row) * row_bytes,
			src + static_cast<std::size_t>(row) * static_cast<std::size_t>(data.Stride),
			row_bytes);
	}

	frame->UnlockBits(&data);

	RECT window_rect{};
	GetWindowRect(hwnd, &window_rect);
	POINT dst_pos{window_rect.left, window_rect.top};
	SIZE size{dib_width, dib_height};
	POINT src_pos{0, 0};
	BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};

	if (pinned)
	{
		// The countdown and target counter stay on the click-through main layer.
		const int header_height_pixels = physical_extent(show_cycle ? NEXT_TARGET_RECT.bottom : BUTTON_ROW_TOP + BUTTON, zoom_percent);
		const std::size_t header_bytes = row_bytes * header_height_pixels;
		auto &header = visual.button_pixels;
		header.resize(header_bytes);
		std::memcpy(header.data(), dst, header.size());
		std::memset(dst, 0, header.size());
		const auto buttons = header_buttons(width, show_cycle);

		for (const RECT &logical_button : buttons)
		{
			const RECT button = physical_rect(logical_button, zoom_percent);
			for (int row = button.top; row < button.bottom; ++row)
			{
				const auto offset = static_cast<std::size_t>(row) * row_bytes + static_cast<std::size_t>(button.left) * 4;
				std::memcpy(dst + offset, header.data() + offset, static_cast<std::size_t>(button.right - button.left) * 4);
			}
		}

		SIZE button_size{pixel_width, header_height_pixels};
		const BOOL presented = UpdateLayeredWindow(button_window, nullptr, &dst_pos, &button_size, dib_dc, &src_pos, 0, &blend, ULW_ALPHA);
		std::memcpy(dst, header.data(), header.size());

		if (!presented)
		{
			return;
		}

		// Avoid compositing the translucent button backgrounds twice.
		for (const RECT &logical_button : buttons)
		{
			const RECT button = physical_rect(logical_button, zoom_percent);
			for (int row = button.top; row < button.bottom; ++row)
			{
				std::memset(dst + static_cast<std::size_t>(row) * row_bytes + static_cast<std::size_t>(button.left) * 4, 0, static_cast<std::size_t>(button.right - button.left) * 4);
			}
		}
	}

	if (!UpdateLayeredWindow(hwnd, nullptr, &dst_pos, &size, dib_dc, &src_pos, 0, &blend, ULW_ALPHA))
	{
		return;
	}

	if (pinned != (IsWindowVisible(button_window) != FALSE))
	{
		// Unlike HTTRANSPARENT, a transparent layered window passes input
		// to windows on other threads, including the game.
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, WINDOW_EX_STYLE | (pinned ? WS_EX_TRANSPARENT : 0));
		ShowWindow(button_window, pinned ? SW_SHOWNOACTIVATE : SW_HIDE);
	}

	cycle_visible = show_cycle;

	if (!cycle_visible)
	{
		release_target();
	}

	target_frame_presented(snapshot);
}

LRESULT CALLBACK Overlay::wndproc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
	auto *self = reinterpret_cast<Overlay *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

	if (message == WM_NCCREATE)
	{
		self = reinterpret_cast<Overlay *>(
			reinterpret_cast<CREATESTRUCTW *>(lparam)->lpCreateParams);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
	}

	switch (message)
	{
		case WM_SYSCOMMAND:
			if (self && hwnd == self->window.load() && ((wparam & 0xfff0) == SC_SIZE || (wparam & 0xfff0) == SC_MOVE))
			{
				return 0;
			}

			break;
		case WM_SIZE:
			if (self && hwnd == self->window.load() && self->button_window)
			{
				self->render();
			}

			break;
		case WM_SETCURSOR:
			if (self && hwnd == self->window.load() && !self->pinned)
			{
				const LRESULT edge = self->window_dragging ? self->resize_edge : LOWORD(lparam);

				if (const auto cursor = window_resize_cursor(edge))
				{
					SetCursor(cursor);
					return TRUE;
				}

				if (self->splitter_dragging || edge == HTCLIENT)
				{
					POINT point{};
					GetCursorPos(&point);
					ScreenToClient(hwnd, &point);
					point = logical_point(point, self->zoom_percent);

					if (self->splitter_dragging || splitter_hit_test(self->splitter_rect, point))
					{
						SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32644))); // IDC_SIZEWE
						return TRUE;
					}
				}
			}

			break;
		case WM_NCHITTEST:
		{
			if (!self)
			{
				break;
			}

			POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
			ScreenToClient(hwnd, &pt);
			RECT client{};
			GetClientRect(hwnd, &client);
			const int width = logical_extent(client.right, self->zoom_percent);

			if (hwnd == self->window.load() && !self->pinned)
			{
				const int border = std::max(1, RESIZE_EDGE * self->zoom_percent / 100);
				const LRESULT edge = resize_hit_test(pt, client.right, client.bottom, border);

				if (edge != HTCLIENT)
				{
					return edge;
				}
			}

			pt = logical_point(pt, self->zoom_percent);
			const RECT slider = zoom_rect(width);

			if (!self->pinned && (PtInRect(&slider, pt) || splitter_hit_test(self->splitter_rect, pt)))
			{
				return HTCLIENT;
			}

			const auto buttons = header_buttons(width, self->cycle_visible);
			const bool on_button = std::any_of(buttons.begin(), buttons.end(), [&](const RECT &button) {
				return PtInRect(&button, pt);
			});

			if (on_button)
			{
				return HTCLIENT; // buttons: always clickable, never draggable
			}

			return self->pinned ? HTTRANSPARENT : HTCAPTION;
		}
		case WM_NCLBUTTONDOWN:
			if (self && hwnd == self->window.load() && !self->pinned && (wparam == HTCAPTION || (wparam >= HTLEFT && wparam <= HTBOTTOMRIGHT)))
			{
				RECT rect{};
				POINT pointer{};

				if (GetWindowRect(hwnd, &rect) && GetCursorPos(&pointer))
				{
					self->window_drag_rect = rect;
					self->window_drag_origin = pointer;
					self->resize_edge = wparam == HTCAPTION ? HTNOWHERE : static_cast<LRESULT>(wparam);
					SetCapture(hwnd);
					self->window_dragging = GetCapture() == hwnd;

					if (const auto cursor = window_resize_cursor(self->resize_edge))
					{
						SetCursor(cursor);
					}
				}

				return 0;
			}

			break;
		case WM_RBUTTONDOWN:
		case WM_LBUTTONDOWN:
		{
			if (!self || !self->animation || self->target_capture)
			{
				return 0;
			}

			const POINT pointer{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
			const POINT pt = logical_point(pointer, self->zoom_percent);
			const bool next_target = PtInRect(&NEXT_TARGET_RECT, pt);

			if (self->cycle_visible && (next_target || PtInRect(&PREVIOUS_TARGET_RECT, pt)) && !self->window_dragging && !self->splitter_dragging && !self->zoom_dragging)
			{
				self->press_target(hwnd, {.forward = next_target, .ranked_only = message == WM_RBUTTONDOWN});
				return 0;
			}

			RECT client{};
			GetClientRect(hwnd, &client);
			const int width = logical_extent(client.right, self->zoom_percent);
			const RECT expand = expand_rect();
			const RECT deaths = deaths_rect();
			const bool on_expand = PtInRect(&expand, pt);

			if (on_expand || PtInRect(&deaths, pt))
			{
				auto &visual = *self->animation;
				const auto button = on_expand ? ControlButton::EXPAND : ControlButton::DEATHS;
				visual.press(button, animation_seconds());
				visual.expansion.step(button, message == WM_LBUTTONDOWN);
				self->render();

				return 0;
			}

			const RECT sort = sort_rect(width);
			const RECT filter = filter_rect(width);
			const bool on_sort = PtInRect(&sort, pt);

			if (on_sort || PtInRect(&filter, pt))
			{
				self->animation->press(on_sort ? ControlButton::SORT : ControlButton::FILTER, animation_seconds());
				const bool next = message == WM_LBUTTONDOWN;

				if (on_sort)
				{
					self->sort_mode = cycle_sort(self->sort_mode, next);
				} else
				{
					constexpr int count = static_cast<int>(PlayerFilter::COUNT);
					const int step = next ? 1 : count - 1;
					self->player_filter = static_cast<PlayerFilter>((static_cast<int>(self->player_filter) + step) % count);
				}

				save_list_settings(self->sort_mode, self->player_filter);
				self->render();
				return 0;
			}

			if (message == WM_RBUTTONDOWN)
			{
				return 0;
			}

			const RECT slider = zoom_rect(width);

			if (!self->pinned && hwnd == self->window.load() && splitter_hit_test(self->splitter_rect, pt))
			{
				self->splitter_grab_offset = pt.x - self->splitter_rect.right;
				SetCapture(hwnd);
				self->splitter_dragging = GetCapture() == hwnd;
				SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32644))); // IDC_SIZEWE
				return 0;
			}

			if (!self->pinned && hwnd == self->window.load() && PtInRect(&slider, pt))
			{
				if (pt.x >= slider.left + ZOOM_LABEL_W)
				{
					self->zoom_drag_track = physical_rect(zoom_track_rect(width), self->zoom_percent);
					self->pending_zoom_percent = self->zoom_percent;
					SetCapture(hwnd);
					self->zoom_dragging = GetCapture() == hwnd;
					self->update_zoom(pointer.x);
				}

				return 0;
			}

			const RECT pin = pin_rect(width);
			const RECT mode = mode_rect(width);
			const RECT close = close_rect(width);
			const RECT reset = reset_rect();
			const RECT screenshot = screenshot_rect();

			if (PtInRect(&screenshot, pt))
			{
				self->animation->press(ControlButton::SCREENSHOT, animation_seconds());
				self->render();

				if (!self->copy_screenshot())
				{
					MessageBeep(MB_ICONWARNING);
				}

				return 0;
			}

			if (PtInRect(&reset, pt))
			{
				self->animation->press(ControlButton::RESET, animation_seconds());
				self->request_reset();
				self->render();
				return 0;
			}

			if (PtInRect(&mode, pt))
			{
				self->animation->press(ControlButton::MODE, animation_seconds());
				self->toggleCaptureMode();
				self->render();
				return 0;
			}

			if (PtInRect(&pin, pt))
			{
				self->animation->press(ControlButton::PIN, animation_seconds());
				self->pinned = !self->pinned;
				save_locked(self->pinned);
				self->render();
				return 0;
			}

			if (PtInRect(&close, pt))
			{
				const double now = animation_seconds();
				self->animation->press(ControlButton::CLOSE, now);
				self->close_after = now + BUTTON_PRESS_SECONDS;
				self->render();
				return 0;
			}

			return 0;
		}
		case WM_MOUSEMOVE:
			if (self && self->window_dragging)
			{
				POINT point{};

				if (GetCursorPos(&point))
				{
					self->update_window_drag(point);
				}
			} else if (self && self->splitter_dragging)
			{
				self->update_splitter(GET_X_LPARAM(lparam));
			} else if (self && self->zoom_dragging)
			{
				self->update_zoom(GET_X_LPARAM(lparam));
			}

			return 0;
		case WM_RBUTTONUP:
		case WM_LBUTTONUP:
			if (self && self->held_target && self->held_target->ranked_only == (message == WM_RBUTTONUP))
			{
				self->release_target();
				return 0;
			}

			if (message == WM_RBUTTONUP)
			{
				break;
			}

			if (self && self->window_dragging)
			{
				POINT point{};

				if (GetCursorPos(&point))
				{
					self->update_window_drag(point);
				}

				self->finish_window_drag();
			} else if (self && self->splitter_dragging)
			{
				self->update_splitter(GET_X_LPARAM(lparam));
				self->finish_splitter_drag();
			} else if (self && self->zoom_dragging)
			{
				self->update_zoom(GET_X_LPARAM(lparam));
				self->finish_zoom_drag(true);
			}

			return 0;
		case WM_CAPTURECHANGED:
		case WM_CANCELMODE:
			if (self)
			{
				self->release_target();
				self->finish_window_drag();
				self->finish_splitter_drag();
				self->finish_zoom_drag(false);
			}

			break;
		case WM_TIMER:
			if (self)
			{
				// A non-activating window can miss button-up outside its visible area.
				if (self->held_target)
				{
					const RECT &button = self->held_target->forward ? NEXT_TARGET_RECT : PREVIOUS_TARGET_RECT;
					POINT pointer{};

					const bool located = GetCursorPos(&pointer) && ScreenToClient(self->target_capture, &pointer);

					if (GetCapture() != self->target_capture || !located || !PtInRect(&button, logical_point(pointer, self->zoom_percent)))
					{
						self->release_target();
					}
				}

				if (self->close_after > 0.0 && animation_seconds() >= self->close_after)
				{
					self->close_after = 0.0;
					PostMessageW(self->window.load(), WM_CLOSE, 0, 0);

					return 0;
				}

				self->render();
			}

			return 0;
		case WM_CLOSE:
			if (self)
			{
				self->release_target();
				self->stop_requested.store(true, std::memory_order_relaxed);
			}

			PostQuitMessage(0);
			return 0;
	}

	return DefWindowProcW(hwnd, message, wparam, lparam);
}

}
