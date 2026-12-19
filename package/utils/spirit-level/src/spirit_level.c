/*
 * Real-time Digital Spirit Level for ALIENTEK i.MX6ULL Mini (OpenWrt)
 * Sensor : MPU6050 via Linux IIO (/sys/bus/iio/devices/)
 * Display: 240x240 RGB565 ST7789V SPI TFT via /dev/fb0
 *
 * Controls (while running in terminal):
 *   z : Set current orientation as 0.0 deg reference (zero calibration)
 *   r : Reset zero calibration back to absolute gravity
 *   q : Quit cleanly (or Ctrl+C)
 * CLI options:
 *   -z : Auto-zero to current orientation at startup
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define WIDTH   240
#define HEIGHT  240
#define FB_SIZE (WIDTH * HEIGHT * 2)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* RGB565 helper (little-endian ARMv7) */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Color palette (dark instrument theme) */
#define COL_BG          rgb565(10, 15, 26)
#define COL_BAR_BG      rgb565(18, 28, 46)
#define COL_DIAL_BG     rgb565(14, 22, 38)
#define COL_TUBE_BG     rgb565(16, 26, 44)
#define COL_BORDER      rgb565(52, 74, 108)
#define COL_GRID        rgb565(36, 52, 78)
#define COL_TEXT        rgb565(232, 240, 250)
#define COL_MUTED       rgb565(132, 154, 184)
#define COL_CYAN        rgb565(72, 214, 255)
#define COL_GREEN       rgb565(38, 232, 128)
#define COL_GREEN_DIM   rgb565(20, 118, 66)
#define COL_GREEN_HI    rgb565(180, 255, 212)
#define COL_AMBER       rgb565(255, 192, 42)
#define COL_AMBER_DIM   rgb565(140, 96, 16)
#define COL_AMBER_HI    rgb565(255, 238, 170)
#define COL_RED         rgb565(255, 86, 82)
#define COL_RED_DIM     rgb565(136, 36, 36)
#define COL_RED_HI      rgb565(255, 196, 192)
#define COL_WHITE       rgb565(255, 255, 255)

