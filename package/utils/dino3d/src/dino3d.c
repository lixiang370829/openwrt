/*
 * VALLEY DINO 3D - Stardew-Valley Style 3D Chrome Dinosaur Runner
 * Target  : ALIENTEK i.MX6ULL Mini (OpenWrt 25.12, Linux 6.12)
 * Display : 240x240 RGB565 ST7789V SPI TFT (/dev/fb0)
 * Input   : On-board KEY0 (GPIO1_IO18, active-low) via GPIO v2 cdev
 *           (safely unbinds gpio-keys while running so KEY0 will not reboot
 *            the board, and rebinds gpio-keys cleanly on exit!)
 *           Optional keyboard controls over serial/SSH:
 *             Space / w : Jump (tap = low hop, hold = high jump)
 *             s         : Fast-fall / Duck
 *             t         : Cycle Stardew time of day (Morning/Day/Sunset/Night)
 *             b         : Toggle board buzzer SFX (/sys/class/leds/alientek:beep)
 *             q / Ctrl+C: Quit cleanly and restore gpio-keys
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define WIDTH       240
#define HEIGHT      240
#define FB_SIZE     (WIDTH * HEIGHT * 2)

#define HUD_H       26
#define HORIZON_Y   96
#define VP_X        120
#define CAM_Y       1.85f
#define FOV_SCALE   135.0f
#define DINO_Z      2.22f
#define ROAD_HALF_W 1.35f
#define Z_FAR       28.0f
#define Z_NEAR      1.35f

#define KEY0_CHIP_DEFAULT "/dev/gpiochip0"
#define KEY0_OFFSET       18
#define GPIO_KEYS_DRV_DIR "/sys/bus/platform/drivers/gpio-keys"
#define BEEP_BRIGHT_PATH  "/sys/class/leds/alientek:beep/brightness"
#define HI_PATH_PERSIST   "/etc/dino3d.hi"
#define HI_PATH_FALLBACK  "/tmp/dino3d.hi"

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

static uint16_t fb_buf[WIDTH * HEIGHT];
static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* ---------------- Color Utilities (RGB888 & RGB565) ---------------- */
struct rgb {
	uint8_t r, g, b;
};

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t rgb_to565(struct rgb c)
{
	return rgb565(c.r, c.g, c.b);
}

static inline struct rgb rgb_lerp(struct rgb a, struct rgb b, float t)
{
	if (t <= 0.0f) return a;
	if (t >= 1.0f) return b;
	struct rgb out;
	out.r = (uint8_t)(a.r + (b.r - a.r) * t + 0.5f);
	out.g = (uint8_t)(a.g + (b.g - a.g) * t + 0.5f);
	out.b = (uint8_t)(a.b + (b.b - a.b) * t + 0.5f);
	return out;
}

static inline uint16_t col_blend565(uint16_t a, uint16_t b, int alpha256)
{
	if (alpha256 <= 0) return a;
	if (alpha256 >= 256) return b;
	int inv = 256 - alpha256;
	int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
	int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
	int r = (ar * inv + br * alpha256) >> 8;
	int g = (ag * inv + bg * alpha256) >> 8;
	int bl = (ab * inv + bb * alpha256) >> 8;
	return (uint16_t)((r << 11) | (g << 5) | bl);
}

