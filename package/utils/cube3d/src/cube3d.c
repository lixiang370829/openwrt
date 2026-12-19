/*
 * Retro Phosphor-Green CRT 3D Attitude Cube for ALIENTEK i.MX6ULL Mini
 * Sensor : MPU6050 6-axis IMU via Linux IIO (/sys/bus/iio/devices/)
 * Display: 240x240 RGB565 ST7789V SPI TFT via /dev/fb0
 *
 * Controls:
 *   m : Toggle rendering mode (VEC glowing wireframe / SOL shaded phosphor)
 *   s : Toggle CRT scanline effect
 *   z : Zero current Roll / Pitch / Yaw to 0.0 deg
 *   r : Reset zero calibration (absolute gravity + Yaw=0)
 *   q / Ctrl+C : Quit cleanly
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

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Retro P31 Phosphor-Green CRT Palette */
#define COL_CRT_BG      rgb565(2, 11, 5)
#define COL_CRT_SCAN    rgb565(1, 6, 3)
#define COL_GRID        rgb565(9, 38, 18)
#define COL_BACK_EDGE   rgb565(16, 74, 34)
#define COL_GLOW_OUTER  rgb565(12, 92, 40)
#define COL_PHOS_MID    rgb565(28, 175, 76)
#define COL_PHOS_BRIGHT rgb565(46, 255, 112)
#define COL_PHOS_HOT    rgb565(184, 255, 206)
#define COL_PHOS_WHITE  rgb565(236, 255, 242)
#define COL_AXIS_X      rgb565(120, 255, 160)
#define COL_AXIS_Y      rgb565(46, 255, 112)
#define COL_AXIS_Z      rgb565(20, 210, 140)
#define COL_HUD_BG      rgb565(3, 18, 8)