static uint16_t fb_buf[WIDTH * HEIGHT];
static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* ---------------- Compact 5x7 Bitmap Font ---------------- */
struct glyph5x7 {
	char ch;
	uint8_t cols[5]; /* bit 0 = top row, bit 6 = bottom row */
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
	{'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
	{':', {0x00, 0x36, 0x36, 0x00, 0x00}},
	{'*', {0x06, 0x09, 0x09, 0x06, 0x00}}, /* degree symbol */
	{'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}},
	{'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
	{'C', {0x3E, 0x41, 0x41, 0x41, 0x22}},
	{'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
	{'E', {0x7F, 0x49, 0x49, 0x49, 0x41}},
	{'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
	{'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}},
	{'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
	{'I', {0x00, 0x41, 0x7F, 0x41, 0x00}},
	{'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
	{'L', {0x7F, 0x40, 0x40, 0x40, 0x40}},
	{'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F}},
	{'N', {0x7F, 0x04, 0x08, 0x10, 0x7F}},
	{'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
	{'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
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

static inline void put_px(int x, int y, uint16_t col)
{
	if ((unsigned)x < WIDTH && (unsigned)y < HEIGHT)
		fb_buf[y * WIDTH + x] = col;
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

static void draw_rect(int x, int y, int w, int h, uint16_t col)
{
	fill_rect(x, y, w, 1, col);
	fill_rect(x, y + h - 1, w, 1, col);
	fill_rect(x, y, 1, h, col);
	fill_rect(x + w - 1, y, 1, h, col);
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
	int r2 = r * r;
	for (int dy = -r; dy <= r; dy++) {
		int y = cy + dy;
		if ((unsigned)y >= HEIGHT) continue;
		int dx_max = (int)sqrt((double)(r2 - dy * dy));
		int x0 = cx - dx_max;
		int x1 = cx + dx_max;
		if (x0 < 0) x0 = 0;
		if (x1 >= WIDTH) x1 = WIDTH - 1;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = x0; x <= x1; x++)
			row[x] = col;
	}
}

static void draw_circle(int cx, int cy, int r, uint16_t col)
{
	int x = r, y = 0, err = 1 - r;
	while (x >= y) {
		put_px(cx + x, cy + y, col);
		put_px(cx + y, cy + x, col);
		put_px(cx - y, cy + x, col);
		put_px(cx - x, cy + y, col);
		put_px(cx - x, cy - y, col);
		put_px(cx - y, cy - x, col);
		put_px(cx + y, cy - x, col);
		put_px(cx + x, cy - y, col);
		y++;
		if (err < 0)
			err += 2 * y + 1;
		else {
			x--;
			err += 2 * (y - x) + 1;
		}
	}
}

static void draw_char(int x, int y, char c, int scale, uint16_t col)
{
	if (c >= 'a' && c <= 'z')
		c = (char)(c - 'a' + 'A');

	const uint8_t *cols = NULL;
	for (size_t i = 0; i < sizeof(FONT5X7) / sizeof(FONT5X7[0]); i++) {
		if (FONT5X7[i].ch == c) {
			cols = FONT5X7[i].cols;
			break;
		}
	}
	if (!cols) return;

	for (int col_i = 0; col_i < 5; col_i++) {
		uint8_t bits = cols[col_i];
		for (int row_i = 0; row_i < 7; row_i++) {
			if (bits & (1u << row_i))
				fill_rect(x + col_i * scale, y + row_i * scale, scale, scale, col);
		}
	}
}

static void draw_text(int x, int y, const char *s, int scale, uint16_t col)
{
	int advance = 6 * scale;
	while (*s) {
		draw_char(x, y, *s++, scale, col);
		x += advance;
	}
}

/* ---------------- MPU6050 IIO Driver Access ---------------- */
struct mpu_iio {
	char dir[300];
	int fd_ax, fd_ay, fd_az;
	int fd_gx, fd_gy, fd_gz;
	int fd_temp;
	double accel_scale;
	double gyro_scale;
	double temp_scale;
	double temp_offset;
};

static int read_file_str(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t n = read(fd, buf, len - 1);
	close(fd);
	if (n <= 0) return -1;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return 0;
}

static double read_file_double(const char *dir, const char *name)
{
	char path[384], buf[64];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (read_file_str(path, buf, sizeof(buf)) < 0)
		return 0.0;
	return strtod(buf, NULL);
}

static int open_iio_attr(const char *dir, const char *name)
{
	char path[384];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	return open(path, O_RDONLY);
}

static int read_fd_int(int fd, int *out)
{
	char buf[32];
	ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
	if (n <= 0) return -1;
	buf[n] = '\0';
	*out = (int)strtol(buf, NULL, 10);
	return 0;
}

static int mpu_open(struct mpu_iio *m)
{
	memset(m, 0, sizeof(*m));
	m->fd_ax = m->fd_ay = m->fd_az = -1;
	m->fd_gx = m->fd_gy = m->fd_gz = -1;
	m->fd_temp = -1;

	DIR *d = opendir("/sys/bus/iio/devices");
	if (!d) return -1;

	struct dirent *ent;
	bool found = false;
	while ((ent = readdir(d)) != NULL) {
		if (strncmp(ent->d_name, "iio:device", 10) != 0)
			continue;
		char name_path[300], name[64];
		snprintf(name_path, sizeof(name_path), "/sys/bus/iio/devices/%s/name", ent->d_name);
		if (read_file_str(name_path, name, sizeof(name)) == 0) {
			if (strstr(name, "mpu6050") || strstr(name, "mpu6500") ||
			    strstr(name, "mpu9150") || strstr(name, "mpu9250") ||
			    strstr(name, "icm206")) {
				snprintf(m->dir, sizeof(m->dir), "/sys/bus/iio/devices/%s", ent->d_name);
				found = true;
				break;
			}
		}
	}
	closedir(d);
	if (!found) return -1;

	m->accel_scale = read_file_double(m->dir, "in_accel_scale");
	m->gyro_scale  = read_file_double(m->dir, "in_anglvel_scale");
	m->temp_scale  = read_file_double(m->dir, "in_temp_scale");
	m->temp_offset = read_file_double(m->dir, "in_temp_offset");

	m->fd_ax   = open_iio_attr(m->dir, "in_accel_x_raw");
	m->fd_ay   = open_iio_attr(m->dir, "in_accel_y_raw");
	m->fd_az   = open_iio_attr(m->dir, "in_accel_z_raw");
	m->fd_gx   = open_iio_attr(m->dir, "in_anglvel_x_raw");
	m->fd_gy   = open_iio_attr(m->dir, "in_anglvel_y_raw");
	m->fd_gz   = open_iio_attr(m->dir, "in_anglvel_z_raw");
	m->fd_temp = open_iio_attr(m->dir, "in_temp_raw");

	if (m->fd_ax < 0 || m->fd_ay < 0 || m->fd_az < 0 ||
	    m->fd_gx < 0 || m->fd_gy < 0 || m->fd_gz < 0)
		return -1;

	return 0;
}

static void mpu_close(struct mpu_iio *m)
{
	int fds[] = {m->fd_ax, m->fd_ay, m->fd_az, m->fd_gx, m->fd_gy, m->fd_gz, m->fd_temp};
	for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
		if (fds[i] >= 0) close(fds[i]);
	}
}

static int mpu_read_imu(struct mpu_iio *m,
			double *ax, double *ay, double *az,
			double *gx_dps, double *gy_dps, double *gz_dps)
{
	int rax, ray, raz, rgx, rgy, rgz;
	if (read_fd_int(m->fd_ax, &rax) < 0 ||
	    read_fd_int(m->fd_ay, &ray) < 0 ||
	    read_fd_int(m->fd_az, &raz) < 0 ||
	    read_fd_int(m->fd_gx, &rgx) < 0 ||
	    read_fd_int(m->fd_gy, &rgy) < 0 ||
	    read_fd_int(m->fd_gz, &rgz) < 0)
		return -1;

	*ax = rax * m->accel_scale;
	*ay = ray * m->accel_scale;
	*az = raz * m->accel_scale;

	double rad2deg = 180.0 / M_PI;
	*gx_dps = rgx * m->gyro_scale * rad2deg;
	*gy_dps = rgy * m->gyro_scale * rad2deg;
	*gz_dps = rgz * m->gyro_scale * rad2deg;
	return 0;
}

static double mpu_read_temp(struct mpu_iio *m)
{
	int r = 0;
	if (m->fd_temp < 0 || read_fd_int(m->fd_temp, &r) < 0)
		return 0.0;
	return (r + m->temp_offset) * m->temp_scale / 1000.0;
}

static double now_sec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static double clamp_d(double v, double lo, double hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static double wrap_deg(double a)
{
	while (a > 180.0) a -= 360.0;
	while (a < -180.0) a += 360.0;
	return a;
}

/* ---------------- Spirit Level Renderer ---------------- */
static void render_frame(double roll_deg, double pitch_deg, double temp_c, bool zeroed)
{
	const double max_tilt = 45.0;
	double total_tilt = sqrt(roll_deg * roll_deg + pitch_deg * pitch_deg);
	bool is_level = (fabs(roll_deg) < 1.5 && fabs(pitch_deg) < 1.5);
	bool is_close = (total_tilt < 8.0);

	uint16_t main_col = is_level ? COL_GREEN : (is_close ? COL_AMBER : COL_RED);
	uint16_t dim_col  = is_level ? COL_GREEN_DIM : (is_close ? COL_AMBER_DIM : COL_RED_DIM);
	uint16_t hi_col   = is_level ? COL_GREEN_HI : (is_close ? COL_AMBER_HI : COL_RED_HI);

	/* 1. Clear background */
	fill_rect(0, 0, WIDTH, HEIGHT, COL_BG);

	/* 2. Top status bar (y = 0..23) */
	fill_rect(0, 0, WIDTH, 23, COL_BAR_BG);
	fill_rect(0, 23, WIDTH, 1, COL_BORDER);
	draw_text(8, 8, zeroed ? "LEVEL [ZERO]" : "SPIRIT LEVEL", 1, COL_TEXT);

	char tbuf[16];
	snprintf(tbuf, sizeof(tbuf), "%4.1f*C", temp_c);
	draw_text(192, 8, tbuf, 1, COL_CYAN);

	/* 3. Main 2D Bullseye Dial (cx = 96, cy = 98, R = 64) */
	const int cx = 96, cy = 98, R = 64;
	fill_circle(cx, cy, R, COL_DIAL_BG);

	/* Crosshair & concentric degree rings (15, 30, 45 deg) */
	fill_rect(cx - R + 2, cy, 2 * R - 4, 1, COL_GRID);
	fill_rect(cx, cy - R + 2, 1, 2 * R - 4, COL_GRID);
	draw_circle(cx, cy, 42, COL_GRID);
	draw_circle(cx, cy, 22, COL_GRID);

	/* Outer bezel (highlights green when level) */
	draw_circle(cx, cy, R, is_level ? COL_GREEN : COL_BORDER);
	draw_circle(cx, cy, R - 1, is_level ? COL_GREEN_DIM : COL_GRID);

	/* Compute bubble position inside circular rim */
	const int bub_r = 14;
	const double max_travel = (double)(R - bub_r - 3);
	double nx = roll_deg / max_tilt;
	double ny = pitch_deg / max_tilt;
	double mag = sqrt(nx * nx + ny * ny);
	if (mag > 1.0) {
		nx /= mag;
		ny /= mag;
	}
	int bx = cx + (int)lround(nx * max_travel);
	int by = cy + (int)lround(ny * max_travel);

	/* Draw glowing 3D-shaded spirit bubble */
	fill_circle(bx, by, bub_r, dim_col);
	fill_circle(bx, by, bub_r - 2, main_col);
	fill_circle(bx - 4, by - 4, 4, hi_col);
	put_px(bx - 5, by - 5, COL_WHITE);

	/* Center target ring drawn OVER bubble so alignment is crystal clear */
	draw_circle(cx, cy, bub_r + 2, is_level ? COL_GREEN_HI : COL_TEXT);
	/* Tiny center crosshair pips */
	fill_rect(cx - 3, cy, 7, 1, COL_WHITE);
	fill_rect(cx, cy - 3, 1, 7, COL_WHITE);

	/* 4. Right Vertical Pitch (Y) Tubular Level (x=186..210, y=34..162) */
	const int vt_x = 186, vt_y = 34, vt_w = 24, vt_h = 128;
	fill_rect(vt_x, vt_y, vt_w, vt_h, COL_TUBE_BG);
	draw_rect(vt_x, vt_y, vt_w, vt_h, COL_BORDER);
	/* Center alignment marks */
	int vt_mid = vt_y + vt_h / 2;
	fill_rect(vt_x - 3, vt_mid - 10, 3, 1, COL_MUTED);
	fill_rect(vt_x - 3, vt_mid + 10, 3, 1, COL_MUTED);
	fill_rect(vt_x + vt_w, vt_mid - 10, 3, 1, COL_MUTED);
	fill_rect(vt_x + vt_w, vt_mid + 10, 3, 1, COL_MUTED);

	double vy_norm = clamp_d(pitch_deg / max_tilt, -1.0, 1.0);
	int v_bub_h = 18;
	int v_bub_y = vt_mid + (int)lround(vy_norm * (vt_h / 2 - v_bub_h / 2 - 2)) - v_bub_h / 2;
	uint16_t vy_col = (fabs(pitch_deg) < 1.5) ? COL_GREEN :
			  (fabs(pitch_deg) < 8.0 ? COL_AMBER : COL_RED);
	fill_rect(vt_x + 3, v_bub_y, vt_w - 6, v_bub_h, vy_col);
	fill_rect(vt_x + 5, v_bub_y + 3, 3, v_bub_h - 6, COL_WHITE);
	/* Draw center lines across glass tube */
	fill_rect(vt_x + 1, vt_mid - 10, vt_w - 2, 1, COL_TEXT);
	fill_rect(vt_x + 1, vt_mid + 10, vt_w - 2, 1, COL_TEXT);

	/* 5. Horizontal Roll (X) Tubular Level (x=32..160, y=172..192) */
	const int ht_x = 32, ht_y = 172, ht_w = 128, ht_h = 20;
	fill_rect(ht_x, ht_y, ht_w, ht_h, COL_TUBE_BG);
	draw_rect(ht_x, ht_y, ht_w, ht_h, COL_BORDER);
	int ht_mid = ht_x + ht_w / 2;

	double hx_norm = clamp_d(roll_deg / max_tilt, -1.0, 1.0);
	int h_bub_w = 18;
	int h_bub_x = ht_mid + (int)lround(hx_norm * (ht_w / 2 - h_bub_w / 2 - 2)) - h_bub_w / 2;
	uint16_t hx_col = (fabs(roll_deg) < 1.5) ? COL_GREEN :
			  (fabs(roll_deg) < 8.0 ? COL_AMBER : COL_RED);
	fill_rect(h_bub_x, ht_y + 3, h_bub_w, ht_h - 6, hx_col);
	fill_rect(h_bub_x + 3, ht_y + 5, h_bub_w - 6, 3, COL_WHITE);
	/* Center alignment lines */
	fill_rect(ht_mid - 10, ht_y + 1, 1, ht_h - 2, COL_TEXT);
	fill_rect(ht_mid + 10, ht_y + 1, 1, ht_h - 2, COL_TEXT);

	/* 6. Status badge next to horizontal tube (x=176..226, y=172..192) */
	fill_rect(176, 172, 50, 20, dim_col);
	draw_rect(176, 172, 50, 20, main_col);
	if (is_level) {
		draw_text(186, 179, "LEVEL", 1, COL_WHITE);
	} else {
		char mbuf[12];
		snprintf(mbuf, sizeof(mbuf), "%4.1f*", clamp_d(total_tilt, 0.0, 99.9));
		draw_text(185, 179, mbuf, 1, COL_WHITE);
	}

	/* 7. Bottom Numeric Readout Bar (y=202..239) */
	fill_rect(0, 202, WIDTH, 38, COL_BAR_BG);
	fill_rect(0, 202, WIDTH, 1, COL_BORDER);
	fill_rect(119, 206, 1, 30, COL_GRID);

	char xbuf[16], ybuf[16];
	if (fabs(roll_deg) >= 99.95)
		snprintf(xbuf, sizeof(xbuf), "X:%+4.0f*", roll_deg);
	else
		snprintf(xbuf, sizeof(xbuf), "X:%+5.1f*", roll_deg);

	if (fabs(pitch_deg) >= 99.95)
		snprintf(ybuf, sizeof(ybuf), "Y:%+4.0f*", pitch_deg);
	else
		snprintf(ybuf, sizeof(ybuf), "Y:%+5.1f*", pitch_deg);

	draw_text(10, 214, xbuf, 2, (fabs(roll_deg) < 1.5) ? COL_GREEN : COL_TEXT);
	draw_text(128, 214, ybuf, 2, (fabs(pitch_deg) < 1.5) ? COL_GREEN : COL_TEXT);
}

/* ---------------- Terminal Non-blocking Key Input ---------------- */
static struct termios g_orig_termios;
static bool g_tty_raw = false;

static void tty_enable_raw(void)
{
	if (!isatty(STDIN_FILENO)) return;
	if (tcgetattr(STDIN_FILENO, &g_orig_termios) < 0) return;
	struct termios raw = g_orig_termios;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
		g_tty_raw = true;
}

static void tty_restore(void)
{
	if (g_tty_raw)
		tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
}

static int poll_key(void)
{
	if (!g_tty_raw) return -1;
	fd_set rfds;
	struct timeval tv = {0, 0};
	FD_ZERO(&rfds);
	FD_SET(STDIN_FILENO, &rfds);
	if (select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv) > 0) {
		unsigned char c;
		if (read(STDIN_FILENO, &c, 1) == 1)
			return c;
	}
	return -1;
}

int main(int argc, char **argv)
{
	bool auto_zero = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-z") == 0)
			auto_zero = true;
	}

	signal(SIGINT, handle_signal);
	signal(SIGTERM, handle_signal);

	struct mpu_iio mpu;
	if (mpu_open(&mpu) < 0) {
		fprintf(stderr, "Error: MPU6050 IIO device not found!\n");
		return 1;
	}

	int fbfd = open("/dev/fb0", O_RDWR);
	if (fbfd < 0) {
		perror("open /dev/fb0");
		mpu_close(&mpu);
		return 1;
	}

	/* Disable fbcon blinking cursor if possible */
	int cfd = open("/sys/class/graphics/fbcon/cursor_blink", O_WRONLY);
	if (cfd >= 0) {
		(void)write(cfd, "0\n", 2);
		close(cfd);
	}

	printf("Spirit Level started (%s -> /dev/fb0)\n", mpu.dir);
	printf("Keys: [z] Zero current surface | [r] Reset zero | [q]/Ctrl+C Quit\n");

	/* Warm-up & gyro bias calibration (discard first 3 wake-up samples) */
	double ax, ay, az, gx, gy, gz;
	for (int i = 0; i < 3; i++) {
		mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz);
		usleep(25000);
	}

	double gx_bias = 0.0, gy_bias = 0.0;
	double init_roll_sum = 0.0, init_pitch_sum = 0.0;
	const int cal_n = 16;
	for (int i = 0; i < cal_n; i++) {
		if (mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz) == 0) {
			gx_bias += gx;
			gy_bias += gy;
			init_roll_sum  += atan2(ay, az) * 180.0 / M_PI;
			init_pitch_sum += atan2(-ax, sqrt(ay * ay + az * az)) * 180.0 / M_PI;
		}
		usleep(15000);
	}
	gx_bias /= cal_n;
	gy_bias /= cal_n;

	double roll  = init_roll_sum / cal_n;
	double pitch = init_pitch_sum / cal_n;
	double zero_roll  = auto_zero ? roll : 0.0;
	double zero_pitch = auto_zero ? pitch : 0.0;
	bool zeroed = auto_zero;

	double disp_roll  = roll - zero_roll;
	double disp_pitch = pitch - zero_pitch;
	double temp_c = mpu_read_temp(&mpu);

	tty_enable_raw();

	double t_prev = now_sec();
	int frame_cnt = 0;

	while (g_running) {
		double t_now = now_sec();
		double dt = t_now - t_prev;
		t_prev = t_now;
		if (dt <= 0.0 || dt > 0.2)
			dt = 0.033;

		if (mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz) == 0) {
			double acc_roll  = atan2(ay, az) * 180.0 / M_PI;
			double acc_pitch = atan2(-ax, sqrt(ay * ay + az * az)) * 180.0 / M_PI;

			/* Complementary filter with wrap-safe roll blending */
			double pred_roll  = roll  + (gx - gx_bias) * dt;
			double pred_pitch = pitch + (gy - gy_bias) * dt;
			roll  = wrap_deg(pred_roll + 0.12 * wrap_deg(acc_roll - pred_roll));
			pitch = clamp_d(pred_pitch + 0.12 * (acc_pitch - pred_pitch), -90.0, 90.0);
		}

		if ((frame_cnt++ % 15) == 0)
			temp_c = mpu_read_temp(&mpu);

		/* Handle terminal hotkeys */
		int key = poll_key();
		if (key == 'q' || key == 'Q') {
			break;
		} else if (key == 'z' || key == 'Z') {
			zero_roll = roll;
			zero_pitch = pitch;
			zeroed = true;
			printf("\rZeroed at X=%.1f Y=%.1f          \n", zero_roll, zero_pitch);
		} else if (key == 'r' || key == 'R') {
			zero_roll = 0.0;
			zero_pitch = 0.0;
			zeroed = false;
			printf("\rZero reset (absolute gravity)      \n");
		}

		double rel_roll  = wrap_deg(roll - zero_roll);
		double rel_pitch = clamp_d(pitch - zero_pitch, -90.0, 90.0);

		/* Light oil-damping display smoothing */
		disp_roll  += 0.35 * (rel_roll - disp_roll);
		disp_pitch += 0.35 * (rel_pitch - disp_pitch);

		render_frame(disp_roll, disp_pitch, temp_c, zeroed);
		if (pwrite(fbfd, fb_buf, FB_SIZE, 0) < 0)
			perror("pwrite /dev/fb0");

		/* Target ~25-30 FPS */
		double elapsed = now_sec() - t_now;
		if (elapsed < 0.033)
			usleep((useconds_t)((0.033 - elapsed) * 1e6));
	}

	tty_restore();
	/* Clear screen nicely on exit */
	fill_rect(0, 0, WIDTH, HEIGHT, COL_BG);
	(void)pwrite(fbfd, fb_buf, FB_SIZE, 0);
	close(fbfd);
	mpu_close(&mpu);
	printf("\nSpirit Level exited.\n");
	return 0;
}