static inline uint16_t col_darken(uint16_t c, int factor256)
{
	int r = (((c >> 11) & 0x1F) * factor256) >> 8;
	int g = (((c >> 5) & 0x3F) * factor256) >> 8;
	int b = ((c & 0x1F) * factor256) >> 8;
	return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Stardew Valley Wooden UI & Accent Palette */
#define COL_OUTLINE     rgb565(44, 27, 18)    /* Signature warm dark-brown ink */
#define COL_WOOD_DARK   rgb565(92, 46, 20)
#define COL_WOOD_MID    rgb565(156, 92, 42)
#define COL_WOOD_LIGHT  rgb565(204, 138, 72)
#define COL_PARCHMENT   rgb565(248, 224, 174)
#define COL_PARCH_SHAD  rgb565(230, 196, 138)
#define COL_TEXT_INK    rgb565(74, 38, 18)
#define COL_GOLD        rgb565(250, 204, 62)
#define COL_GOLD_DEEP   rgb565(206, 136, 26)
#define COL_RED_BARN    rgb565(188, 66, 54)
#define COL_RED_ROOF    rgb565(138, 44, 38)
#define COL_WINDOW_LIT  rgb565(255, 228, 118)

/* Stardew Day/Sunset/Night Palette Keyframes */
struct valley_theme {
	struct rgb sky_top;
	struct rgb sky_mid;
	struct rgb sky_hor;
	struct rgb cloud_lit;
	struct rgb cloud_shd;
	struct rgb mtn_far;
	struct rgb mtn_near;
	struct rgb grass_a;
	struct rgb grass_b;
	struct rgb path_a;
	struct rgb path_b;
	struct rgb path_edge;
	struct rgb path_rut;
	struct rgb fog;
	float ambient; /* 1.0 bright day, 0.58 night */
	float night_amt;
};

static const struct valley_theme THEMES[4] = {
	/* 0: Crisp Stardew Morning */
	{
		.sky_top   = { 92, 172, 228},
		.sky_mid   = {156, 214, 246},
		.sky_hor   = {248, 236, 196},
		.cloud_lit = {255, 250, 238},
		.cloud_shd = {206, 222, 234},
		.mtn_far   = { 98, 146, 158},
		.mtn_near  = { 88, 144,  84},
		.grass_a   = {106, 178,  72},
		.grass_b   = { 88, 156,  60},
		.path_a    = {210, 152,  92},
		.path_b    = {194, 136,  78},
		.path_edge = {146,  98,  52},
		.path_rut  = {178, 122,  68},
		.fog       = {238, 226, 186},
		.ambient   = 1.00f,
		.night_amt = 0.00f,
	},
	/* 1: Warm Golden Afternoon */
	{
		.sky_top   = { 72, 154, 222},
		.sky_mid   = {142, 206, 242},
		.sky_hor   = {252, 242, 198},
		.cloud_lit = {255, 252, 240},
		.cloud_shd = {202, 216, 228},
		.mtn_far   = { 86, 138, 146},
		.mtn_near  = { 80, 140,  72},
		.grass_a   = {114, 188,  68},
		.grass_b   = { 96, 166,  56},
		.path_a    = {218, 158,  94},
		.path_b    = {200, 140,  80},
		.path_edge = {150, 100,  50},
		.path_rut  = {184, 126,  70},
		.fog       = {244, 234, 192},
		.ambient   = 1.00f,
		.night_amt = 0.00f,
	},
	/* 2: Pelican Town Sunset */
	{
		.sky_top   = {166,  76,  86},
		.sky_mid   = {234, 134,  78},
		.sky_hor   = {254, 218, 124},
		.cloud_lit = {255, 222, 156},
		.cloud_shd = {196, 104,  92},
		.mtn_far   = {134,  84, 102},
		.mtn_near  = { 94,  96,  64},
		.grass_a   = {122, 148,  58},
		.grass_b   = {102, 126,  48},
		.path_a    = {194, 124,  72},
		.path_b    = {176, 108,  62},
		.path_edge = {124,  74,  42},
		.path_rut  = {160,  96,  54},
		.fog       = {242, 184, 114},
		.ambient   = 0.88f,
		.night_amt = 0.25f,
	},
	/* 3: Cozy Starry Valley Night */
	{
		.sky_top   = { 22,  32,  66},
		.sky_mid   = { 38,  56,  98},
		.sky_hor   = { 68,  88, 128},
		.cloud_lit = { 96, 114, 152},
		.cloud_shd = { 54,  68, 102},
		.mtn_far   = { 42,  58,  86},
		.mtn_near  = { 36,  68,  66},
		.grass_a   = { 46,  94,  68},
		.grass_b   = { 36,  78,  56},
		.path_a    = {112,  84,  66},
		.path_b    = { 98,  72,  56},
		.path_edge = { 66,  48,  38},
		.path_rut  = { 86,  62,  48},
		.fog       = { 64,  84, 118},
		.ambient   = 0.64f,
		.night_amt = 1.00f,
	},
};

static struct valley_theme g_theme;

static void eval_theme(float phase, struct valley_theme *out)
{
	while (phase < 0.0f) phase += 4.0f;
	while (phase >= 4.0f) phase -= 4.0f;
	int i0 = (int)phase;
	int i1 = (i0 + 1) & 3;
	float t = phase - (float)i0;
	/* Smoothstep for gentle Stardew time transitions */
	t = t * t * (3.0f - 2.0f * t);

	const struct valley_theme *a = &THEMES[i0];
	const struct valley_theme *b = &THEMES[i1];
	out->sky_top   = rgb_lerp(a->sky_top,   b->sky_top,   t);
	out->sky_mid   = rgb_lerp(a->sky_mid,   b->sky_mid,   t);
	out->sky_hor   = rgb_lerp(a->sky_hor,   b->sky_hor,   t);
	out->cloud_lit = rgb_lerp(a->cloud_lit, b->cloud_lit, t);
	out->cloud_shd = rgb_lerp(a->cloud_shd, b->cloud_shd, t);
	out->mtn_far   = rgb_lerp(a->mtn_far,   b->mtn_far,   t);
	out->mtn_near  = rgb_lerp(a->mtn_near,  b->mtn_near,  t);
	out->grass_a   = rgb_lerp(a->grass_a,   b->grass_a,   t);
	out->grass_b   = rgb_lerp(a->grass_b,   b->grass_b,   t);
	out->path_a    = rgb_lerp(a->path_a,    b->path_a,    t);
	out->path_b    = rgb_lerp(a->path_b,    b->path_b,    t);
	out->path_edge = rgb_lerp(a->path_edge, b->path_edge, t);
	out->path_rut  = rgb_lerp(a->path_rut,  b->path_rut,  t);
	out->fog       = rgb_lerp(a->fog,       b->fog,       t);
	out->ambient   = a->ambient   + (b->ambient   - a->ambient)   * t;
	out->night_amt = a->night_amt + (b->night_amt - a->night_amt) * t;
}

static inline uint16_t lit_col(uint8_t r, uint8_t g, uint8_t b, float z)
{
	int amb = (int)(g_theme.ambient * 256.0f);
	uint16_t c = col_darken(rgb565(r, g, b), amb);
	if (z > 12.0f) {
		int fog_a = (int)((z - 12.0f) * (150.0f / (Z_FAR - 12.0f)));
		if (fog_a > 155) fog_a = 155;
		c = col_blend565(c, rgb_to565(g_theme.fog), fog_a);
	}
	return c;
}

/* ---------------- Compact 5x7 Pixel Font ---------------- */
struct glyph5x7 {
	char ch;
	uint8_t cols[5];
};

static const struct glyph5x7 FONT5X7[] = {
	{' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
	{'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}},
	{'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
	{'2', {0x42, 0x61, 0x51, 0x49, 0x46}},
	{'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
	{'4', {0x18, 0x14, 0x12, 0x7F, 0x10}},
	{'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
	{'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
	{'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
	{'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
	{'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
	{'+', {0x08, 0x08, 0x3E, 0x08, 0x08}},
	{'-', {0x08, 0x08, 0x08, 0x08, 0x08}},
	{'!', {0x00, 0x00, 0x5F, 0x00, 0x00}},
	{':', {0x00, 0x36, 0x36, 0x00, 0x00}},
	{'=', {0x14, 0x14, 0x14, 0x14, 0x14}},
	{'/', {0x20, 0x10, 0x08, 0x04, 0x02}},
	{'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}},
	{'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
	{'C', {0x3E, 0x41, 0x41, 0x41, 0x22}},
	{'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
	{'E', {0x7F, 0x49, 0x49, 0x49, 0x41}},
	{'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
	{'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}},
	{'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
	{'I', {0x00, 0x41, 0x7F, 0x41, 0x00}},
	{'J', {0x20, 0x40, 0x41, 0x3F, 0x01}},
	{'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
	{'L', {0x7F, 0x40, 0x40, 0x40, 0x40}},
	{'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F}},
	{'N', {0x7F, 0x04, 0x08, 0x10, 0x7F}},
	{'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
	{'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
	{'Q', {0x3E, 0x41, 0x51, 0x21, 0x5E}},
	{'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
	{'S', {0x46, 0x49, 0x49, 0x49, 0x31}},
	{'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
	{'U', {0x3F, 0x40, 0x40, 0x40, 0x3F}},
	{'V', {0x1F, 0x20, 0x40, 0x20, 0x1F}},
	{'W', {0x3F, 0x40, 0x38, 0x40, 0x3F}},
	{'X', {0x63, 0x14, 0x08, 0x14, 0x63}},
	{'Y', {0x07, 0x08, 0x70, 0x08, 0x07}},
	{'Z', {0x61, 0x51, 0x49, 0x45, 0x43}},
};

/* ---------------- Fast 2D / 3D Raster Primitives ---------------- */
static inline void put_px(int x, int y, uint16_t col)
{
	if ((unsigned)x < WIDTH && (unsigned)y < HEIGHT)
		fb_buf[y * WIDTH + x] = col;
}

static inline void put_px_blend(int x, int y, uint16_t col, int alpha256)
{
	if ((unsigned)x < WIDTH && (unsigned)y < HEIGHT)
		fb_buf[y * WIDTH + x] = col_blend565(fb_buf[y * WIDTH + x], col, alpha256);
}

static void fill_rect(int x, int y, int w, int h, uint16_t col)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > WIDTH) w = WIDTH - x;
	if (y + h > HEIGHT) h = HEIGHT - y;
	if (w <= 0 || h <= 0) return;

	for (int j = y; j < y + h; j++) {
		uint16_t *row = &fb_buf[j * WIDTH + x];
		for (int i = 0; i < w; i++)
			row[i] = col;
	}
}

static void draw_rect_outline(int x, int y, int w, int h, uint16_t col)
{
	if (w <= 0 || h <= 0) return;
	fill_rect(x, y, w, 1, col);
	fill_rect(x, y + h - 1, w, 1, col);
	fill_rect(x, y, 1, h, col);
	fill_rect(x + w - 1, y, 1, h, col);
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
	if (r <= 0) { put_px(cx, cy, col); return; }
	int r2 = r * r;
	for (int dy = -r; dy <= r; dy++) {
		int y = cy + dy;
		if ((unsigned)y >= HEIGHT) continue;
		int dx = (int)sqrtf((float)(r2 - dy * dy) + 0.25f);
		int x0 = cx - dx, x1 = cx + dx;
		if (x0 < 0) x0 = 0;
		if (x1 >= WIDTH) x1 = WIDTH - 1;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = x0; x <= x1; x++)
			row[x] = col;
	}
}

static void fill_ellipse_alpha(int cx, int cy, int rx, int ry, uint16_t col, int alpha256)
{
	if (rx <= 0 || ry <= 0) return;
	float inv_ry2 = 1.0f / (float)(ry * ry);
	for (int dy = -ry; dy <= ry; dy++) {
		int y = cy + dy;
		if (y < HORIZON_Y || y >= HEIGHT) continue;
		float fy = (float)(dy * dy) * inv_ry2;
		if (fy > 1.0f) continue;
		int max_dx = (int)(rx * sqrtf(1.0f - fy));
		int x0 = cx - max_dx, x1 = cx + max_dx;
		if (x0 < 0) x0 = 0;
		if (x1 >= WIDTH) x1 = WIDTH - 1;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = x0; x <= x1; x++)
			row[x] = col_blend565(row[x], col, alpha256);
	}
}

static void draw_line(int x0, int y0, int x1, int y1, uint16_t col)
{
	int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
	int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
	int err = dx + dy;
	while (1) {
		put_px(x0, y0, col);
		if (x0 == x1 && y0 == y1) break;
		int e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

/* Fill a convex trapezoid between y0..y1 with left/right edge interpolation */
static void fill_trapezoid(int y0, int x0l, int x0r, int y1, int x1l, int x1r, uint16_t col)
{
	if (y0 > y1) {
		int t;
		t = y0; y0 = y1; y1 = t;
		t = x0l; x0l = x1l; x1l = t;
		t = x0r; x0r = x1r; x1r = t;
	}
	int dy = y1 - y0;
	if (dy == 0) {
		if (x0l > x0r) { int t = x0l; x0l = x0r; x0r = t; }
		fill_rect(x0l, y0, x0r - x0l + 1, 1, col);
		return;
	}
	int ys = y0 < HUD_H ? HUD_H : y0;
	int ye = y1 >= HEIGHT ? HEIGHT - 1 : y1;
	for (int y = ys; y <= ye; y++) {
		float f = (float)(y - y0) / (float)dy;
		int xl = (int)(x0l + (x1l - x0l) * f + 0.5f);
		int xr = (int)(x0r + (x1r - x0r) * f + 0.5f);
		if (xl > xr) { int t = xl; xl = xr; xr = t; }
		if (xl < 0) xl = 0;
		if (xr >= WIDTH) xr = WIDTH - 1;
		if (xl > xr) continue;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = xl; x <= xr; x++)
			row[x] = col;
	}
}

static void draw_char(int x, int y, char c, int scale, uint16_t col)
{
	if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
	const uint8_t *cols = FONT5X7[0].cols;
	for (size_t i = 0; i < sizeof(FONT5X7) / sizeof(FONT5X7[0]); i++) {
		if (FONT5X7[i].ch == c) {
			cols = FONT5X7[i].cols;
			break;
		}
	}
	for (int cx = 0; cx < 5; cx++) {
		uint8_t bits = cols[cx];
		for (int cy = 0; cy < 7; cy++) {
			if (bits & (1 << cy)) {
				if (scale == 1)
					put_px(x + cx, y + cy, col);
				else
					fill_rect(x + cx * scale, y + cy * scale, scale, scale, col);
			}
		}
	}
}

static void draw_text(int x, int y, const char *s, int scale, uint16_t col)
{
	while (*s) {
		draw_char(x, y, *s++, scale, col);
		x += 6 * scale;
	}
}

static void draw_text_shadow(int x, int y, const char *s, int scale, uint16_t col, uint16_t shd)
{
	draw_text(x + 1, y + 1, s, scale, shd);
	draw_text(x, y, s, scale, col);
}

static void draw_text_centered(int y, const char *s, int scale, uint16_t col, uint16_t shd)
{
	int len = (int)strlen(s);
	int w = len * 6 * scale - scale;
	int x = (WIDTH - w) / 2;
	draw_text_shadow(x, y, s, scale, col, shd);
}

/* Stardew Valley Wooden Parchment Panel */
static void draw_stardew_panel(int x, int y, int w, int h)
{
	fill_rect(x + 2, y + 2, w - 4, h - 4, COL_PARCHMENT);
	fill_rect(x + 3, y + h - 5, w - 6, 2, COL_PARCH_SHAD);
	/* Outer dark outline */
	draw_rect_outline(x, y, w, h, COL_OUTLINE);
	/* Warm carved wood inner frame */
	draw_rect_outline(x + 1, y + 1, w - 2, h - 2, COL_WOOD_MID);
	draw_rect_outline(x + 2, y + 2, w - 4, h - 4, COL_WOOD_LIGHT);
	/* Bottom-right dark bevel */
	fill_rect(x + 2, y + h - 3, w - 4, 1, COL_WOOD_DARK);
	fill_rect(x + w - 3, y + 2, 1, h - 4, COL_WOOD_DARK);
	/* Golden corner rivets */
	put_px(x + 3, y + 3, COL_GOLD_DEEP);
	put_px(x + w - 4, y + 3, COL_GOLD_DEEP);
	put_px(x + 3, y + h - 4, COL_GOLD_DEEP);
	put_px(x + w - 4, y + h - 4, COL_GOLD_DEEP);
}

/* ---------------- 3D Projection Helpers ---------------- */
static int g_shake_x = 0;
static int g_shake_y = 0;

static inline void proj3d(float wx, float wy, float wz, int *sx, int *sy)
{
	if (wz < 0.25f) wz = 0.25f;
	float inv = FOV_SCALE / wz;
	*sx = VP_X + g_shake_x + (int)(wx * inv + (wx >= 0.0f ? 0.5f : -0.5f));
	*sy = HORIZON_Y + g_shake_y + (int)((CAM_Y - wy) * inv + 0.5f);
}

/*
 * Draw an axis-aligned 3D voxel box centered horizontally at wx, standing from
 * wy..(wy+h), spanning depth wz..(wz+d) (wz = front face closest to camera).
 */
static void draw_box3d(float wx, float wy, float wz, float w, float h, float d,
                       uint16_t col_front, uint16_t col_top, uint16_t col_side,
                       bool outline)
{
	if (wz <= 0.35f) return;
	float x0 = wx - w * 0.5f;
	float x1 = wx + w * 0.5f;
	float y0 = wy;
	float y1 = wy + h;
	float z0 = wz;
	float z1 = wz + d;

	int f_xl, f_xr, f_yt, f_yb;
	int b_xl, b_xr, b_yt, b_yb;
	proj3d(x0, y1, z0, &f_xl, &f_yt);
	proj3d(x1, y0, z0, &f_xr, &f_yb);
	proj3d(x0, y1, z1, &b_xl, &b_yt);
	proj3d(x1, y0, z1, &b_xr, &b_yb);

	/* Visible side face (left side if box is to the right of camera, or vice versa) */
	if (wx > w * 0.55f) {
		/* Left face visible */
		int dy = f_yb - f_yt;
		if (dy > 0) {
			/* Quad: (b_xl,b_yt)-(f_xl,f_yt)-(f_xl,f_yb)-(b_xl,b_yb) */
			int x_min = b_xl < f_xl ? b_xl : f_xl;
			int x_max = b_xl > f_xl ? b_xl : f_xl;
			if (x_max > x_min) {
				for (int x = x_min; x <= x_max; x++) {
					if ((unsigned)x >= WIDTH) continue;
					float t = (float)(x - b_xl) / (float)(f_xl - b_xl);
					int yt = (int)(b_yt + (f_yt - b_yt) * t);
					int yb = (int)(b_yb + (f_yb - b_yb) * t);
					if (yt < HUD_H) yt = HUD_H;
					if (yb >= HEIGHT) yb = HEIGHT - 1;
					for (int y = yt; y <= yb; y++)
						fb_buf[y * WIDTH + x] = col_side;
				}
			}
		}
	} else if (wx < -w * 0.55f) {
		/* Right face visible */
		int x_min = f_xr < b_xr ? f_xr : b_xr;
		int x_max = f_xr > b_xr ? f_xr : b_xr;
		if (x_max > x_min) {
			for (int x = x_min; x <= x_max; x++) {
				if ((unsigned)x >= WIDTH) continue;
				float t = (float)(x - f_xr) / (float)(b_xr - f_xr);
				int yt = (int)(f_yt + (b_yt - f_yt) * t);
				int yb = (int)(f_yb + (b_yb - f_yb) * t);
				if (yt < HUD_H) yt = HUD_H;
				if (yb >= HEIGHT) yb = HEIGHT - 1;
				for (int y = yt; y <= yb; y++)
					fb_buf[y * WIDTH + x] = col_side;
			}
		}
	}

	/* Top face visible whenever top is below camera height */
	if (y1 < CAM_Y && b_yt <= f_yt) {
		fill_trapezoid(b_yt, b_xl, b_xr, f_yt, f_xl, f_xr, col_top);
	}

	/* Front face */
	int fw = f_xr - f_xl + 1;
	int fh = f_yb - f_yt + 1;
	if (fw > 0 && fh > 0) {
		int y_start = f_yt < HUD_H ? HUD_H : f_yt;
		int h_clip = f_yb - y_start + 1;
		if (h_clip > 0)
			fill_rect(f_xl, y_start, fw, h_clip, col_front);
		if (outline && fw >= 4 && fh >= 4) {
			draw_rect_outline(f_xl, f_yt, fw, fh, COL_OUTLINE);
			if (y1 < CAM_Y && b_yt < f_yt) {
				draw_line(b_xl, b_yt, b_xr, b_yt, COL_OUTLINE);
				draw_line(b_xl, b_yt, f_xl, f_yt, COL_OUTLINE);
				draw_line(b_xr, b_yt, f_xr, f_yt, COL_OUTLINE);
			}
		}
	}
}

/* ---------------- Hardware KEY0 (GPIO1_IO18) Safe Manager ---------------- */
struct key0_ctx {
	int chip_fd;
	int line_fd;
	int sysfs_fd;
	bool used_sysfs;
	bool unbound_gpio_keys;
	char bound_dev_name[256];
	/* Debounce & edge state */
	bool raw_pressed;
	bool pressed;
	bool prev_pressed;
	double last_change_t;
};

static struct key0_ctx g_key0 = {
	.chip_fd = -1,
	.line_fd = -1,
	.sysfs_fd = -1,
};

static bool write_str_file(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0) return false;
	ssize_t n = write(fd, s, strlen(s));
	close(fd);
	return n == (ssize_t)strlen(s);
}

static void key0_unbind_gpio_keys(void)
{
	DIR *d = opendir(GPIO_KEYS_DRV_DIR);
	if (!d) return;

	struct dirent *ent;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] == '.') continue;
		if (!strcmp(ent->d_name, "bind") ||
		    !strcmp(ent->d_name, "unbind") ||
		    !strcmp(ent->d_name, "uevent") ||
		    !strcmp(ent->d_name, "module"))
			continue;

		char unbind_path[128];
		snprintf(unbind_path, sizeof(unbind_path), "%s/unbind", GPIO_KEYS_DRV_DIR);
		if (write_str_file(unbind_path, ent->d_name)) {
			snprintf(g_key0.bound_dev_name, sizeof(g_key0.bound_dev_name),
			         "%s", ent->d_name);
			g_key0.unbound_gpio_keys = true;
			printf("KEY0: safely unbound '%s' from gpio-keys (reset disabled during game)\n",
			       g_key0.bound_dev_name);
			break;
		}
	}
	closedir(d);
}

static bool key0_init(void)
{
	key0_unbind_gpio_keys();

	/* Primary: Linux GPIO v2 character device (/dev/gpiochip0, line 18) */
	g_key0.chip_fd = open(KEY0_CHIP_DEFAULT, O_RDONLY | O_CLOEXEC);
	if (g_key0.chip_fd >= 0) {
		struct gpio_v2_line_request req;
		memset(&req, 0, sizeof(req));
		req.offsets[0] = KEY0_OFFSET;
		req.num_lines = 1;
		req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW;
		snprintf(req.consumer, sizeof(req.consumer), "dino3d-key0");

		if (ioctl(g_key0.chip_fd, GPIO_V2_GET_LINE_IOCTL, &req) == 0) {
			g_key0.line_fd = req.fd;
			printf("KEY0: GPIO v2 ready (%s line %d, active-low)\n",
			       KEY0_CHIP_DEFAULT, KEY0_OFFSET);
			return true;
		}
		fprintf(stderr, "KEY0: GPIO_V2_GET_LINE_IOCTL failed (%s), trying sysfs...\n",
		        strerror(errno));
		close(g_key0.chip_fd);
		g_key0.chip_fd = -1;
	}

	/* Fallback: legacy sysfs GPIO (GPIO1_IO18 -> gpio18) */
	write_str_file("/sys/class/gpio/export", "18");
	write_str_file("/sys/class/gpio/gpio18/direction", "in");
	g_key0.sysfs_fd = open("/sys/class/gpio/gpio18/value", O_RDONLY | O_CLOEXEC);
	if (g_key0.sysfs_fd >= 0) {
		g_key0.used_sysfs = true;
		printf("KEY0: sysfs GPIO ready (/sys/class/gpio/gpio18)\n");
		return true;
	}

	fprintf(stderr, "KEY0: unavailable (%s) — keyboard Space/w still works!\n",
	        strerror(errno));
	return false;
}

static void key0_cleanup(void)
{
	if (g_key0.line_fd >= 0) {
		close(g_key0.line_fd);
		g_key0.line_fd = -1;
	}
	if (g_key0.chip_fd >= 0) {
		close(g_key0.chip_fd);
		g_key0.chip_fd = -1;
	}
	if (g_key0.sysfs_fd >= 0) {
		close(g_key0.sysfs_fd);
		g_key0.sysfs_fd = -1;
		if (g_key0.used_sysfs)
			write_str_file("/sys/class/gpio/unexport", "18");
	}
	if (g_key0.unbound_gpio_keys && g_key0.bound_dev_name[0]) {
		char bind_path[128];
		snprintf(bind_path, sizeof(bind_path), "%s/bind", GPIO_KEYS_DRV_DIR);
		if (write_str_file(bind_path, g_key0.bound_dev_name)) {
			printf("KEY0: restored '%s' to gpio-keys\n", g_key0.bound_dev_name);
		}
		g_key0.unbound_gpio_keys = false;
	}
}

static bool key0_read_raw(void)
{
	if (g_key0.line_fd >= 0) {
		struct gpio_v2_line_values vals;
		memset(&vals, 0, sizeof(vals));
		vals.mask = 1ULL;
		if (ioctl(g_key0.line_fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &vals) == 0)
			return (vals.bits & 1ULL) != 0;
	} else if (g_key0.sysfs_fd >= 0) {
		char c = '1';
		if (pread(g_key0.sysfs_fd, &c, 1, 0) == 1)
			return c == '0'; /* active-low */
	}
	return false;
}

static void key0_poll(double now)
{
	g_key0.prev_pressed = g_key0.pressed;
	bool raw = key0_read_raw();
	if (raw != g_key0.raw_pressed) {
		g_key0.raw_pressed = raw;
		g_key0.last_change_t = now;
	}
	if (now - g_key0.last_change_t >= 0.015) {
		g_key0.pressed = g_key0.raw_pressed;
	}
}

/* ---------------- Optional Board Buzzer SFX ---------------- */
static bool g_sfx_enabled = false;
static double g_beep_off_t = 0.0;
static bool g_beep_on = false;

static void beep_set(bool on)
{
	if (on == g_beep_on) return;
	g_beep_on = on;
	write_str_file(BEEP_BRIGHT_PATH, on ? "1" : "0");
}

static void beep_trigger(double now, double dur_sec)
{
	if (!g_sfx_enabled) return;
	beep_set(true);
	g_beep_off_t = now + dur_sec;
}

static void beep_update(double now)
{
	if (g_beep_on && now >= g_beep_off_t)
		beep_set(false);
}

/* ---------------- Non-blocking Terminal Input ---------------- */
static struct termios g_orig_termios;
static bool g_termios_saved = false;

static void term_setup(void)
{
	if (!isatty(STDIN_FILENO)) return;
	if (tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
		g_termios_saved = true;
		struct termios raw = g_orig_termios;
		raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
		raw.c_cc[VMIN] = 0;
		raw.c_cc[VTIME] = 0;
		tcsetattr(STDIN_FILENO, TCSANOW, &raw);
	}
}

static void term_restore(void)
{
	if (g_termios_saved) {
		tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
		g_termios_saved = false;
	}
}

static int term_read_key(void)
{
	if (!isatty(STDIN_FILENO)) return -1;
	fd_set rfds;
	struct timeval tv = {0, 0};
	FD_ZERO(&rfds);
	FD_SET(STDIN_FILENO, &rfds);
	if (select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv) > 0) {
		unsigned char ch = 0;
		if (read(STDIN_FILENO, &ch, 1) == 1)
			return ch;
	}
	return -1;
}

/* ---------------- Persistent High Score ---------------- */
static int load_highscore(void)
{
	FILE *f = fopen(HI_PATH_PERSIST, "r");
	if (!f) f = fopen(HI_PATH_FALLBACK, "r");
	if (!f) return 0;
	int hi = 0;
	if (fscanf(f, "%d", &hi) != 1 || hi < 0 || hi > 999999)
		hi = 0;
	fclose(f);
	return hi;
}

static void save_highscore(int hi)
{
	FILE *f = fopen(HI_PATH_PERSIST, "w");
	if (!f) f = fopen(HI_PATH_FALLBACK, "w");
	if (!f) return;
	fprintf(f, "%d\n", hi);
	fclose(f);
}

/* ---------------- Deterministic Fast PRNG ---------------- */
static uint32_t g_rng = 0x57A8DE11u;

static inline uint32_t xorshift32(void)
{
	uint32_t x = g_rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_rng = x;
	return x;
}

static inline float randf01(void)
{
	return (float)(xorshift32() & 0xFFFFu) / 65535.0f;
}

/* ---------------- Game Entities & State ---------------- */
enum game_state {
	STATE_TITLE = 0,
	STATE_PLAYING,
	STATE_GAMEOVER,
};

enum obs_kind {
	OBS_HAY = 0,
	OBS_STUMP,
	OBS_CACTUS,
	OBS_PUMPKIN,
	OBS_CROW_LOW,
	OBS_CROW_HIGH,
};

struct obstacle {
	bool active;
	enum obs_kind kind;
	float z;
	float y;       /* base altitude */
	float half_w;
	float height;
	float depth;
	float anim;
};

enum prop_kind {
	PROP_PINE = 0,
	PROP_OAK,
	PROP_CABIN,
	PROP_BUSH,
};

struct scenery_prop {
	enum prop_kind kind;
	float wx;
	float z;
	float scale;
	uint8_t variant;
};

struct particle {
	bool active;
	float wx, wy, wz;
	float vx, vy, vz;
	float life, max_life;
	uint16_t col;
	int size;
};

#define MAX_OBS       8
#define MAX_PROPS     24
#define MAX_PARTICLES 32
#define FENCE_COUNT   16
#define FENCE_STEP    1.75f

struct game_ctx {
	enum game_state state;
	float dino_y;
	float dino_vy;
	bool on_ground;
	bool ducking;
	float run_phase;
	float squash;        /* >0 squash on land, <0 stretch on launch */
	float jump_hold_t;
	bool jump_holding;
	float jump_buf_t;
	float coyote_t;
	float blink_t;

	float world_dist;
	float speed;
	float score_f;
	int score;
	int best_score;
	bool new_best;
	int last_milestone;
	float milestone_flash_t;

	float time_phase;    /* 0..4 Stardew day cycle */
	float manual_phase_offset;
	float gameover_t;
	float shake_t;
	float spawn_timer;
	float elapsed;

	struct obstacle obs[MAX_OBS];
	struct scenery_prop props[MAX_PROPS];
	struct particle parts[MAX_PARTICLES];
};

static struct game_ctx g_game;

/* Precomputed perspective ground scanlines for fast rendering */
static float g_row_z[HEIGHT];
static int   g_row_road_hw[HEIGHT];

static void init_ground_lut(void)
{
	for (int y = HORIZON_Y; y < HEIGHT; y++) {
		int dy = y - HORIZON_Y;
		if (dy < 1) dy = 1;
		float z = (CAM_Y * FOV_SCALE) / (float)dy;
		g_row_z[y] = z;
		g_row_road_hw[y] = (int)(ROAD_HALF_W * FOV_SCALE / z + 0.5f);
	}
}

static void spawn_particle(float wx, float wy, float wz,
                           float vx, float vy, float vz,
                           float life, uint16_t col, int size)
{
	for (int i = 0; i < MAX_PARTICLES; i++) {
		if (!g_game.parts[i].active) {
			struct particle *p = &g_game.parts[i];
			p->active = true;
			p->wx = wx; p->wy = wy; p->wz = wz;
			p->vx = vx; p->vy = vy; p->vz = vz;
			p->life = life; p->max_life = life;
			p->col = col; p->size = size;
			return;
		}
	}
}

static void spawn_dust_burst(float wy, int count)
{
	for (int i = 0; i < count; i++) {
		float vx = (randf01() - 0.5f) * 1.4f;
		float vy = 0.5f + randf01() * 1.1f;
		float vz = -0.3f - randf01() * 0.6f;
		uint16_t col = (i & 1) ? rgb565(232, 198, 140) : rgb565(204, 158, 102);
		spawn_particle((randf01() - 0.5f) * 0.45f, wy + 0.05f, DINO_Z - 0.08f,
		               vx, vy, vz, 0.32f + randf01() * 0.2f, col, 2);
	}
}

static void spawn_gold_sparkles(int count)
{
	for (int i = 0; i < count; i++) {
		float a = (float)i * (2.0f * M_PI / (float)count);
		spawn_particle(cosf(a) * 0.35f, g_game.dino_y + 0.65f, DINO_Z - 0.05f,
		               cosf(a) * 1.8f, 1.2f + sinf(a) * 1.2f, 0.0f,
		               0.55f, (i & 1) ? COL_GOLD : rgb565(255, 250, 210), 2);
	}
}

static void init_scenery_props(void)
{
	for (int i = 0; i < MAX_PROPS; i++) {
		struct scenery_prop *p = &g_game.props[i];
		float side = (i & 1) ? 1.0f : -1.0f;
		p->z = 2.0f + ((float)i / (float)MAX_PROPS) * (Z_FAR - 2.0f);
		uint32_t r = xorshift32() % 100;
		if (r < 42) {
			p->kind = PROP_PINE;
			p->wx = side * (ROAD_HALF_W + 0.95f + randf01() * 2.2f);
			p->scale = 0.85f + randf01() * 0.45f;
		} else if (r < 76) {
			p->kind = PROP_OAK;
			p->wx = side * (ROAD_HALF_W + 1.05f + randf01() * 2.3f);
			p->scale = 0.85f + randf01() * 0.40f;
		} else if (r < 86) {
			p->kind = PROP_CABIN;
			p->wx = side * (ROAD_HALF_W + 2.35f + randf01() * 1.4f);
			p->scale = 0.95f + randf01() * 0.20f;
		} else {
			p->kind = PROP_BUSH;
			p->wx = side * (ROAD_HALF_W + 0.55f + randf01() * 0.8f);
			p->scale = 0.8f + randf01() * 0.4f;
		}
		p->variant = (uint8_t)(xorshift32() & 3u);
	}
}

static void game_reset_run(bool start_playing)
{
	g_game.state = start_playing ? STATE_PLAYING : STATE_TITLE;
	g_game.dino_y = 0.0f;
	g_game.dino_vy = 0.0f;
	g_game.on_ground = true;
	g_game.ducking = false;
	g_game.squash = 0.0f;
	g_game.jump_hold_t = 0.0f;
	g_game.jump_holding = false;
	g_game.jump_buf_t = 0.0f;
	g_game.coyote_t = 0.0f;
	g_game.speed = 11.5f;
	g_game.score_f = 0.0f;
	g_game.score = 0;
	g_game.new_best = false;
	g_game.last_milestone = 0;
	g_game.milestone_flash_t = 0.0f;
	g_game.gameover_t = 0.0f;
	g_game.shake_t = 0.0f;
	g_game.spawn_timer = 1.15f;

	for (int i = 0; i < MAX_OBS; i++)
		g_game.obs[i].active = false;
	for (int i = 0; i < MAX_PARTICLES; i++)
		g_game.parts[i].active = false;
}

static void spawn_obstacle(void)
{
	int slot = -1;
	for (int i = 0; i < MAX_OBS; i++) {
		if (!g_game.obs[i].active) { slot = i; break; }
	}
	if (slot < 0) return;

	struct obstacle *o = &g_game.obs[slot];
	o->active = true;
	o->z = Z_FAR;
	o->anim = randf01() * 6.28f;

	/* Progressive variety as score climbs */
	int r = (int)(xorshift32() % 100);
	if (g_game.score < 45) {
		o->kind = (r < 55) ? OBS_HAY : OBS_STUMP;
	} else if (g_game.score < 120) {
		if (r < 28)      o->kind = OBS_HAY;
		else if (r < 54) o->kind = OBS_STUMP;
		else if (r < 80) o->kind = OBS_CACTUS;
		else             o->kind = OBS_PUMPKIN;
	} else {
		if (r < 20)      o->kind = OBS_HAY;
		else if (r < 38) o->kind = OBS_STUMP;
		else if (r < 60) o->kind = OBS_CACTUS;
		else if (r < 76) o->kind = OBS_PUMPKIN;
		else if (r < 88) o->kind = OBS_CROW_LOW;
		else             o->kind = OBS_CROW_HIGH;
	}

	switch (o->kind) {
	case OBS_HAY:
		o->y = 0.0f; o->half_w = 0.62f; o->height = 0.56f; o->depth = 0.65f;
		break;
	case OBS_STUMP:
		o->y = 0.0f; o->half_w = 0.68f; o->height = 0.48f; o->depth = 0.52f;
		break;
	case OBS_CACTUS:
		o->y = 0.0f; o->half_w = 0.48f; o->height = 0.88f; o->depth = 0.45f;
		break;
	case OBS_PUMPKIN:
		o->y = 0.0f; o->half_w = 0.52f; o->height = 0.78f; o->depth = 0.56f;
		break;
	case OBS_CROW_LOW:
		o->y = 0.24f; o->half_w = 0.55f; o->height = 0.36f; o->depth = 0.55f;
		break;
	case OBS_CROW_HIGH:
		o->y = 1.15f; o->half_w = 0.58f; o->height = 0.36f; o->depth = 0.55f;
		break;
	}
}

/* ---------------- Stardew Scene Rendering ---------------- */
static void render_sky_and_mountains(void)
{
	/* 1. Smooth two-stop sky gradient */
	for (int y = HUD_H; y < HORIZON_Y; y++) {
		float t = (float)(y - HUD_H) / (float)(HORIZON_Y - HUD_H);
		struct rgb c;
		if (t < 0.55f)
			c = rgb_lerp(g_theme.sky_top, g_theme.sky_mid, t / 0.55f);
		else
			c = rgb_lerp(g_theme.sky_mid, g_theme.sky_hor, (t - 0.55f) / 0.45f);
		uint16_t c565 = rgb_to565(c);
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = 0; x < WIDTH; x++)
			row[x] = c565;
	}

	/* 2. Twinkling pixel stars during dusk & night */
	if (g_theme.night_amt > 0.15f) {
		static const uint8_t STAR_XY[][2] = {
			{18,34},{46,42},{78,31},{112,38},{152,33},{194,40},{222,32},
			{30,54},{66,58},{102,49},{138,56},{178,51},{210,58},{14,66},
			{88,63},{164,65},{228,48}
		};
		int star_a = (int)(g_theme.night_amt * 255.0f);
		for (size_t i = 0; i < sizeof(STAR_XY) / sizeof(STAR_XY[0]); i++) {
			float tw = 0.65f + 0.35f * sinf(g_game.elapsed * 3.2f + (float)i * 1.7f);
			int a = (int)(star_a * tw);
			uint16_t scol = (i % 3 == 0) ? rgb565(255, 240, 178) : rgb565(242, 248, 255);
			put_px_blend(STAR_XY[i][0], STAR_XY[i][1], scol, a);
			if (i % 4 == 0 && tw > 0.85f) {
				put_px_blend(STAR_XY[i][0] - 1, STAR_XY[i][1], scol, a / 2);
				put_px_blend(STAR_XY[i][0] + 1, STAR_XY[i][1], scol, a / 2);
				put_px_blend(STAR_XY[i][0], STAR_XY[i][1] - 1, scol, a / 2);
				put_px_blend(STAR_XY[i][0], STAR_XY[i][1] + 1, scol, a / 2);
			}
		}
	}

	/* 3. Sun or Crescent Moon */
	float p = g_game.time_phase;
	while (p < 0.0f) p += 4.0f;
	while (p >= 4.0f) p -= 4.0f;
	if (p < 2.85f) {
		/* Sun arcing across the valley sky and sinking at sunset */
		float sun_t = p / 2.85f;
		int sx = 34 + (int)(sun_t * 172.0f);
		int sy = 50 - (int)(sinf(sun_t * M_PI) * 14.0f) + (p > 1.8f ? (int)((p - 1.8f) * 28.0f) : 0);
		if (sy < HORIZON_Y + 6) {
			uint16_t halo = rgb_to565(rgb_lerp((struct rgb){255, 244, 178}, (struct rgb){255, 168, 86},
			                                   p > 1.5f ? (p - 1.5f) / 1.3f : 0.0f));
			uint16_t core = rgb_to565(rgb_lerp((struct rgb){255, 252, 214}, (struct rgb){255, 224, 128},
			                                   p > 1.5f ? (p - 1.5f) / 1.3f : 0.0f));
			fill_circle(sx, sy, 12, col_blend565(rgb_to565(g_theme.sky_hor), halo, 110));
			fill_circle(sx, sy, 8, core);
		}
	} else {
		/* Cozy golden crescent moon */
		int mx = 188, my = 46;
		fill_circle(mx, my, 8, rgb565(254, 242, 184));
		fill_circle(mx + 3, my - 2, 7, rgb_to565(g_theme.sky_top));
	}

	/* 4. Fluffy Stardew Pixel Clouds (slow parallax drift) */
	uint16_t cl_lit = rgb_to565(g_theme.cloud_lit);
	uint16_t cl_shd = rgb_to565(g_theme.cloud_shd);
	static const int CL_BASE[4][3] = {
		{ 25, 42, 26 },
		{ 98, 36, 32 },
		{172, 46, 24 },
		{232, 38, 28 },
	};
	for (int i = 0; i < 4; i++) {
		int cx = (CL_BASE[i][0] - (int)(g_game.elapsed * (3.0f + i * 0.7f))) % (WIDTH + 60);
		if (cx < -40) cx += WIDTH + 60;
		int cy = CL_BASE[i][1];
		int cw = CL_BASE[i][2];
		fill_rect(cx, cy + 5, cw, 4, cl_shd);
		fill_rect(cx + 2, cy + 2, cw - 4, 5, cl_lit);
		fill_rect(cx + 6, cy - 1, cw / 2, 4, cl_lit);
		fill_rect(cx + cw / 2 - 2, cy + 1, cw / 3 + 2, 3, cl_lit);
	}

	/* 5. Far Mountain Ridge (Pelican Town skyline silhouette) */
	uint16_t m_far  = rgb_to565(g_theme.mtn_far);
	uint16_t m_far2 = col_darken(m_far, 224);
	uint16_t m_near = rgb_to565(g_theme.mtn_near);
	uint16_t m_near_hi = col_blend565(m_near, rgb565(174, 214, 118), 55);

	float scroll_far = g_game.world_dist * 0.35f;
	float scroll_near = g_game.world_dist * 0.85f;
	for (int x = 0; x < WIDTH; x++) {
		/* Far jagged alpine peaks */
		float fx = ((float)x + scroll_far) * 0.045f;
		float h_far = 14.0f + 11.0f * sinf(fx) + 6.0f * sinf(fx * 2.3f + 1.1f) +
		              3.0f * fabsf(sinf(fx * 4.7f));
		int y_far = HORIZON_Y - (int)h_far;
		if (y_far < HUD_H) y_far = HUD_H;
		for (int y = y_far; y < HORIZON_Y; y++) {
			fb_buf[y * WIDTH + x] = (y < y_far + 3) ? m_far : m_far2;
		}

		/* Near Stardew rolling pine hills */
		float nx = ((float)x + scroll_near) * 0.065f;
		int tree_notch = (((x + (int)scroll_near) & 7) < 4) ? 2 : 0;
		float h_near = 7.0f + 5.5f * sinf(nx + 0.7f) + 3.0f * cosf(nx * 2.1f) + (float)tree_notch;
		int y_near = HORIZON_Y - (int)h_near;
		if (y_near < HUD_H) y_near = HUD_H;
		for (int y = y_near; y < HORIZON_Y; y++) {
			fb_buf[y * WIDTH + x] = (y == y_near) ? m_near_hi : m_near;
		}
	}
}

static void render_ground_3d(void)
{
	uint16_t grass_a = rgb_to565(g_theme.grass_a);
	uint16_t grass_b = rgb_to565(g_theme.grass_b);
	uint16_t path_a  = rgb_to565(g_theme.path_a);
	uint16_t path_b  = rgb_to565(g_theme.path_b);
	uint16_t p_edge  = rgb_to565(g_theme.path_edge);
	uint16_t p_rut   = rgb_to565(g_theme.path_rut);
	uint16_t fog_c   = rgb_to565(g_theme.fog);

	uint16_t flw_y = lit_col(252, 224,  76, 4.0f);
	uint16_t flw_p = lit_col(246, 128, 158, 4.0f);
	uint16_t flw_b = lit_col(118, 186, 250, 4.0f);

	for (int y = HORIZON_Y; y < HEIGHT; y++) {
		float z = g_row_z[y];
		float wz = z + g_game.world_dist;
		int band = ((int)floorf(wz * 0.85f)) & 1;

		uint16_t gcol = band ? grass_a : grass_b;
		uint16_t pcol = band ? path_a  : path_b;
		uint16_t ecol = p_edge;
		uint16_t rcol = p_rut;

		/* Subtle atmospheric perspective near horizon */
		if (z > 10.0f) {
			int fa = (int)((z - 10.0f) * (175.0f / (Z_FAR - 10.0f)));
			if (fa > 180) fa = 180;
			gcol = col_blend565(gcol, fog_c, fa);
			pcol = col_blend565(pcol, fog_c, fa);
			ecol = col_blend565(ecol, fog_c, fa);
			rcol = col_blend565(rcol, fog_c, fa);
		}

		int cx = VP_X + g_shake_x;
		int hw = g_row_road_hw[y];
		int rl = cx - hw;
		int rr = cx + hw;
		int border_w = hw > 20 ? 3 : (hw > 8 ? 2 : 1);

		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = 0; x < WIDTH; x++) {
			if (x < rl - border_w || x > rr + border_w) {
				row[x] = gcol;
			} else if (x < rl || x > rr) {
				row[x] = ecol;
			} else {
				/* Subtle cart-track ruts & pebble texture on the dirt path */
				int dx = abs(x - cx);
				if (hw > 14 && dx > (hw * 3) / 7 && dx < (hw * 4) / 7) {
					row[x] = rcol;
				} else {
					row[x] = pcol;
				}
			}
		}

		/* Tiny Stardew wildflowers scattered in the scrolling meadow */
		if (z < 11.0f && (y & 3) == 0) {
			int cell = (int)floorf(wz * 1.4f);
			uint32_t h = (uint32_t)cell * 2654435761u;
			int side = (h & 1u) ? 1 : -1;
			float wx = side * (ROAD_HALF_W + 0.35f + (float)((h >> 8) & 0x3Fu) * 0.032f);
			int fx = cx + (int)(wx * FOV_SCALE / z);
			if (fx > 1 && fx < WIDTH - 2) {
				uint16_t fc = (h & 6u) == 0 ? flw_y : ((h & 6u) == 2 ? flw_p : flw_b);
				row[fx] = fc;
				if (z < 5.0f) row[fx + 1] = fc;
			}
		}
	}
}

/* ---------------- 3D Scenery & Fence Rendering ---------------- */
static void render_fence_pair(float z_near, float z_far)
{
	uint16_t post_f = lit_col(162, 102, 52, z_near);
	uint16_t post_t = lit_col(196, 134, 74, z_near);
	uint16_t post_s = lit_col(120,  72, 34, z_near);
	uint16_t rail_c = lit_col(148,  92, 46, (z_near + z_far) * 0.5f);

	for (int s = -1; s <= 1; s += 2) {
		float fx = (float)s * (ROAD_HALF_W + 0.14f);
		/* Rails connecting this post to the next deeper post */
		if (z_far < Z_FAR) {
			int x0, y0, x1, y1;
			proj3d(fx, 0.34f, z_near, &x0, &y0);
			proj3d(fx, 0.34f, z_far,  &x1, &y1);
			draw_line(x0, y0, x1, y1, rail_c);
			if (z_near < 8.0f) draw_line(x0, y0 + 1, x1, y1 + 1, COL_OUTLINE);

			proj3d(fx, 0.18f, z_near, &x0, &y0);
			proj3d(fx, 0.18f, z_far,  &x1, &y1);
			draw_line(x0, y0, x1, y1, rail_c);
		}
		/* 3D wooden fence post */
		draw_box3d(fx, 0.0f, z_near, 0.12f, 0.46f, 0.12f,
		           post_f, post_t, post_s, z_near < 11.0f);
	}
}

static void render_prop(const struct scenery_prop *p)
{
	if (p->z < Z_NEAR || p->z > Z_FAR) return;

	int bx, by;
	proj3d(p->wx, 0.0f, p->z, &bx, &by);
	float sc = (FOV_SCALE / p->z) * p->scale;
	if (sc < 2.0f) return;

	/* Ground shadow */
	fill_ellipse_alpha(bx, by, (int)(sc * 0.42f), (int)(sc * 0.12f) + 1,
	                   rgb565(24, 42, 20), 90);

	if (p->kind == PROP_PINE) {
		/* Stardew Pine Tree: trunk + 3 layered emerald/teal pixel tiers */
		int tw = (int)(sc * 0.18f) + 1;
		int th = (int)(sc * 0.36f) + 1;
		fill_rect(bx - tw / 2, by - th, tw, th, lit_col(118, 70, 36, p->z));

		uint16_t c_dark = lit_col( 34,  94,  58, p->z);
		uint16_t c_mid  = lit_col( 52, 130,  72, p->z);
		uint16_t c_hi   = lit_col( 88, 168,  86, p->z);

		for (int tier = 0; tier < 3; tier++) {
			int tier_bot = by - th - (int)(tier * sc * 0.34f) + (int)(sc * 0.12f);
			int tier_h   = (int)(sc * (0.58f - tier * 0.08f)) + 2;
			int half_w   = (int)(sc * (0.56f - tier * 0.12f)) + 2;
			fill_trapezoid(tier_bot - tier_h, bx, bx,
			               tier_bot, bx - half_w, bx + half_w,
			               tier == 0 ? c_dark : (tier == 1 ? c_mid : c_hi));
			if (p->z < 12.0f) {
				draw_line(bx, tier_bot - tier_h, bx - half_w, tier_bot, COL_OUTLINE);
				draw_line(bx, tier_bot - tier_h, bx + half_w, tier_bot, COL_OUTLINE);
			}
		}
	} else if (p->kind == PROP_OAK) {
		/* Stardew Oak / Maple Tree: warm trunk + rounded lush canopy */
		int tw = (int)(sc * 0.22f) + 1;
		int th = (int)(sc * 0.56f) + 2;
		fill_rect(bx - tw / 2, by - th, tw, th, lit_col(132, 80, 42, p->z));
		if (p->z < 12.0f)
			draw_rect_outline(bx - tw / 2, by - th, tw, th, COL_OUTLINE);

		int cr = (int)(sc * 0.52f) + 2;
		int cy = by - th - cr / 2;
		/* Variant 0/1 = lush green oak, Variant 2 = golden maple, Variant 3 = cherry blossom! */
		uint16_t c_shd, c_mid, c_hi;
		if (p->variant == 2) {
			c_shd = lit_col(176,  86,  38, p->z);
			c_mid = lit_col(224, 134,  48, p->z);
			c_hi  = lit_col(248, 186,  72, p->z);
		} else if (p->variant == 3) {
			c_shd = lit_col(204, 114, 146, p->z);
			c_mid = lit_col(242, 158, 184, p->z);
			c_hi  = lit_col(254, 206, 222, p->z);
		} else {
			c_shd = lit_col( 44, 112,  52, p->z);
			c_mid = lit_col( 76, 156,  64, p->z);
			c_hi  = lit_col(128, 198,  84, p->z);
		}
		if (p->z < 11.0f)
			fill_circle(bx, cy, cr + 1, COL_OUTLINE);
		fill_circle(bx, cy, cr, c_shd);
		fill_circle(bx - cr / 4, cy - cr / 5, (cr * 3) / 4, c_mid);
		fill_circle(bx - cr / 3, cy - cr / 3, cr / 2, c_hi);
	} else if (p->kind == PROP_CABIN) {
		/* Cozy Stardew Red Barn / Farmhouse with glowing night windows! */
		float cw = 1.35f * p->scale;
		float ch = 0.95f * p->scale;
		uint16_t wall_f = lit_col(194,  76,  58, p->z);
		uint16_t wall_t = lit_col(148,  52,  42, p->z);
		uint16_t wall_s = lit_col(152,  56,  44, p->z);
		draw_box3d(p->wx, 0.0f, p->z, cw, ch, 1.0f * p->scale,
		           wall_f, wall_t, wall_s, p->z < 16.0f);

		/* Gabled wooden roof */
		int rl, rr, rt_y, rb_y, rx_c;
		proj3d(p->wx - cw * 0.60f, ch * 0.96f, p->z, &rl, &rb_y);
		proj3d(p->wx + cw * 0.60f, ch * 0.96f, p->z, &rr, &rb_y);
		proj3d(p->wx, ch * 1.58f, p->z, &rx_c, &rt_y);
		fill_trapezoid(rt_y, rx_c, rx_c, rb_y, rl, rr, lit_col(138, 66, 44, p->z));
		if (p->z < 15.0f) {
			draw_line(rx_c, rt_y, rl, rb_y, COL_OUTLINE);
			draw_line(rx_c, rt_y, rr, rb_y, COL_OUTLINE);
			draw_line(rl, rb_y, rr, rb_y, COL_OUTLINE);
		}

		/* Warm glowing window (bright golden at sunset/night!) */
		int wx0, wy0;
		proj3d(p->wx, ch * 0.50f, p->z, &wx0, &wy0);
		int ws = (int)(sc * 0.24f) + 1;
		if (ws >= 2) {
			uint16_t wcol = (g_theme.night_amt > 0.2f)
			                ? COL_WINDOW_LIT
			                : lit_col(164, 214, 232, p->z);
			fill_rect(wx0 - ws / 2, wy0 - ws / 2, ws, ws, wcol);
			draw_rect_outline(wx0 - ws / 2, wy0 - ws / 2, ws, ws, COL_OUTLINE);
		}
	} else {
		/* Berry Bush */
		int br = (int)(sc * 0.28f) + 2;
		int cy = by - br + 1;
		if (p->z < 11.0f) fill_circle(bx, cy, br + 1, COL_OUTLINE);
		fill_circle(bx, cy, br, lit_col(52, 128, 56, p->z));
		fill_circle(bx - br / 4, cy - br / 4, (br * 2) / 3, lit_col(96, 174, 72, p->z));
		if (br >= 4) {
			put_px(bx + br / 3, cy, lit_col(224, 68, 78, p->z));
			put_px(bx - br / 4, cy + br / 4, lit_col(224, 68, 78, p->z));
		}
	}
}

/* ---------------- 3D Obstacle Rendering ---------------- */
static void render_obstacle(const struct obstacle *o)
{
	if (!o->active || o->z < Z_NEAR || o->z > Z_FAR) return;

	int gx, gy;
	proj3d(0.0f, 0.0f, o->z + o->depth * 0.35f, &gx, &gy);
	float sc = FOV_SCALE / o->z;

	/* Clear ground shadow directly on dirt path — vital for 3D depth judgment! */
	int srx = (int)(o->half_w * sc * 0.95f) + 2;
	int sry = (int)(sc * 0.15f) + 2;
	int shd_a = (o->kind == OBS_CROW_HIGH) ? 85 : 135;
	fill_ellipse_alpha(gx, gy, srx, sry, rgb565(42, 26, 14), shd_a);

	switch (o->kind) {
	case OBS_HAY: {
		/* Golden Stardew Hay Bale with twine straps */
		draw_box3d(0.0f, 0.0f, o->z, o->half_w * 2.0f, o->height, o->depth,
		           lit_col(228, 186, 78, o->z),
		           lit_col(248, 214, 110, o->z),
		           lit_col(190, 148, 54, o->z), true);
		/* Twine straps on front face */
		int lx, rx, ty, by;
		proj3d(-o->half_w * 0.55f, o->height, o->z, &lx, &ty);
		proj3d( o->half_w * 0.55f, 0.0f,      o->z, &rx, &by);
		if (by - ty >= 4) {
			uint16_t twine = lit_col(138, 78, 34, o->z);
			fill_rect(lx, ty + 1, 2, by - ty - 1, twine);
			fill_rect(rx - 1, ty + 1, 2, by - ty - 1, twine);
			/* Horizontal straw lines */
			uint16_t straw = lit_col(194, 148, 52, o->z);
			int midy = (ty + by) / 2;
			draw_line(lx - 4, midy, rx + 4, midy, straw);
		}
		break;
	}
	case OBS_STUMP: {
		/* Mossy Fallen Valley Log + cute Stardew red mushroom */
		draw_box3d(0.0f, 0.0f, o->z, o->half_w * 2.0f, o->height, o->depth,
		           lit_col(126, 78, 42, o->z),
		           lit_col(164, 114, 66, o->z),
		           lit_col(96, 56, 30, o->z), true);
		/* Green moss patch on top */
		draw_box3d(-0.22f, o->height, o->z + 0.04f, 0.45f, 0.07f, o->depth * 0.7f,
		           lit_col(84, 162, 68, o->z),
		           lit_col(116, 196, 84, o->z),
		           lit_col(64, 130, 52, o->z), false);
		/* Little red-capped mushroom on the right end */
		int mx, my;
		proj3d(0.32f, o->height + 0.14f, o->z, &mx, &my);
		int mr = (int)(sc * 0.12f);
		if (mr >= 2) {
			fill_rect(mx - 1, my, 3, mr + 2, lit_col(244, 232, 206, o->z));
			fill_circle(mx, my, mr + 1, COL_OUTLINE);
			fill_circle(mx, my, mr, lit_col(222, 62, 56, o->z));
			put_px(mx - 1, my - 1, lit_col(255, 246, 232, o->z));
		}
		break;
	}
	case OBS_CACTUS: {
		/* Stardew Desert Prickly Cactus with 3D arms + pink blossom */
		uint16_t cf = lit_col( 64, 152,  68, o->z);
		uint16_t ct = lit_col(106, 198,  92, o->z);
		uint16_t cs = lit_col( 44, 116,  52, o->z);
		/* Left arm */
		draw_box3d(-0.34f, 0.30f, o->z + 0.06f, 0.20f, 0.34f, 0.20f, cf, ct, cs, true);
		draw_box3d(-0.20f, 0.30f, o->z + 0.06f, 0.24f, 0.14f, 0.20f, cf, ct, cs, false);
		/* Right arm */
		draw_box3d( 0.34f, 0.42f, o->z + 0.06f, 0.20f, 0.32f, 0.20f, cf, ct, cs, true);
		draw_box3d( 0.20f, 0.42f, o->z + 0.06f, 0.24f, 0.14f, 0.20f, cf, ct, cs, false);
		/* Main central trunk */
		draw_box3d(0.0f, 0.0f, o->z, 0.34f, o->height, 0.34f, cf, ct, cs, true);
		/* Sunlit rib & cute pink Stardew cactus flower */
		int fx, fy;
		proj3d(0.0f, o->height + 0.08f, o->z + 0.08f, &fx, &fy);
		int fr = (int)(sc * 0.09f);
		if (fr >= 1) {
			fill_circle(fx, fy, fr + 1, lit_col(246, 118, 162, o->z));
			put_px(fx, fy, lit_col(255, 232, 112, o->z));
		}
		break;
	}
	case OBS_PUMPKIN: {
		/* Stardew Harvest Crate + Giant Glowing Orange Pumpkin */
		draw_box3d(0.0f, 0.0f, o->z, 0.88f, 0.38f, 0.56f,
		           lit_col(164, 108, 56, o->z),
		           lit_col(196, 138, 78, o->z),
		           lit_col(128, 78, 38, o->z), true);
		draw_box3d(0.0f, 0.38f, o->z + 0.05f, 0.62f, 0.40f, 0.46f,
		           lit_col(236, 122, 36, o->z),
		           lit_col(250, 156, 56, o->z),
		           lit_col(196, 88, 24, o->z), true);
		/* Rib highlight & green stem */
		draw_box3d(0.0f, 0.78f, o->z + 0.20f, 0.12f, 0.14f, 0.12f,
		           lit_col(68, 138, 52, o->z),
		           lit_col(98, 178, 72, o->z),
		           lit_col(48, 102, 38, o->z), false);
		break;
	}
	case OBS_CROW_LOW:
	case OBS_CROW_HIGH: {
		/* Flapping Stardew Valley Crow */
		float flap = sinf(g_game.elapsed * 16.0f + o->anim);
		float bob = 0.06f * cosf(g_game.elapsed * 8.0f + o->anim);
		float cy = o->y + bob;

		uint16_t body_f = lit_col(42, 40, 62, o->z);
		uint16_t body_t = lit_col(68, 66, 98, o->z);
		uint16_t body_s = lit_col(28, 26, 44, o->z);
		draw_box3d(0.0f, cy, o->z, 0.42f, 0.28f, 0.44f, body_f, body_t, body_s, true);

		/* Flapping left & right wings */
		int lx, ly, rx, ry, bx0, by0;
		proj3d(-0.18f, cy + 0.18f, o->z + 0.10f, &bx0, &by0);
		proj3d(-0.78f, cy + 0.18f + flap * 0.28f, o->z + 0.10f, &lx, &ly);
		proj3d( 0.78f, cy + 0.18f + flap * 0.28f, o->z + 0.10f, &rx, &ry);
		int rbx0, rby0;
		proj3d( 0.18f, cy + 0.18f, o->z + 0.10f, &rbx0, &rby0);
		int wt = (int)(sc * 0.08f) + 2;
		for (int t = -wt / 2; t <= wt / 2; t++) {
			draw_line(bx0, by0 + t, lx, ly + t, body_t);
			draw_line(rbx0, rby0 + t, rx, ry + t, body_t);
		}
		/* Bright yellow beak & glinting eyes */
		int kx, ky;
		proj3d(0.0f, cy + 0.12f, o->z - 0.02f, &kx, &ky);
		int bs = (int)(sc * 0.09f) + 1;
		fill_rect(kx - bs / 2, ky, bs, bs, lit_col(250, 206, 62, o->z));
		if (bs >= 2) {
			put_px(kx - bs, ky - 2, rgb565(255, 110, 96));
			put_px(kx + bs, ky - 2, rgb565(255, 110, 96));
		}
		break;
	}
	}
}

/* ---------------- 3D Stardew "Pepper Rex" Dinosaur ---------------- */
static void render_dino(void)
{
	float dy = g_game.dino_y;
	float z  = DINO_Z;

	/* Ground shadow beneath dino (shrinks & softens as dino jumps!) */
	int sx_shd, sy_shd;
	proj3d(0.0f, 0.0f, z + 0.15f, &sx_shd, &sy_shd);
	float height_factor = 1.0f / (1.0f + dy * 0.75f);
	int srx = (int)(26.0f * height_factor);
	int sry = (int)(7.0f  * height_factor);
	int shd_a = (int)(135.0f * height_factor);
	fill_ellipse_alpha(sx_shd, sy_shd, srx, sry, rgb565(36, 22, 12), shd_a);

	/* Squash & stretch + ducking */
	float sy_scale = 1.0f - g_game.squash * 0.18f;
	float sx_scale = 1.0f + g_game.squash * 0.12f;
	if (g_game.ducking && g_game.on_ground) {
		sy_scale *= 0.62f;
		sx_scale *= 1.15f;
	}

	/* Running bob & tail wag */
	float leg_sin = g_game.on_ground ? sinf(g_game.run_phase) : 0.0f;
	float bob     = g_game.on_ground ? fabsf(leg_sin) * 0.055f : 0.0f;
	float wag     = sinf(g_game.run_phase * 0.75f) * 0.11f;
	float base_y  = dy + bob;

	uint16_t g_front = lit_col( 82, 178,  68, z);
	uint16_t g_top   = lit_col(136, 218,  94, z);
	uint16_t g_side  = lit_col( 54, 134,  48, z);
	uint16_t g_dark  = lit_col( 44, 112,  42, z);
	uint16_t belly_c = lit_col(234, 222, 152, z);
	uint16_t spine_f = lit_col(236, 148,  52, z);
	uint16_t spine_t = lit_col(252, 188,  82, z);

	/* 1. Snout & Head (deepest / forward along +Z, slightly turned right for 3/4 charm) */
	float head_y = base_y + (0.56f * sy_scale);
	draw_box3d(0.08f, head_y + 0.02f, z + 0.34f, 0.36f * sx_scale, 0.24f * sy_scale, 0.28f,
	           g_front, g_top, g_side, true); /* Snout */
	draw_box3d(0.04f, head_y, z + 0.14f, 0.46f * sx_scale, 0.32f * sy_scale, 0.28f,
	           g_front, g_top, g_side, true); /* Head */

	/* Cute pixel eyes on side/front of head */
	int ex, ey;
	proj3d(0.24f * sx_scale, head_y + 0.20f * sy_scale, z + 0.22f, &ex, &ey);
	if (g_game.state == STATE_GAMEOVER) {
		/* Stunned X_X eye! */
		draw_line(ex - 2, ey - 2, ex + 2, ey + 2, COL_OUTLINE);
		draw_line(ex + 2, ey - 2, ex - 2, ey + 2, COL_OUTLINE);
	} else if (g_game.blink_t <= 0.0f) {
		fill_rect(ex - 2, ey - 2, 4, 4, rgb565(255, 255, 250));
		fill_rect(ex - 1, ey - 1, 2, 3, COL_OUTLINE);
	} else {
		fill_rect(ex - 2, ey, 4, 1, COL_OUTLINE);
	}

	/* 2. Two articulated running legs (pumping alternately!) */
	float l_lift = g_game.on_ground ? (leg_sin > 0.0f ? leg_sin * 0.16f : 0.0f) : 0.10f;
	float r_lift = g_game.on_ground ? (leg_sin < 0.0f ? -leg_sin * 0.16f : 0.0f) : 0.12f;
	draw_box3d(-0.18f * sx_scale, base_y + l_lift, z + 0.02f,
	           0.18f, 0.28f * sy_scale, 0.20f, g_dark, g_front, g_side, true);
	draw_box3d( 0.18f * sx_scale, base_y + r_lift, z + 0.02f,
	           0.18f, 0.28f * sy_scale, 0.20f, g_dark, g_front, g_side, true);

	/* 3. Plump Torso + Cream Belly Stripe */
	draw_box3d(0.0f, base_y + 0.22f * sy_scale, z - 0.02f,
	           0.54f * sx_scale, 0.42f * sy_scale, 0.42f,
	           g_front, g_top, g_side, true);
	/* Little arms on sides */
	draw_box3d(-0.31f * sx_scale, base_y + 0.36f * sy_scale, z + 0.14f,
	           0.12f, 0.14f * sy_scale, 0.14f, g_front, g_top, g_side, true);
	draw_box3d( 0.31f * sx_scale, base_y + 0.36f * sy_scale, z + 0.14f,
	           0.12f, 0.14f * sy_scale, 0.14f, g_front, g_top, g_side, true);

	/* 4. Orange Stardew Pepper-Rex Dorsal Spine Plates along back & head */
	draw_box3d(0.04f, head_y + 0.31f * sy_scale, z + 0.18f,
	           0.11f, 0.09f, 0.12f, spine_f, spine_t, spine_f, true);
	draw_box3d(0.0f, base_y + 0.63f * sy_scale, z + 0.06f,
	           0.12f, 0.10f, 0.14f, spine_f, spine_t, spine_f, true);
	draw_box3d(wag * 0.4f, base_y + 0.56f * sy_scale, z - 0.10f,
	           0.11f, 0.09f, 0.12f, spine_f, spine_t, spine_f, true);

	/* 5. Wagging 3-segment tail (closest to camera at rear of dino!) */
	draw_box3d(wag * 0.55f, base_y + 0.28f * sy_scale, z - 0.20f,
	           0.32f * sx_scale, 0.26f * sy_scale, 0.20f,
	           g_front, g_top, g_side, true);
	/* Subtle cream underside hint on tail base */
	int bx, by;
	proj3d(wag * 0.55f, base_y + 0.28f * sy_scale, z - 0.20f, &bx, &by);
	fill_rect(bx - 6, by - 3, 12, 3, belly_c);

	draw_box3d(wag * 1.15f, base_y + 0.25f * sy_scale, z - 0.34f,
	           0.18f, 0.17f * sy_scale, 0.16f,
	           g_front, g_top, g_side, true);
	draw_box3d(wag * 1.65f, base_y + 0.23f * sy_scale, z - 0.44f,
	           0.10f, 0.10f * sy_scale, 0.10f,
	           spine_f, spine_t, spine_f, true);

	/* Dizzy circling stars above head on Game Over */
	if (g_game.state == STATE_GAMEOVER) {
		for (int i = 0; i < 3; i++) {
			float a = g_game.elapsed * 5.0f + (float)i * (2.0f * M_PI / 3.0f);
			int stx, sty;
			proj3d(cosf(a) * 0.35f, head_y + 0.46f + sinf(a) * 0.08f, z + 0.15f, &stx, &sty);
			fill_rect(stx - 2, sty - 1, 5, 3, COL_GOLD);
			fill_rect(stx - 1, sty - 2, 3, 5, COL_GOLD);
			put_px(stx, sty, rgb565(255, 255, 230));
		}
	}
}

/* ---------------- Particles & Night Fireflies ---------------- */
static void render_particles(void)
{
	for (int i = 0; i < MAX_PARTICLES; i++) {
		struct particle *p = &g_game.parts[i];
		if (!p->active) continue;
		int sx, sy;
		proj3d(p->wx, p->wy, p->wz, &sx, &sy);
		int sz = p->size;
		if (p->life < p->max_life * 0.35f && sz > 1) sz--;
		fill_rect(sx - sz / 2, sy - sz / 2, sz, sz, p->col);
	}

	/* Floating golden Stardew fireflies during dusk & night */
	if (g_theme.night_amt > 0.30f) {
		int fa = (int)((g_theme.night_amt - 0.25f) * 280.0f);
		if (fa > 220) fa = 220;
		for (int i = 0; i < 6; i++) {
			float t = g_game.elapsed * (0.9f + 0.2f * i) + (float)i * 2.1f;
			int fx = (int)(120.0f + sinf(t * 0.7f + i) * 108.0f);
			int fy = (int)(120.0f + cosf(t * 1.1f + i * 1.5f) * 48.0f);
			float glow = 0.5f + 0.5f * sinf(t * 3.5f);
			int a = (int)(fa * glow);
			put_px_blend(fx, fy, rgb565(255, 246, 132), a);
			put_px_blend(fx + 1, fy, rgb565(255, 218, 72), a / 2);
			put_px_blend(fx, fy + 1, rgb565(255, 218, 72), a / 2);
		}
	}
}

/* ---------------- Stardew Valley HUD & Overlays ---------------- */
static void render_hud(void)
{
	/* Top wooden Stardew bar (y = 0..25) */
	fill_rect(0, 0, WIDTH, HUD_H, COL_WOOD_MID);
	fill_rect(0, 0, WIDTH, 2, COL_WOOD_LIGHT);
	fill_rect(0, HUD_H - 2, WIDTH, 1, COL_WOOD_DARK);
	fill_rect(0, HUD_H - 1, WIDTH, 1, COL_OUTLINE);

	/* Parchment score box on left */
	fill_rect(4, 3, 152, 20, COL_PARCHMENT);
	draw_rect_outline(4, 3, 152, 20, COL_OUTLINE);
	fill_rect(5, 21, 150, 1, COL_PARCH_SHAD);

	char buf[32];
	snprintf(buf, sizeof(buf), "HI %05d", g_game.best_score);
	draw_text(9, 10, buf, 1, COL_WOOD_DARK);

	snprintf(buf, sizeof(buf), "%05d", g_game.score);
	uint16_t scol = (g_game.milestone_flash_t > 0.0f && ((int)(g_game.elapsed * 14.0f) & 1))
	                ? COL_GOLD_DEEP : COL_TEXT_INK;
	draw_text(74, 7, buf, 2, scol);

	/* Right side: Day-phase badge + KEY0 active lamp */
	fill_rect(160, 3, 76, 20, COL_PARCHMENT);
	draw_rect_outline(160, 3, 76, 20, COL_OUTLINE);

	/* Tiny pixel sun/moon indicator */
	float p = g_game.time_phase;
	while (p < 0.0f) p += 4.0f;
	while (p >= 4.0f) p -= 4.0f;
	if (p < 1.8f) {
		fill_circle(171, 13, 4, COL_GOLD);
		draw_rect_outline(167, 9, 9, 9, COL_GOLD_DEEP);
	} else if (p < 2.85f) {
		fill_circle(171, 13, 4, rgb565(242, 124, 58));
	} else {
		fill_circle(171, 13, 4, rgb565(64, 88, 146));
		fill_circle(170, 12, 3, COL_GOLD);
	}

	/* KEY0 live pressed pip */
	draw_text(181, 10, "KEY0", 1, COL_TEXT_INK);
	bool k_active = g_key0.pressed || g_game.jump_holding;
	fill_rect(210, 8, 10, 10, COL_OUTLINE);
	fill_rect(211, 9, 8, 8, k_active ? rgb565(94, 218, 84) : rgb565(178, 152, 114));
	if (k_active)
		fill_rect(213, 11, 3, 3, rgb565(220, 255, 200));

	/* Buzzer tiny note pip if SFX enabled */
	if (g_sfx_enabled)
		fill_rect(225, 10, 5, 6, COL_GOLD_DEEP);

	/* Floating +100 milestone toast! */
	if (g_game.milestone_flash_t > 0.0f) {
		char mtxt[16];
		snprintf(mtxt, sizeof(mtxt), "%d!", g_game.last_milestone);
		int ty = 34 - (int)((1.2f - g_game.milestone_flash_t) * 10.0f);
		draw_text_centered(ty, mtxt, 2, COL_GOLD, COL_OUTLINE);
	}
}

static void render_title_overlay(void)
{
	draw_stardew_panel(16, 36, 208, 62);
	draw_text_centered(47, "VALLEY DINO", 2, rgb565(78, 146, 52), COL_OUTLINE);
	draw_text_centered(67, "3D HARVEST RUN", 1, COL_WOOD_DARK, COL_PARCH_SHAD);
	/* Little leaf accent */
	fill_rect(28, 49, 5, 5, rgb565(96, 178, 68));
	fill_rect(207, 49, 5, 5, rgb565(96, 178, 68));

	/* Blinking KEY0 prompt box at bottom */
	if (((int)(g_game.elapsed * 2.5f) & 1) == 0) {
		draw_stardew_panel(26, 202, 188, 30);
		draw_text_centered(210, "PRESS KEY0 TO RUN", 1, COL_TEXT_INK, COL_PARCH_SHAD);
		draw_text_centered(220, "HOLD = HIGH JUMP", 1, COL_WOOD_MID, COL_PARCH_SHAD);
	}
}

static void render_gameover_overlay(void)
{
	draw_stardew_panel(22, 54, 196, 118);
	draw_text_centered(65, "GAME OVER", 2, COL_RED_BARN, COL_OUTLINE);

	fill_rect(36, 86, 168, 2, COL_WOOD_LIGHT);

	char line[32];
	snprintf(line, sizeof(line), "SCORE  %05d", g_game.score);
	draw_text_centered(96, line, 1, COL_TEXT_INK, COL_PARCH_SHAD);

	snprintf(line, sizeof(line), "BEST   %05d", g_game.best_score);
	draw_text_centered(110, line, 1, COL_WOOD_DARK, COL_PARCH_SHAD);

	if (g_game.new_best) {
		fill_rect(82, 123, 76, 13, COL_GOLD);
		draw_rect_outline(82, 123, 76, 13, COL_OUTLINE);
		draw_text_centered(126, "NEW BEST!", 1, COL_TEXT_INK, COL_GOLD);
	}

	if (g_game.gameover_t > 0.35f && (((int)(g_game.elapsed * 3.0f) & 1) == 0)) {
		draw_text_centered(146, "PRESS KEY0 TO RETRY", 1, rgb565(58, 122, 46), COL_PARCH_SHAD);
	}
}

/* ---------------- Depth-Sorted 3D World Pass ---------------- */
enum draw_item_type {
	ITEM_FENCE = 0,
	ITEM_PROP,
	ITEM_OBS,
	ITEM_DINO,
};

struct draw_item {
	enum draw_item_type type;
	float z;
	int idx;
	float z_far;
};

static int cmp_draw_item_desc(const void *a, const void *b)
{
	float za = ((const struct draw_item *)a)->z;
	float zb = ((const struct draw_item *)b)->z;
	return (za < zb) ? 1 : ((za > zb) ? -1 : 0);
}

static void render_frame(void)
{
	/* Screen shake on bonk */
	if (g_game.shake_t > 0.0f) {
		int amp = (int)(g_game.shake_t * 14.0f) + 1;
		g_shake_x = (int)(xorshift32() % (uint32_t)(amp * 2 + 1)) - amp;
		g_shake_y = (int)(xorshift32() % (uint32_t)(amp * 2 + 1)) - amp;
	} else {
		g_shake_x = 0;
		g_shake_y = 0;
	}

	eval_theme(g_game.time_phase + g_game.manual_phase_offset, &g_theme);

	render_sky_and_mountains();
	render_ground_3d();

	/* Collect all 3D entities for exact painter's-algorithm back-to-front draw */
	struct draw_item items[FENCE_COUNT + MAX_PROPS + MAX_OBS + 1];
	int n_items = 0;

	/* Fence posts spaced every FENCE_STEP */
	float f_off = fmodf(g_game.world_dist, FENCE_STEP);
	for (int i = 0; i < FENCE_COUNT; i++) {
		float fz = 1.6f + (float)i * FENCE_STEP - f_off;
		if (fz >= Z_NEAR && fz <= Z_FAR) {
			items[n_items].type = ITEM_FENCE;
			items[n_items].z = fz;
			items[n_items].z_far = fz + FENCE_STEP;
			items[n_items].idx = i;
			n_items++;
		}
	}

	for (int i = 0; i < MAX_PROPS; i++) {
		if (g_game.props[i].z >= Z_NEAR && g_game.props[i].z <= Z_FAR) {
			items[n_items].type = ITEM_PROP;
			items[n_items].z = g_game.props[i].z;
			items[n_items].idx = i;
			n_items++;
		}
	}

	for (int i = 0; i < MAX_OBS; i++) {
		if (g_game.obs[i].active && g_game.obs[i].z >= Z_NEAR && g_game.obs[i].z <= Z_FAR) {
			items[n_items].type = ITEM_OBS;
			items[n_items].z = g_game.obs[i].z;
			items[n_items].idx = i;
			n_items++;
		}
	}

	items[n_items].type = ITEM_DINO;
	items[n_items].z = DINO_Z;
	items[n_items].idx = 0;
	n_items++;

	qsort(items, (size_t)n_items, sizeof(items[0]), cmp_draw_item_desc);

	for (int i = 0; i < n_items; i++) {
		switch (items[i].type) {
		case ITEM_FENCE: render_fence_pair(items[i].z, items[i].z_far); break;
		case ITEM_PROP:  render_prop(&g_game.props[items[i].idx]);      break;
		case ITEM_OBS:   render_obstacle(&g_game.obs[items[i].idx]);    break;
		case ITEM_DINO:  render_dino();                                 break;
		}
	}

	render_particles();

	/* Reset shake before drawing crisp UI */
	g_shake_x = 0;
	g_shake_y = 0;

	render_hud();
	if (g_game.state == STATE_TITLE)
		render_title_overlay();
	else if (g_game.state == STATE_GAMEOVER)
		render_gameover_overlay();
}

/* ---------------- Game Physics & Simulation ---------------- */
static void trigger_jump(double now)
{
	g_game.on_ground = false;
	g_game.dino_vy = 6.45f;
	g_game.jump_holding = true;
	g_game.jump_hold_t = 0.0f;
	g_game.jump_buf_t = 0.0f;
	g_game.coyote_t = 0.0f;
	g_game.squash = -0.85f; /* stretch upward on launch */
	spawn_dust_burst(0.0f, 6);
	beep_trigger(now, 0.020);
}

static void game_update(float dt, double now, bool jump_edge, bool jump_held, bool fast_fall)
{
	g_game.elapsed += dt;

	/* Occasional cute dino eye blink */
	if (g_game.blink_t > 0.0f) {
		g_game.blink_t -= dt;
	} else if ((xorshift32() & 255u) == 0u) {
		g_game.blink_t = 0.14f;
	}

	if (g_game.shake_t > 0.0f) {
		g_game.shake_t -= dt;
		if (g_game.shake_t < 0.0f) g_game.shake_t = 0.0f;
	}

	if (g_game.milestone_flash_t > 0.0f) {
		g_game.milestone_flash_t -= dt;
		if (g_game.milestone_flash_t < 0.0f) g_game.milestone_flash_t = 0.0f;
	}

	/* Relax squash & stretch smoothly */
	g_game.squash *= expf(-12.0f * dt);

	/* Update particles */
	for (int i = 0; i < MAX_PARTICLES; i++) {
		struct particle *p = &g_game.parts[i];
		if (!p->active) continue;
		p->life -= dt;
		if (p->life <= 0.0f) { p->active = false; continue; }
		p->wx += p->vx * dt;
		p->wy += p->vy * dt;
		p->wz += p->vz * dt;
		p->vy -= 4.2f * dt;
		if (p->wy < 0.02f) { p->wy = 0.02f; p->vy = 0.0f; }
	}

	/* Title screen gentle attract mode */
	if (g_game.state == STATE_TITLE) {
		float idle_spd = 5.5f;
		g_game.world_dist += idle_spd * dt;
		g_game.run_phase += dt * 9.0f;
		g_game.time_phase = fmodf(g_game.elapsed * 0.06f, 4.0f);

		for (int i = 0; i < MAX_PROPS; i++) {
			g_game.props[i].z -= idle_spd * dt;
			if (g_game.props[i].z < Z_NEAR)
				g_game.props[i].z += (Z_FAR - Z_NEAR);
		}
		if (jump_edge) {
			game_reset_run(true);
			trigger_jump(now);
		}
		return;
	}

	/* Game Over freeze & retry */
	if (g_game.state == STATE_GAMEOVER) {
		g_game.gameover_t += dt;
		if (g_game.gameover_t > 0.40f && jump_edge) {
			game_reset_run(true);
			beep_trigger(now, 0.025);
		}
		return;
	}

	/* ---- STATE_PLAYING ---- */
	/* Smoothly ramp speed as score rises */
	float target_speed = 11.5f + (float)g_game.score * 0.016f;
	if (target_speed > 24.5f) target_speed = 24.5f;
	g_game.speed += (target_speed - g_game.speed) * (2.5f * dt);

	g_game.world_dist += g_game.speed * dt;
	g_game.score_f += g_game.speed * dt * 1.15f;
	g_game.score = (int)g_game.score_f;

	/* Gentle Stardew day/sunset/night progression every ~220 points */
	g_game.time_phase = fmodf(g_game.score_f / 220.0f, 4.0f);

	/* 100-point milestone celebration */
	int ms = (g_game.score / 100) * 100;
	if (ms > 0 && ms > g_game.last_milestone) {
		g_game.last_milestone = ms;
		g_game.milestone_flash_t = 1.25f;
		spawn_gold_sparkles(10);
		beep_trigger(now, 0.045);
	}

	/* Track high score */
	if (g_game.score > g_game.best_score) {
		g_game.best_score = g_game.score;
		g_game.new_best = true;
	}

	/* Input buffering & coyote time for ultra-crisp single-button KEY0 feel */
	if (jump_edge) g_game.jump_buf_t = 0.12f;
	else if (g_game.jump_buf_t > 0.0f) g_game.jump_buf_t -= dt;

	if (g_game.on_ground) g_game.coyote_t = 0.06f;
	else if (g_game.coyote_t > 0.0f) g_game.coyote_t -= dt;

	g_game.ducking = fast_fall && g_game.on_ground;

	if (g_game.jump_buf_t > 0.0f && g_game.coyote_t > 0.0f) {
		trigger_jump(now);
	}

	/* Variable jump height: holding KEY0 during initial ascent boosts arc */
	if (!g_game.on_ground) {
		if (g_game.jump_holding && jump_held && g_game.jump_hold_t < 0.18f && g_game.dino_vy > 0.0f) {
			g_game.dino_vy += 12.0f * dt;
			g_game.jump_hold_t += dt;
		} else {
			g_game.jump_holding = false;
		}

		float grav = fast_fall ? 42.0f : (g_game.dino_vy > 0.0f ? 21.5f : 26.5f);
		g_game.dino_vy -= grav * dt;
		g_game.dino_y += g_game.dino_vy * dt;

		if (g_game.dino_y <= 0.0f) {
			g_game.dino_y = 0.0f;
			g_game.dino_vy = 0.0f;
			g_game.on_ground = true;
			g_game.jump_holding = false;
			g_game.squash = 0.90f;
			spawn_dust_burst(0.0f, 5);
		}
	} else {
		g_game.run_phase += dt * (g_game.speed * 1.18f);
		/* Occasional running footstep dust puff */
		if ((xorshift32() & 7u) == 0u) {
			spawn_particle((randf01() - 0.5f) * 0.35f, 0.04f, DINO_Z - 0.12f,
			               (randf01() - 0.5f) * 0.4f, 0.35f + randf01() * 0.4f, -0.5f,
			               0.24f, rgb565(220, 178, 122), 2);
		}
	}

	/* Scroll roadside scenery */
	for (int i = 0; i < MAX_PROPS; i++) {
		g_game.props[i].z -= g_game.speed * dt;
		if (g_game.props[i].z < Z_NEAR) {
			g_game.props[i].z += (Z_FAR - Z_NEAR);
			g_game.props[i].variant = (uint8_t)(xorshift32() & 3u);
		}
	}

	/* Spawn obstacles with fair reaction spacing */
	g_game.spawn_timer -= dt;
	if (g_game.spawn_timer <= 0.0f) {
		spawn_obstacle();
		float min_gap = 0.85f + 5.6f / g_game.speed;
		float rand_gap = randf01() * (0.65f + 3.0f / g_game.speed);
		g_game.spawn_timer = min_gap + rand_gap;
	}

	/* Advance obstacles & check forgiving 3D AABB collision */
	float dino_h = (g_game.ducking && g_game.on_ground) ? 0.50f : 0.80f;
	float dino_z0 = DINO_Z - 0.12f;
	float dino_z1 = DINO_Z + 0.34f;
	float dino_y0 = g_game.dino_y + 0.04f;
	float dino_y1 = g_game.dino_y + dino_h;

	for (int i = 0; i < MAX_OBS; i++) {
		struct obstacle *o = &g_game.obs[i];
		if (!o->active) continue;
		float obs_spd = (o->kind == OBS_CROW_LOW || o->kind == OBS_CROW_HIGH)
		                ? g_game.speed * 1.12f : g_game.speed;
		o->z -= obs_spd * dt;
		if (o->z < Z_NEAR - 0.5f) {
			o->active = false;
			continue;
		}

		/* Forgiving inner collision box */
		float oz0 = o->z + 0.06f;
		float oz1 = o->z + o->depth - 0.06f;
		float oy0 = o->y + 0.05f;
		float oy1 = o->y + o->height - 0.07f;

		if (dino_z1 >= oz0 && dino_z0 <= oz1 &&
		    dino_y1 >= oy0 && dino_y0 <= oy1) {
			g_game.state = STATE_GAMEOVER;
			g_game.gameover_t = 0.0f;
			g_game.shake_t = 0.32f;
			spawn_dust_burst(g_game.dino_y + 0.3f, 12);
			beep_trigger(now, 0.085);
			if (g_game.new_best)
				save_highscore(g_game.best_score);
			break;
		}
	}
}

/* ---------------- Monotonic Time Helper ---------------- */
static double now_sec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ---------------- Main Entry ---------------- */
int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-b") || !strcmp(argv[i], "--beep"))
			g_sfx_enabled = true;
		else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("Usage: %s [-b|--beep]\n"
			       "  KEY0 (GPIO1_IO18) : Start / Jump (tap=low, hold=high) / Retry\n"
			       "  Space / w         : Jump (serial/SSH keyboard)\n"
			       "  s                 : Fast-fall / Duck\n"
			       "  t                 : Cycle time of day (Morning/Day/Sunset/Night)\n"
			       "  b                 : Toggle board buzzer SFX\n"
			       "  q / Ctrl+C        : Quit cleanly and restore gpio-keys\n",
			       argv[0]);
			return 0;
		}
	}

	signal(SIGINT,  handle_signal);
	signal(SIGTERM, handle_signal);
	signal(SIGHUP,  handle_signal);

	int fb_fd = open("/dev/fb0", O_RDWR);
	if (fb_fd < 0) {
		perror("open /dev/fb0");
		return 1;
	}

	key0_init();
	term_setup();
	init_ground_lut();

	g_rng ^= (uint32_t)time(NULL);
	g_game.best_score = load_highscore();
	init_scenery_props();
	game_reset_run(false);

	printf("VALLEY DINO 3D running on /dev/fb0 (240x240)\n");
	printf("Controls: KEY0=Jump/Start | Space/w=Jump | s=Duck | t=Time | b=Beep | q=Quit\n");

	double last_t = now_sec();
	double kb_jump_until = 0.0;
	double kb_duck_until = 0.0;

	while (g_running) {
		double t0 = now_sec();
		float dt = (float)(t0 - last_t);
		last_t = t0;
		if (dt < 0.001f) dt = 0.001f;
		if (dt > 0.050f) dt = 0.050f;

		key0_poll(t0);
		bool key0_edge = g_key0.pressed && !g_key0.prev_pressed;
		bool kb_edge = false;

		int ch;
		while ((ch = term_read_key()) >= 0) {
			if (ch == 'q' || ch == 'Q' || ch == 3) {
				g_running = 0;
			} else if (ch == ' ' || ch == 'w' || ch == 'W') {
				kb_edge = true;
				kb_jump_until = t0 + 0.16;
			} else if (ch == 's' || ch == 'S') {
				kb_duck_until = t0 + 0.22;
			} else if (ch == 't' || ch == 'T') {
				g_game.manual_phase_offset = fmodf(g_game.manual_phase_offset + 1.0f, 4.0f);
			} else if (ch == 'b' || ch == 'B') {
				g_sfx_enabled = !g_sfx_enabled;
				printf("Buzzer SFX: %s\n", g_sfx_enabled ? "ON" : "OFF");
				if (g_sfx_enabled) beep_trigger(t0, 0.025);
			}
		}

		bool jump_edge = key0_edge || kb_edge;
		bool jump_held = g_key0.pressed || (t0 < kb_jump_until);
		bool fast_fall = (t0 < kb_duck_until);

		game_update(dt, t0, jump_edge, jump_held, fast_fall);
		beep_update(t0);
		render_frame();

		if (pwrite(fb_fd, fb_buf, FB_SIZE, 0) < 0 && errno != EINTR) {
			perror("pwrite /dev/fb0");
			break;
		}

		/* Target ~33 FPS (matching ST7789V @ 24MHz SPI refresh) */
		double elapsed = now_sec() - t0;
		if (elapsed < 0.030) {
			usleep((useconds_t)((0.030 - elapsed) * 1e6));
		}
	}

	/* Clean exit: save score, silence buzzer, clear screen, restore terminal & gpio-keys */
	if (g_game.new_best)
		save_highscore(g_game.best_score);
	beep_set(false);
	memset(fb_buf, 0, sizeof(fb_buf));
	if (pwrite(fb_fd, fb_buf, FB_SIZE, 0) < 0) { /* ignore */ }
	close(fb_fd);
	term_restore();
	key0_cleanup();
	printf("VALLEY DINO 3D exited cleanly.\n");
	return 0;
}