static uint16_t fb_buf[WIDTH * HEIGHT];
static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* ---------------- Compact 5x7 Font ---------------- */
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
	{'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
	{':', {0x00, 0x36, 0x36, 0x00, 0x00}},
	{'*', {0x06, 0x09, 0x09, 0x06, 0x00}},
	{'[', {0x00, 0x7F, 0x41, 0x41, 0x00}},
	{']', {0x00, 0x41, 0x41, 0x7F, 0x00}},
	{'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}},
	{'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
	{'C', {0x3E, 0x41, 0x41, 0x41, 0x22}},
	{'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
	{'E', {0x7F, 0x49, 0x49, 0x49, 0x41}},
	{'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
	{'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}},
	{'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
	{'I', {0x00, 0x41, 0x7F, 0x41, 0x00}},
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

/* ---------------- 2D / Raster Primitives ---------------- */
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

static void draw_dashed_line(int x0, int y0, int x1, int y1, uint16_t col)
{
	int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
	int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
	int err = dx + dy;
	int step = 0;
	while (1) {
		if ((step++ & 3) < 2)
			put_px(x0, y0, col);
		if (x0 == x1 && y0 == y1) break;
		int e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

/* Phosphor CRT glowing vector beam (dim outer halo + bright core) */
static void draw_glow_line(int x0, int y0, int x1, int y1,
			   uint16_t halo, uint16_t core)
{
	draw_line(x0 - 1, y0, x1 - 1, y1, halo);
	draw_line(x0 + 1, y0, x1 + 1, y1, halo);
	draw_line(x0, y0 - 1, x1, y1 - 1, halo);
	draw_line(x0, y0 + 1, x1, y1 + 1, halo);
	draw_line(x0, y0, x1, y1, core);
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
	int r2 = r * r;
	for (int dy = -r; dy <= r; dy++) {
		int y = cy + dy;
		if ((unsigned)y >= HEIGHT) continue;
		int dx_max = (int)sqrt((double)(r2 - dy * dy));
		int x0 = cx - dx_max, x1 = cx + dx_max;
		if (x0 < 0) x0 = 0;
		if (x1 >= WIDTH) x1 = WIDTH - 1;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = x0; x <= x1; x++)
			row[x] = col;
	}
}

static void draw_circle_dotted(int cx, int cy, int r, uint16_t col)
{
	for (int deg = 0; deg < 360; deg += 6) {
		double rad = deg * M_PI / 180.0;
		put_px(cx + (int)lround(cos(rad) * r),
		       cy + (int)lround(sin(rad) * r), col);
	}
}

/* Scanline triangle fill for optional shaded phosphor solid mode */
static void fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t col)
{
	if (y0 > y1) { int t; t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }
	if (y1 > y2) { int t; t = y1; y1 = y2; y2 = t; t = x1; x1 = x2; x2 = t; }
	if (y0 > y1) { int t; t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }

	int total_h = y2 - y0;
	if (total_h == 0) return;

	for (int y = y0; y <= y2; y++) {
		if ((unsigned)y >= HEIGHT) continue;
		bool second_half = (y > y1) || (y1 == y0);
		int seg_h = second_half ? (y2 - y1) : (y1 - y0);
		if (seg_h == 0) continue;

		double alpha = (double)(y - y0) / total_h;
		double beta  = (double)(y - (second_half ? y1 : y0)) / seg_h;

		int ax = x0 + (int)lround((x2 - x0) * alpha);
		int bx = second_half
			 ? x1 + (int)lround((x2 - x1) * beta)
			 : x0 + (int)lround((x1 - x0) * beta);
		if (ax > bx) { int t = ax; ax = bx; bx = t; }
		if (ax < 0) ax = 0;
		if (bx >= WIDTH) bx = WIDTH - 1;

		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = ax; x <= bx; x++)
			row[x] = col;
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
	int adv = 6 * scale;
	while (*s) {
		draw_char(x, y, *s++, scale, col);
		x += adv;
	}
}

/* ---------------- MPU6050 IIO Driver ---------------- */
struct mpu_iio {
	char dir[300];
	int fd_ax, fd_ay, fd_az;
	int fd_gx, fd_gy, fd_gz;
	double accel_scale;
	double gyro_scale;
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
	if (read_file_str(path, buf, sizeof(buf)) < 0) return 0.0;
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

	m->fd_ax = open_iio_attr(m->dir, "in_accel_x_raw");
	m->fd_ay = open_iio_attr(m->dir, "in_accel_y_raw");
	m->fd_az = open_iio_attr(m->dir, "in_accel_z_raw");
	m->fd_gx = open_iio_attr(m->dir, "in_anglvel_x_raw");
	m->fd_gy = open_iio_attr(m->dir, "in_anglvel_y_raw");
	m->fd_gz = open_iio_attr(m->dir, "in_anglvel_z_raw");

	if (m->fd_ax < 0 || m->fd_ay < 0 || m->fd_az < 0 ||
	    m->fd_gx < 0 || m->fd_gy < 0 || m->fd_gz < 0)
		return -1;
	return 0;
}

static void mpu_close(struct mpu_iio *m)
{
	int fds[] = {m->fd_ax, m->fd_ay, m->fd_az, m->fd_gx, m->fd_gy, m->fd_gz};
	for (size_t i = 0; i < 6; i++) {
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

	double r2d = 180.0 / M_PI;
	*gx_dps = rgx * m->gyro_scale * r2d;
	*gy_dps = rgy * m->gyro_scale * r2d;
	*gz_dps = rgz * m->gyro_scale * r2d;
	return 0;
}

/* ---------------- 3D Cube Geometry & Projection ---------------- */
struct vec3 { double x, y, z; };

static const struct vec3 CUBE_VERTS[8] = {
	{-1.0, -1.0, -1.0}, { 1.0, -1.0, -1.0},
	{ 1.0,  1.0, -1.0}, {-1.0,  1.0, -1.0},
	{-1.0, -1.0,  1.0}, { 1.0, -1.0,  1.0},
	{ 1.0,  1.0,  1.0}, {-1.0,  1.0,  1.0},
};

static const int CUBE_FACES[6][4] = {
	{4, 5, 6, 7}, /* +Z front */
	{1, 0, 3, 2}, /* -Z back  */
	{5, 1, 2, 6}, /* +X right */
	{0, 4, 7, 3}, /* -X left  */
	{7, 6, 2, 3}, /* +Y top   */
	{0, 1, 5, 4}, /* -Y bot   */
};

static const int CUBE_EDGES[12][2] = {
	{0,1}, {1,2}, {2,3}, {3,0},
	{4,5}, {5,6}, {6,7}, {7,4},
	{0,4}, {1,5}, {2,6}, {3,7},
};

/* Which two faces share each edge */
static const int EDGE_FACES[12][2] = {
	{1, 5}, {1, 2}, {1, 4}, {1, 3},
	{0, 5}, {0, 2}, {0, 4}, {0, 3},
	{3, 5}, {2, 5}, {2, 4}, {3, 4},
};

static struct vec3 rotate_rpy(struct vec3 v, double roll_deg, double pitch_deg, double yaw_deg)
{
	double rx = roll_deg  * M_PI / 180.0;
	double ry = pitch_deg * M_PI / 180.0;
	double rz = yaw_deg   * M_PI / 180.0;

	/* Rotate X (Roll) */
	double cx = cos(rx), sx = sin(rx);
	double y1 = v.y * cx - v.z * sx;
	double z1 = v.y * sx + v.z * cx;
	double x1 = v.x;

	/* Rotate Y (Pitch) */
	double cy = cos(ry), sy = sin(ry);
	double x2 =  x1 * cy + z1 * sy;
	double z2 = -x1 * sy + z1 * cy;
	double y2 =  y1;

	/* Rotate Z (Yaw) */
	double cz = cos(rz), sz = sin(rz);
	struct vec3 out;
	out.x = x2 * cz - y2 * sz;
	out.y = x2 * sz + y2 * cz;
	out.z = z2;
	return out;
}

static void project_pt(struct vec3 v, int *sx, int *sy)
{
	const double focal = 175.0;
	const double cam_z = 4.2;
	double z = cam_z - v.z; /* +Z toward viewer */
	if (z < 0.8) z = 0.8;
	*sx = 120 + (int)lround((v.x * focal) / z);
	*sy = 114 - (int)lround((v.y * focal) / z);
}

static void draw_crt_backdrop(bool scanlines)
{
	for (int y = 0; y < HEIGHT; y++) {
		uint16_t row_col = (scanlines && (y & 1)) ? COL_CRT_SCAN : COL_CRT_BG;
		uint16_t *row = &fb_buf[y * WIDTH];
		for (int x = 0; x < WIDTH; x++)
			row[x] = row_col;
	}

	/* Oscilloscope graticule crosshairs + radar ring */
	for (int x = 16; x < WIDTH - 16; x += 6)
		put_px(x, 114, COL_GRID);
	for (int y = 26; y < 202; y += 6)
		put_px(120, y, COL_GRID);
	draw_circle_dotted(120, 114, 82, COL_GRID);

	/* CRT corner L-brackets */
	fill_rect(6, 22, 12, 1, COL_PHOS_MID);
	fill_rect(6, 22, 1, 12, COL_PHOS_MID);
	fill_rect(WIDTH - 18, 22, 12, 1, COL_PHOS_MID);
	fill_rect(WIDTH - 7, 22, 1, 12, COL_PHOS_MID);
	fill_rect(6, 204, 12, 1, COL_PHOS_MID);
	fill_rect(6, 193, 1, 12, COL_PHOS_MID);
	fill_rect(WIDTH - 18, 204, 12, 1, COL_PHOS_MID);
	fill_rect(WIDTH - 7, 193, 1, 12, COL_PHOS_MID);
}

static void render_scene(double roll, double pitch, double yaw,
			 bool solid_mode, bool scanlines, int fps)
{
	draw_crt_backdrop(scanlines);

	/* Top HUD bar (y=0..18) */
	fill_rect(0, 0, WIDTH, 18, COL_HUD_BG);
	fill_rect(0, 18, WIDTH, 1, COL_GRID);
	draw_text(8, 6, "CRT ATTITUDE-3D", 1, COL_PHOS_BRIGHT);

	char hbuf[20];
	snprintf(hbuf, sizeof(hbuf), "[%s %02d]", solid_mode ? "SOL" : "VEC", fps);
	draw_text(178, 6, hbuf, 1, COL_PHOS_MID);

	/* Transform 8 cube vertices */
	struct vec3 rv[8];
	int sx[8], sy[8];
	for (int i = 0; i < 8; i++) {
		rv[i] = rotate_rpy(CUBE_VERTS[i], roll, pitch, yaw);
		project_pt(rv[i], &sx[i], &sy[i]);
	}

	/* Compute face visibility & depth */
	bool face_front[6];
	double face_z[6];
	double face_light[6];
	int order[6] = {0, 1, 2, 3, 4, 5};

	for (int f = 0; f < 6; f++) {
		struct vec3 a = rv[CUBE_FACES[f][0]];
		struct vec3 b = rv[CUBE_FACES[f][1]];
		struct vec3 c = rv[CUBE_FACES[f][2]];
		struct vec3 d = rv[CUBE_FACES[f][3]];

		/* Edge vectors for normal (right-handed, +Z toward viewer) */
		double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
		double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
		double nx = uy * vz - uz * vy;
		double ny = uz * vx - ux * vz;
		double nz = ux * vy - uy * vx;
		double nlen = sqrt(nx * nx + ny * ny + nz * nz);
		if (nlen > 1e-6) { nx /= nlen; ny /= nlen; nz /= nlen; }

		/* View vector from face center to camera (0, 0, 4.2) */
		double cx = 0.25 * (a.x + b.x + c.x + d.x);
		double cy = 0.25 * (a.y + b.y + c.y + d.y);
		double cz = 0.25 * (a.z + b.z + c.z + d.z);
		double dot_view = nx * (-cx) + ny * (-cy) + nz * (4.2 - cz);

		face_front[f] = (dot_view > 0.0);
		face_z[f] = cz;

		/* Directional light from upper-left-front */
		double lx = -0.35, ly = 0.55, lz = 0.76;
		double diff = nx * lx + ny * ly + nz * lz;
		if (diff < 0.0) diff = 0.0;
		face_light[f] = diff;
	}

	/* Painter's sort (back to front) */
	for (int i = 0; i < 6; i++) {
		for (int j = i + 1; j < 6; j++) {
			if (face_z[order[j]] < face_z[order[i]]) {
				int tmp = order[i];
				order[i] = order[j];
				order[j] = tmp;
			}
		}
	}

	if (solid_mode) {
		/* Shaded retro phosphor solid faces */
		for (int k = 0; k < 6; k++) {
			int f = order[k];
			if (!face_front[f]) continue;
			int i0 = CUBE_FACES[f][0];
			int i1 = CUBE_FACES[f][1];
			int i2 = CUBE_FACES[f][2];
			int i3 = CUBE_FACES[f][3];

			double l = 0.14 + 0.55 * face_light[f];
			uint8_t r = (uint8_t)(l * 24.0);
			uint8_t g = (uint8_t)(l * 210.0);
			uint8_t b = (uint8_t)(l * 78.0);
			uint16_t fcol = rgb565(r, g, b);

			fill_triangle(sx[i0], sy[i0], sx[i1], sy[i1], sx[i2], sy[i2], fcol);
			fill_triangle(sx[i0], sy[i0], sx[i2], sy[i2], sx[i3], sy[i3], fcol);
		}
	} else {
		/* Vector mode: draw hidden back edges first as dim dashed green */
		for (int e = 0; e < 12; e++) {
			bool vis = face_front[EDGE_FACES[e][0]] || face_front[EDGE_FACES[e][1]];
			if (!vis) {
				int a = CUBE_EDGES[e][0], b = CUBE_EDGES[e][1];
				draw_dashed_line(sx[a], sy[a], sx[b], sy[b], COL_BACK_EDGE);
			}
		}
	}

	/* Draw 3D XYZ axis triad inside/through the cube */
	struct vec3 axes[3] = {{1.42, 0, 0}, {0, 1.42, 0}, {0, 0, 1.42}};
	const char *albl[3] = {"X", "Y", "Z"};
	uint16_t acol[3] = {COL_AXIS_X, COL_AXIS_Y, COL_AXIS_Z};
	int ox, oy;
	project_pt((struct vec3){0, 0, 0}, &ox, &oy);
	for (int a = 0; a < 3; a++) {
		struct vec3 p = rotate_rpy(axes[a], roll, pitch, yaw);
		int px, py;
		project_pt(p, &px, &py);
		draw_line(ox, oy, px, py, acol[a]);
		draw_text(px + 3, py - 3, albl[a], 1, COL_PHOS_HOT);
	}

	/* Draw visible front edges with glowing phosphor beam */
	for (int e = 0; e < 12; e++) {
		bool vis = face_front[EDGE_FACES[e][0]] || face_front[EDGE_FACES[e][1]];
		if (vis) {
			int a = CUBE_EDGES[e][0], b = CUBE_EDGES[e][1];
			draw_glow_line(sx[a], sy[a], sx[b], sy[b],
				       COL_GLOW_OUTER, COL_PHOS_BRIGHT);
		}
	}

	/* Bright phosphor bloom dots on front vertices */
	for (int i = 0; i < 8; i++) {
		if (rv[i].z > -0.3) {
			fill_circle(sx[i], sy[i], 2, COL_PHOS_HOT);
			put_px(sx[i], sy[i], COL_PHOS_WHITE);
		}
	}

	/* Apply subtle scanline darkening over solid faces too */
	if (scanlines && solid_mode) {
		for (int y = 21; y < 206; y += 2) {
			uint16_t *row = &fb_buf[y * WIDTH];
			for (int x = 8; x < WIDTH - 8; x++) {
				/* Halve RGB565 brightness cleanly */
				row[x] = (row[x] >> 1) & 0x7BEF;
			}
		}
	}

	/* Bottom Telemetry Bar (y=210..239) */
	fill_rect(0, 210, WIDTH, 1, COL_GRID);
	fill_rect(0, 211, WIDTH, 29, COL_HUD_BG);

	char rstr[16], pstr[16], ystr[16];
	snprintf(rstr, sizeof(rstr), "R:%+5.1f*", roll);
	snprintf(pstr, sizeof(pstr), "P:%+5.1f*", pitch);
	snprintf(ystr, sizeof(ystr), "Y:%+5.1f*", yaw);

	draw_text(8,   221, rstr, 1, COL_PHOS_BRIGHT);
	draw_text(88,  221, pstr, 1, COL_PHOS_BRIGHT);
	draw_text(168, 221, ystr, 1, COL_PHOS_MID);
}

/* ---------------- Terminal & Timing Helpers ---------------- */
static double now_sec(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static double wrap_deg(double a)
{
	while (a > 180.0) a -= 360.0;
	while (a < -180.0) a += 360.0;
	return a;
}

static double clamp_d(double v, double lo, double hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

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

int main(void)
{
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

	int cfd = open("/sys/class/graphics/fbcon/cursor_blink", O_WRONLY);
	if (cfd >= 0) {
		(void)write(cfd, "0\n", 2);
		close(cfd);
	}

	printf("Retro CRT 3D Attitude Cube started (%s -> /dev/fb0)\n", mpu.dir);
	printf("Keys: [m] Wireframe/Solid | [s] Scanlines | [z] Zero | [r] Reset | [q] Quit\n");

	/* Warm-up & 3-axis gyro bias calibration */
	double ax, ay, az, gx, gy, gz;
	for (int i = 0; i < 3; i++) {
		mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz);
		usleep(25000);
	}

	double gx_b = 0.0, gy_b = 0.0, gz_b = 0.0;
	double r_sum = 0.0, p_sum = 0.0;
	const int cal_n = 20;
	for (int i = 0; i < cal_n; i++) {
		if (mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz) == 0) {
			gx_b += gx; gy_b += gy; gz_b += gz;
			r_sum += atan2(ay, az) * 180.0 / M_PI;
			p_sum += atan2(-ax, sqrt(ay * ay + az * az)) * 180.0 / M_PI;
		}
		usleep(12000);
	}
	gx_b /= cal_n;
	gy_b /= cal_n;
	gz_b /= cal_n;

	double roll  = r_sum / cal_n;
	double pitch = p_sum / cal_n;
	double yaw   = 0.0;
	double z_roll = 0.0, z_pitch = 0.0, z_yaw = 0.0;

	bool solid_mode = false;
	bool scanlines  = true;

	tty_enable_raw();

	double t_prev = now_sec();
	double fps_t0 = t_prev;
	int fps_frames = 0, fps_disp = 30;

	while (g_running) {
		double t_now = now_sec();
		double dt = t_now - t_prev;
		t_prev = t_now;
		if (dt <= 0.0 || dt > 0.2) dt = 0.033;

		if (mpu_read_imu(&mpu, &ax, &ay, &az, &gx, &gy, &gz) == 0) {
			double acc_r = atan2(ay, az) * 180.0 / M_PI;
			double acc_p = atan2(-ax, sqrt(ay * ay + az * az)) * 180.0 / M_PI;

			double pr = roll  + (gx - gx_b) * dt;
			double pp = pitch + (gy - gy_b) * dt;
			roll  = wrap_deg(pr + 0.12 * wrap_deg(acc_r - pr));
			pitch = clamp_d(pp + 0.12 * (acc_p - pp), -89.0, 89.0);

			/* Yaw integration with small deadzone to prevent drift at rest */
			double dz = gz - gz_b;
			if (fabs(dz) > 0.8)
				yaw = wrap_deg(yaw + dz * dt);
		}

		int key = poll_key();
		if (key == 'q' || key == 'Q') {
			break;
		} else if (key == 'm' || key == 'M') {
			solid_mode = !solid_mode;
		} else if (key == 's' || key == 'S') {
			scanlines = !scanlines;
		} else if (key == 'z' || key == 'Z') {
			z_roll = roll; z_pitch = pitch; z_yaw = yaw;
		} else if (key == 'r' || key == 'R') {
			z_roll = 0.0; z_pitch = 0.0; z_yaw = 0.0; yaw = 0.0;
		}

		double d_roll  = wrap_deg(roll - z_roll);
		double d_pitch = clamp_d(pitch - z_pitch, -89.0, 89.0);
		double d_yaw   = wrap_deg(yaw - z_yaw);

		render_scene(d_roll, d_pitch, d_yaw, solid_mode, scanlines, fps_disp);
		if (pwrite(fbfd, fb_buf, FB_SIZE, 0) < 0)
			perror("pwrite /dev/fb0");

		fps_frames++;
		if (t_now - fps_t0 >= 1.0) {
			fps_disp = (int)lround(fps_frames / (t_now - fps_t0));
			fps_frames = 0;
			fps_t0 = t_now;
		}

		double elapsed = now_sec() - t_now;
		if (elapsed < 0.032)
			usleep((useconds_t)((0.032 - elapsed) * 1e6));
	}

	tty_restore();
	fill_rect(0, 0, WIDTH, HEIGHT, COL_CRT_BG);
	(void)pwrite(fbfd, fb_buf, FB_SIZE, 0);
	close(fbfd);
	mpu_close(&mpu);
	printf("\nCRT 3D Attitude Cube exited.\n");
	return 0;
}
