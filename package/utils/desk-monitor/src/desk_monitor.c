/*
 * Braun / Dieter Rams Style Desktop System Monitor for ALIENTEK i.MX6ULL Mini
 * Display: 240x240 RGB565 ST7789V SPI TFT via /dev/fb0
 * Sensor : MPU6050 via Linux IIO (left/right tilt to switch pages + temp)
 *
 * Pages:
 *   0: OVERVIEW - IP, Temp, Memory, Live RX/TX Speed
 *   1: NETWORK  - 60-sample Live Speed Bar Chart + RX/TX Totals
 *   2: SYSTEM   - Braun Analog Temp Dial, CPU Load, Uptime, Memory Breakdown
 *   3: CLOCK    - Classic Braun AB1 Analog Clock + Live Telemetry
 *
 * Controls:
 *   Tilt MPU6050 left/right (>28 deg) : Switch pages (with hysteresis)
 *   n / d / Space                     : Next page
 *   p / a                             : Previous page
 *   t                                 : Toggle Braun Light / Braun Dark theme
 *   z                                 : Re-zero tilt reference pose
 *   q / Ctrl+C                        : Quit cleanly
 * CLI options:
 *   -d : Start in Braun Dark (Atelier Charcoal) theme (default: Braun Light)
 *   -p <0..3> : Initial page index
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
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

#define WIDTH       240
#define HEIGHT      240
#define FB_SIZE     (WIDTH * HEIGHT * 2)
#define NUM_PAGES   4
#define HIST_LEN    56

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* ---------------- Braun Theme Palette ---------------- */
struct theme {
	uint16_t bg;
	uint16_t card;
	uint16_t bar;
	uint16_t rule;
	uint16_t ink;
	uint16_t muted;
	uint16_t accent;   /* Braun Signal Orange */
	uint16_t green;    /* Functional Green */
	uint16_t yellow;   /* Braun Signal Yellow */
	uint16_t red;      /* Alert Red */
	uint16_t dial_bg;
	uint16_t on_accent;
};

static struct theme make_theme_light(void)
{
	/* Braun ET66 / AB1 Warm Chalk */
	return (struct theme){
		.bg        = rgb565(240, 238, 230),
		.card      = rgb565(227, 224, 213),
		.bar       = rgb565(234, 231, 221),
		.rule      = rgb565(196, 192, 180),
		.ink       = rgb565(24, 26, 28),
		.muted     = rgb565(108, 107, 102),
		.accent    = rgb565(232, 80, 2),
		.green     = rgb565(22, 142, 84),
		.yellow    = rgb565(218, 158, 0),
		.red       = rgb565(214, 40, 40),
		.dial_bg   = rgb565(246, 245, 240),
		.on_accent = rgb565(255, 255, 255),
	};
}

static struct theme make_theme_dark(void)
{
	/* Braun Atelier / DN40 Matte Charcoal */
	return (struct theme){
		.bg        = rgb565(20, 21, 23),
		.card      = rgb565(31, 33, 38),
		.bar       = rgb565(26, 28, 32),
		.rule      = rgb565(54, 58, 66),
		.ink       = rgb565(242, 240, 234),
		.muted     = rgb565(142, 146, 154),
		.accent    = rgb565(255, 90, 0),
		.green     = rgb565(38, 198, 120),
		.yellow    = rgb565(244, 196, 48),
		.red       = rgb565(255, 78, 78),
		.dial_bg   = rgb565(25, 27, 31),
		.on_accent = rgb565(255, 255, 255),
	};
}

static uint16_t fb_buf[WIDTH * HEIGHT];
static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* ---------------- Compact Geometric 5x7 Font ---------------- */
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
	{'/', {0x20, 0x10, 0x08, 0x04, 0x02}},
	{'%', {0x23, 0x13, 0x08, 0x64, 0x62}},
	{'*', {0x06, 0x09, 0x09, 0x06, 0x00}}, /* degree symbol */
	{'<', {0x08, 0x14, 0x22, 0x41, 0x00}},
	{'>', {0x00, 0x41, 0x22, 0x14, 0x08}},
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

/* ---------------- 2D Drawing Primitives ---------------- */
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

static void draw_dotted_hline(int x, int y, int w, uint16_t col)
{
	for (int i = 0; i < w; i += 3)
		put_px(x + i, y, col);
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

static void draw_thick_line(int x0, int y0, int x1, int y1, int thickness, uint16_t col)
{
	draw_line(x0, y0, x1, y1, col);
	if (thickness >= 2) {
		draw_line(x0 + 1, y0, x1 + 1, y1, col);
		draw_line(x0, y0 + 1, x1, y1 + 1, col);
	}
	if (thickness >= 3) {
		draw_line(x0 - 1, y0, x1 - 1, y1, col);
		draw_line(x0, y0 - 1, x1, y1 - 1, col);
	}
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

static void draw_tri_up(int cx, int top_y, int h, uint16_t col)
{
	for (int i = 0; i < h; i++)
		fill_rect(cx - i, top_y + i, 2 * i + 1, 1, col);
}

static void draw_tri_down(int cx, int top_y, int h, uint16_t col)
{
	for (int i = 0; i < h; i++)
		fill_rect(cx - (h - 1 - i), top_y + i, 2 * (h - 1 - i) + 1, 1, col);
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

static void draw_text_right(int right_x, int y, const char *s, int scale, uint16_t col)
{
	int w = (int)strlen(s) * 6 * scale - scale;
	draw_text(right_x - w, y, s, scale, col);
}

/* Segmented Braun indicator bar (10 clean blocks) */
static void draw_seg_bar(int x, int y, int w, int h, double pct,
			 uint16_t fill_col, uint16_t empty_col)
{
	const int segs = 10;
	const int gap = 2;
	int seg_w = (w - (segs - 1) * gap) / segs;
	if (seg_w < 2) seg_w = 2;

	int lit = (int)lround((pct / 100.0) * segs);
	if (lit < 0) lit = 0;
	if (lit > segs) lit = segs;

	for (int i = 0; i < segs; i++) {
		fill_rect(x + i * (seg_w + gap), y, seg_w, h,
			  (i < lit) ? fill_col : empty_col);
	}
}

/* ---------------- MPU6050 IIO Tilt + Temp ---------------- */
struct mpu_iio {
	bool ok;
	char dir[300];
	int fd_ax, fd_ay, fd_az;
	int fd_temp;
	double accel_scale;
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

static void mpu_open(struct mpu_iio *m)
{
	memset(m, 0, sizeof(*m));
	m->fd_ax = m->fd_ay = m->fd_az = m->fd_temp = -1;

	DIR *d = opendir("/sys/bus/iio/devices");
	if (!d) return;

	struct dirent *ent;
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
				m->ok = true;
				break;
			}
		}
	}
	closedir(d);
	if (!m->ok) return;

	m->accel_scale = read_file_double(m->dir, "in_accel_scale");
	m->temp_scale  = read_file_double(m->dir, "in_temp_scale");
	m->temp_offset = read_file_double(m->dir, "in_temp_offset");

	m->fd_ax   = open_iio_attr(m->dir, "in_accel_x_raw");
	m->fd_ay   = open_iio_attr(m->dir, "in_accel_y_raw");
	m->fd_az   = open_iio_attr(m->dir, "in_accel_z_raw");
	m->fd_temp = open_iio_attr(m->dir, "in_temp_raw");

	if (m->fd_ax < 0 || m->fd_ay < 0 || m->fd_az < 0)
		m->ok = false;
}

static void mpu_close(struct mpu_iio *m)
{
	int fds[] = {m->fd_ax, m->fd_ay, m->fd_az, m->fd_temp};
	for (size_t i = 0; i < 4; i++) {
		if (fds[i] >= 0) close(fds[i]);
	}
}

static bool mpu_read_roll(struct mpu_iio *m, double *roll_deg)
{
	if (!m->ok) return false;
	int rax, ray, raz;
	if (read_fd_int(m->fd_ax, &rax) < 0 ||
	    read_fd_int(m->fd_ay, &ray) < 0 ||
	    read_fd_int(m->fd_az, &raz) < 0)
		return false;
	double ay = ray * m->accel_scale;
	double az = raz * m->accel_scale;
	*roll_deg = atan2(ay, az) * 180.0 / M_PI;
	return true;
}

static bool mpu_read_temp(struct mpu_iio *m, double *temp_c)
{
	if (!m->ok || m->fd_temp < 0) return false;
	int r = 0;
	if (read_fd_int(m->fd_temp, &r) < 0) return false;
	*temp_c = (r + m->temp_offset) * m->temp_scale / 1000.0;
	return true;
}

/* ---------------- System Telemetry Collectors ---------------- */
struct sys_stats {
	char ip[32];
	char iface[16];
	bool link_up;

	bool has_cpu_temp;
	double cpu_temp;
	double mpu_temp;
	bool has_mpu_temp;

	double cpu_pct;
	double load1;
	unsigned long uptime_sec;

	unsigned long mem_total_kb;
	unsigned long mem_used_kb;
	unsigned long mem_cache_kb;
	unsigned long mem_free_kb;
	double mem_pct;

	uint64_t rx_bytes_total;
	uint64_t tx_bytes_total;
	double rx_bps;
	double tx_bps;

	double rx_hist[HIST_LEN];
	double tx_hist[HIST_LEN];
	int hist_idx;
};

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

static void read_network_ip(struct sys_stats *st)
{
	snprintf(st->ip, sizeof(st->ip), "NO IP");
	snprintf(st->iface, sizeof(st->iface), "ETH0");
	st->link_up = false;

	struct ifaddrs *ifaddr = NULL;
	if (getifaddrs(&ifaddr) == 0) {
		int best_prio = -1;
		for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
			if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
				continue;
			if (ifa->ifa_flags & IFF_LOOPBACK)
				continue;

			int prio = 1;
			if (strcmp(ifa->ifa_name, "br-lan") == 0) prio = 4;
			else if (strncmp(ifa->ifa_name, "eth", 3) == 0) prio = 3;
			else if (strncmp(ifa->ifa_name, "wlan", 4) == 0) prio = 2;

			if (prio > best_prio) {
				best_prio = prio;
				struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
				inet_ntop(AF_INET, &sa->sin_addr, st->ip, sizeof(st->ip));
				if (strcmp(ifa->ifa_name, "br-lan") == 0)
					snprintf(st->iface, sizeof(st->iface), "ETH0");
				else
					snprintf(st->iface, sizeof(st->iface), "%.15s", ifa->ifa_name);
				st->link_up = (ifa->ifa_flags & IFF_RUNNING) != 0;
			}
		}
		freeifaddrs(ifaddr);
	}

	/* Verify physical eth0 carrier if available */
	char carrier[16];
	if (read_file_str("/sys/class/net/eth0/carrier", carrier, sizeof(carrier)) == 0)
		st->link_up = (carrier[0] == '1');
}

static void read_net_speed(struct sys_stats *st, double dt)
{
	static bool has_prev = false;
	static uint64_t prev_rx = 0, prev_tx = 0;

	FILE *f = fopen("/proc/net/dev", "r");
	if (!f) return;

	char line[256];
	uint64_t sum_rx = 0, sum_tx = 0;
	int line_no = 0;
	while (fgets(line, sizeof(line), f)) {
		if (++line_no <= 2) continue;
		char *colon = strchr(line, ':');
		if (!colon) continue;
		*colon = '\0';
		char *name = line;
		while (*name == ' ') name++;

		/* Track physical ethernet/wifi interfaces, avoid double-counting br-lan/lo */
		if (strncmp(name, "eth", 3) != 0 && strncmp(name, "wlan", 4) != 0 &&
		    strncmp(name, "usb", 3) != 0)
			continue;

		unsigned long long rxb = 0, txb = 0, dummy = 0;
		if (sscanf(colon + 1,
			   " %llu %llu %llu %llu %llu %llu %llu %llu %llu",
			   &rxb, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &txb) == 9) {
			sum_rx += rxb;
			sum_tx += txb;
		}
	}
	fclose(f);

	st->rx_bytes_total = sum_rx;
	st->tx_bytes_total = sum_tx;

	if (has_prev && dt > 0.1) {
		double drx = (sum_rx >= prev_rx) ? (double)(sum_rx - prev_rx) : 0.0;
		double dtx = (sum_tx >= prev_tx) ? (double)(sum_tx - prev_tx) : 0.0;
		st->rx_bps = drx / dt;
		st->tx_bps = dtx / dt;
		st->rx_hist[st->hist_idx] = st->rx_bps;
		st->tx_hist[st->hist_idx] = st->tx_bps;
		st->hist_idx = (st->hist_idx + 1) % HIST_LEN;
	}
	prev_rx = sum_rx;
	prev_tx = sum_tx;
	has_prev = true;
}

static void read_mem_info(struct sys_stats *st)
{
	FILE *f = fopen("/proc/meminfo", "r");
	if (!f) return;

	unsigned long total = 0, mfree = 0, avail = 0, buffers = 0, cached = 0;
	char key[64];
	unsigned long val = 0;
	while (fscanf(f, "%63[^:]: %lu kB\n", key, &val) == 2) {
		if (strcmp(key, "MemTotal") == 0) total = val;
		else if (strcmp(key, "MemFree") == 0) mfree = val;
		else if (strcmp(key, "MemAvailable") == 0) avail = val;
		else if (strcmp(key, "Buffers") == 0) buffers = val;
		else if (strcmp(key, "Cached") == 0) cached = val;
	}
	fclose(f);

	st->mem_total_kb = total;
	st->mem_free_kb  = mfree;
	st->mem_cache_kb = buffers + cached;
	if (total > 0) {
		unsigned long used = (avail > 0 && total >= avail) ? (total - avail)
				   : (total > mfree + buffers + cached ? total - mfree - buffers - cached : 0);
		st->mem_used_kb = used;
		st->mem_pct = 100.0 * (double)used / (double)total;
	}
}

static void read_cpu_load(struct sys_stats *st)
{
	static bool has_prev = false;
	static unsigned long long prev_idle = 0, prev_total = 0;

	FILE *f = fopen("/proc/stat", "r");
	if (f) {
		unsigned long long u = 0, n = 0, s = 0, id = 0, iw = 0, irq = 0, sirq = 0, steal = 0;
		if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
			   &u, &n, &s, &id, &iw, &irq, &sirq, &steal) >= 4) {
			unsigned long long idle = id + iw;
			unsigned long long total = u + n + s + idle + irq + sirq + steal;
			if (has_prev && total > prev_total) {
				unsigned long long dt = total - prev_total;
				unsigned long long di = idle - prev_idle;
				st->cpu_pct = 100.0 * (double)(dt - di) / (double)dt;
			}
			prev_idle = idle;
			prev_total = total;
			has_prev = true;
		}
		fclose(f);
	}

	f = fopen("/proc/loadavg", "r");
	if (f) {
		(void)fscanf(f, "%lf", &st->load1);
		fclose(f);
	}

	f = fopen("/proc/uptime", "r");
	if (f) {
		double up = 0.0;
		if (fscanf(f, "%lf", &up) == 1)
			st->uptime_sec = (unsigned long)up;
		fclose(f);
	}
}

static void read_temperatures(struct sys_stats *st, struct mpu_iio *mpu)
{
	st->has_cpu_temp = false;
	char buf[32];
	const char *paths[] = {
		"/sys/class/thermal/thermal_zone0/temp",
		"/sys/class/thermal/thermal_zone1/temp",
		"/sys/class/hwmon/hwmon0/temp1_input",
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (read_file_str(paths[i], buf, sizeof(buf)) == 0) {
			long mv = strtol(buf, NULL, 10);
			if (mv > 1000 && mv < 130000) {
				st->cpu_temp = mv / 1000.0;
				st->has_cpu_temp = true;
				break;
			}
		}
	}

	double mt = 0.0;
	if (mpu_read_temp(mpu, &mt)) {
		st->mpu_temp = mt;
		st->has_mpu_temp = true;
		if (!st->has_cpu_temp)
			st->cpu_temp = mt;
	}
}

/* Format bytes/sec compactly (e.g. "124B", "18.4K", "2.15M") */
static void fmt_rate(double bps, char *buf, size_t len)
{
	if (bps >= 1024.0 * 1024.0)
		snprintf(buf, len, "%.1fM", bps / (1024.0 * 1024.0));
	else if (bps >= 100.0 * 1024.0)
		snprintf(buf, len, "%.0fK", bps / 1024.0);
	else if (bps >= 1024.0)
		snprintf(buf, len, "%.1fK", bps / 1024.0);
	else
		snprintf(buf, len, "%.0fB", bps);
}

static void fmt_bytes(uint64_t b, char *buf, size_t len)
{
	if (b >= 1024ULL * 1024ULL * 1024ULL)
		snprintf(buf, len, "%.1fG", (double)b / (1024.0 * 1024.0 * 1024.0));
	else if (b >= 1024ULL * 1024ULL)
		snprintf(buf, len, "%.1fM", (double)b / (1024.0 * 1024.0));
	else if (b >= 1024ULL)
		snprintf(buf, len, "%.0fK", (double)b / 1024.0);
	else
		snprintf(buf, len, "%lluB", (unsigned long long)b);
}

/* ---------------- Shared Braun Chrome (Header + Footer) ---------------- */
static void draw_chrome(const struct theme *th, int page, const struct sys_stats *st,
			double tilt_deg, const char *flash_msg)
{
	static const char *PAGE_TITLES[NUM_PAGES] = {
		"OVERVIEW", "NETWORK", "SYSTEM", "CLOCK"
	};

	fill_rect(0, 0, WIDTH, HEIGHT, th->bg);

	/* Header (y = 0..27) */
	fill_rect(0, 0, WIDTH, 27, th->bar);
	fill_rect(0, 27, WIDTH, 1, th->rule);

	/* Signature Braun Orange square mark */
	fill_rect(10, 10, 7, 7, th->accent);
	draw_text(22, 10, PAGE_TITLES[page], 1, th->ink);

	/* 4-dot page indicator */
	for (int i = 0; i < NUM_PAGES; i++) {
		int dx = 148 + i * 11;
		if (i == page)
			fill_circle(dx, 13, 3, th->accent);
		else
			draw_circle(dx, 13, 3, th->muted);
	}

	/* Live HH:MM clock */
	time_t now = time(NULL);
	struct tm tm_now;
	localtime_r(&now, &tm_now);
	char hhmm[8];
	snprintf(hhmm, sizeof(hhmm), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
	draw_text_right(230, 10, hhmm, 1, th->ink);

	/* Footer (y = 216..239) */
	fill_rect(0, 216, WIDTH, 1, th->rule);
	fill_rect(0, 217, WIDTH, 23, th->bar);

	/* Mini tilt indicator bar (left) */
	const int tx = 10, ty = 225, tw = 56, th_h = 6;
	fill_rect(tx, ty, tw, th_h, th->card);
	draw_rect(tx, ty, tw, th_h, th->rule);
	int tmid = tx + tw / 2;
	fill_rect(tmid, ty - 1, 1, th_h + 2, th->muted);

	double tnorm = clamp_d(tilt_deg / 35.0, -1.0, 1.0);
	int dot_x = tmid + (int)lround(tnorm * (tw / 2 - 4));
	uint16_t tcol = (fabs(tilt_deg) >= 24.0) ? th->accent : th->ink;
	fill_rect(dot_x - 3, ty + 1, 7, th_h - 2, tcol);

	/* Center status / gesture feedback */
	if (flash_msg && flash_msg[0])
		draw_text(78, 224, flash_msg, 1, th->accent);
	else
		draw_text(78, 224, "TILT < >", 1, th->muted);

	/* Right interface & link status */
	fill_circle(192, 227, 3, st->link_up ? th->green : th->red);
	draw_text_right(230, 224, st->iface, 1, th->ink);
}

/* ---------------- Page 0: OVERVIEW ---------------- */
static void draw_page_overview(const struct theme *th, const struct sys_stats *st)
{
	/* Card 1: IP Address (x=10, y=34, w=220, h=44) */
	fill_rect(10, 34, 220, 44, th->card);
	draw_rect(10, 34, 220, 44, th->rule);
	draw_text(18, 40, "IP ADDRESS", 1, th->muted);

	/* Link badge */
	fill_rect(194, 39, 28, 11, st->link_up ? th->green : th->red);
	draw_text(199, 41, st->link_up ? "UP" : "DN", 1, th->on_accent);

	/* Large IP readout */
	int ip_scale = (strlen(st->ip) <= 15) ? 2 : 1;
	draw_text(18, ip_scale == 2 ? 55 : 58, st->ip, ip_scale, th->ink);

	/* Card 2 Left: CPU / ENV Temp (x=10, y=85, w=106, h=62) */
	fill_rect(10, 85, 106, 62, th->card);
	draw_rect(10, 85, 106, 62, th->rule);
	draw_text(18, 92, st->has_cpu_temp ? "CPU TEMP" : "ENV TEMP", 1, th->muted);

	char tbuf[16];
	snprintf(tbuf, sizeof(tbuf), "%.1f*", st->cpu_temp);
	uint16_t tcol = (st->cpu_temp >= 70.0) ? th->red :
			(st->cpu_temp >= 55.0 ? th->accent : th->ink);
	draw_text(18, 106, tbuf, 2, tcol);
	draw_text(18 + (int)strlen(tbuf) * 12, 113, "C", 1, th->muted);

	double temp_pct = clamp_d((st->cpu_temp - 15.0) / 70.0 * 100.0, 0.0, 100.0);
	draw_seg_bar(18, 134, 90, 6, temp_pct,
		     (st->cpu_temp >= 65.0) ? th->red : th->accent, th->bg);

	/* Card 2 Right: Memory (x=124, y=85, w=106, h=62) */
	fill_rect(124, 85, 106, 62, th->card);
	draw_rect(124, 85, 106, 62, th->rule);
	draw_text(132, 92, "MEMORY", 1, th->muted);

	char mbuf[16], sub[16];
	snprintf(mbuf, sizeof(mbuf), "%.0f%%", st->mem_pct);
	snprintf(sub, sizeof(sub), "%luM", st->mem_used_kb / 1024);
	draw_text(132, 106, mbuf, 2, th->ink);
	draw_text_right(222, 113, sub, 1, th->muted);

	draw_seg_bar(132, 134, 90, 6, st->mem_pct,
		     (st->mem_pct >= 80.0) ? th->red : th->accent, th->bg);

	/* Card 3: Live Network Speed (x=10, y=154, w=220, h=55) */
	fill_rect(10, 154, 220, 55, th->card);
	draw_rect(10, 154, 220, 55, th->rule);
	fill_rect(120, 160, 1, 43, th->rule);

	/* Left: Download (RX) */
	draw_tri_down(22, 163, 5, th->green);
	draw_text(31, 162, "DOWNLOAD", 1, th->muted);
	char rbuf[16];
	fmt_rate(st->rx_bps, rbuf, sizeof(rbuf));
	draw_text(18, 180, rbuf, 2, th->ink);
	draw_text(18 + (int)strlen(rbuf) * 12, 187, "/S", 1, th->muted);

	/* Right: Upload (TX) */
	draw_tri_up(132, 163, 5, th->accent);
	draw_text(141, 162, "UPLOAD", 1, th->muted);
	char sbuf[16];
	fmt_rate(st->tx_bps, sbuf, sizeof(sbuf));
	draw_text(128, 180, sbuf, 2, th->ink);
	draw_text(128 + (int)strlen(sbuf) * 12, 187, "/S", 1, th->muted);
}

/* ---------------- Page 1: NETWORK ---------------- */
static void draw_page_network(const struct theme *th, const struct sys_stats *st)
{
	/* Top IP strip */
	fill_rect(10, 34, 220, 22, th->card);
	draw_rect(10, 34, 220, 22, th->rule);
	draw_text(18, 41, st->ip, 1, th->ink);
	draw_text_right(222, 41, st->link_up ? "LINK UP" : "NO LINK", 1,
			st->link_up ? th->green : th->red);

	/* Live 56-sample Sparkline Chart (x=10, y=62, w=220, h=90) */
	const int gx = 10, gy = 62, gw = 220, gh = 90;
	fill_rect(gx, gy, gw, gh, th->card);
	draw_rect(gx, gy, gw, gh, th->rule);

	double peak = 4096.0; /* min scale 4 KB/s */
	for (int i = 0; i < HIST_LEN; i++) {
		if (st->rx_hist[i] > peak) peak = st->rx_hist[i];
		if (st->tx_hist[i] > peak) peak = st->tx_hist[i];
	}
	peak *= 1.15;

	/* Horizontal dotted reference lines */
	const int plot_top = gy + 18;
	const int plot_bot = gy + gh - 8;
	const int plot_h = plot_bot - plot_top;
	draw_dotted_hline(gx + 6, plot_top, gw - 12, th->rule);
	draw_dotted_hline(gx + 6, plot_top + plot_h / 2, gw - 12, th->rule);
	fill_rect(gx + 6, plot_bot, gw - 12, 1, th->rule);

	/* Chart legend & scale */
	fill_rect(gx + 8, gy + 6, 6, 6, th->green);
	draw_text(gx + 17, gy + 6, "RX", 1, th->muted);
	fill_rect(gx + 36, gy + 6, 6, 6, th->accent);
	draw_text(gx + 45, gy + 6, "TX", 1, th->muted);

	char pbuf[20], ptmp[16];
	fmt_rate(peak, ptmp, sizeof(ptmp));
	snprintf(pbuf, sizeof(pbuf), "MAX %s/S", ptmp);
	draw_text_right(gx + gw - 8, gy + 6, pbuf, 1, th->muted);

	/* Plot bars oldest -> newest */
	for (int i = 0; i < HIST_LEN; i++) {
		int idx = (st->hist_idx + i) % HIST_LEN;
		int bx = gx + 10 + i * 3 + (i / 2); /* ~200px wide */
		if (bx + 2 >= gx + gw - 4) break;

		int rh = (int)lround((st->rx_hist[idx] / peak) * plot_h);
		int th_bar = (int)lround((st->tx_hist[idx] / peak) * plot_h);
		if (rh > plot_h) rh = plot_h;
		if (th_bar > plot_h) th_bar = plot_h;

		if (rh > 0)
			fill_rect(bx, plot_bot - rh, 2, rh, th->green);
		if (th_bar > 0)
			fill_rect(bx, plot_bot - th_bar, 2, 2, th->accent);
	}

	/* Bottom RX / TX detail cards (y=158..209) */
	fill_rect(10, 158, 106, 51, th->card);
	draw_rect(10, 158, 106, 51, th->rule);
	draw_tri_down(20, 165, 4, th->green);
	draw_text(28, 164, "RX RATE", 1, th->muted);
	char r1[16], rtot[16];
	fmt_rate(st->rx_bps, r1, sizeof(r1));
	fmt_bytes(st->rx_bytes_total, rtot, sizeof(rtot));
	draw_text(18, 176, r1, 2, th->ink);
	char tstr1[20];
	snprintf(tstr1, sizeof(tstr1), "TOT %s", rtot);
	draw_text(18, 196, tstr1, 1, th->muted);

	fill_rect(124, 158, 106, 51, th->card);
	draw_rect(124, 158, 106, 51, th->rule);
	draw_tri_up(134, 165, 4, th->accent);
	draw_text(142, 164, "TX RATE", 1, th->muted);
	char s1[16], stot[16];
	fmt_rate(st->tx_bps, s1, sizeof(s1));
	fmt_bytes(st->tx_bytes_total, stot, sizeof(stot));
	draw_text(132, 176, s1, 2, th->ink);
	char tstr2[20];
	snprintf(tstr2, sizeof(tstr2), "TOT %s", stot);
	draw_text(132, 196, tstr2, 1, th->muted);
}

/* ---------------- Page 2: SYSTEM (Braun Analog Gauge + Mem) ---------------- */
static void draw_page_system(const struct theme *th, const struct sys_stats *st)
{
	/* Left: Classic Braun Analog Temperature Gauge (cx=66, cy=96, R=48) */
	const int cx = 66, cy = 96, R = 48;
	fill_circle(cx, cy, R, th->dial_bg);
	draw_circle(cx, cy, R, th->rule);
	draw_circle(cx, cy, R - 1, th->rule);

	/* 15 radial ticks spanning 135 deg -> 405 deg (15C .. 85C) */
	for (int i = 0; i <= 14; i++) {
		double deg = 135.0 + (270.0 * i / 14.0);
		double rad = deg * M_PI / 180.0;
		int r_out = R - 3;
		int r_in  = (i % 2 == 0) ? (R - 10) : (R - 6);
		uint16_t tick_col = (i >= 11) ? th->red : ((i >= 9) ? th->accent : th->ink);
		int x0 = cx + (int)lround(cos(rad) * r_in);
		int y0 = cy + (int)lround(sin(rad) * r_in);
		int x1 = cx + (int)lround(cos(rad) * r_out);
		int y1 = cy + (int)lround(sin(rad) * r_out);
		draw_line(x0, y0, x1, y1, tick_col);
	}

	/* Needle */
	double t_norm = clamp_d((st->cpu_temp - 15.0) / 70.0, 0.0, 1.0);
	double n_rad = (135.0 + 270.0 * t_norm) * M_PI / 180.0;
	int nx = cx + (int)lround(cos(n_rad) * (R - 13));
	int ny = cy + (int)lround(sin(n_rad) * (R - 13));
	draw_thick_line(cx, cy, nx, ny, 2, th->accent);
	fill_circle(cx, cy, 4, th->ink);
	fill_circle(cx, cy, 2, th->accent);

	/* Label + digital value inside bottom arc of dial */
	char tval[16];
	snprintf(tval, sizeof(tval), "%.1f*C", st->cpu_temp);
	draw_text(cx - (int)strlen(tval) * 3, cy + 16, tval, 1, th->ink);
	draw_text(cx - 12, cy + 28, st->has_cpu_temp ? "CPU" : "ENV", 1, th->muted);

	/* Right: CPU Load, LoadAvg, Uptime, MPU Temp (x=122, y=36, w=108, h=116) */
	fill_rect(122, 36, 108, 116, th->card);
	draw_rect(122, 36, 108, 116, th->rule);

	draw_text(130, 44, "CPU USAGE", 1, th->muted);
	char cbuf[12];
	snprintf(cbuf, sizeof(cbuf), "%3.0f%%", clamp_d(st->cpu_pct, 0.0, 100.0));
	draw_text(130, 56, cbuf, 2, th->ink);
	draw_seg_bar(130, 76, 92, 5, st->cpu_pct, th->accent, th->bg);

	fill_rect(128, 88, 96, 1, th->rule);

	char lbuf[20], ubuf[20], mbuf[20];
	snprintf(lbuf, sizeof(lbuf), "LOAD  %.2f", st->load1);
	unsigned long hrs = st->uptime_sec / 3600;
	unsigned long mins = (st->uptime_sec % 3600) / 60;
	snprintf(ubuf, sizeof(ubuf), "UP  %02luH%02luM", hrs % 100, mins);
	draw_text(130, 96, lbuf, 1, th->ink);
	draw_text(130, 112, ubuf, 1, th->ink);
	if (st->has_mpu_temp) {
		snprintf(mbuf, sizeof(mbuf), "MPU  %.1f*C", st->mpu_temp);
		draw_text(130, 128, mbuf, 1, th->muted);
	}

	/* Bottom: 3-Segment Stacked Memory Bar (x=10, y=158, w=220, h=51) */
	fill_rect(10, 158, 220, 51, th->card);
	draw_rect(10, 158, 220, 51, th->rule);

	unsigned long tot_m  = st->mem_total_kb / 1024;
	unsigned long used_m = st->mem_used_kb / 1024;
	unsigned long cach_m = st->mem_cache_kb / 1024;
	unsigned long free_m = st->mem_free_kb / 1024;

	char mline[40];
	snprintf(mline, sizeof(mline), "MEM %luM TOTAL", tot_m);
	draw_text(18, 165, mline, 1, th->ink);

	/* Stacked bar */
	const int bx = 18, by = 178, bw = 204, bh = 10;
	fill_rect(bx, by, bw, bh, th->bg);
	if (st->mem_total_kb > 0) {
		int w_used = (int)((double)st->mem_used_kb / st->mem_total_kb * bw);
		int w_cach = (int)((double)st->mem_cache_kb / st->mem_total_kb * bw);
		if (w_used > bw) w_used = bw;
		if (w_used + w_cach > bw) w_cach = bw - w_used;
		fill_rect(bx, by, w_used, bh, th->accent);
		fill_rect(bx + w_used, by, w_cach, bh, th->yellow);
	}
	draw_rect(bx, by, bw, bh, th->rule);

	/* Legend */
	fill_rect(18, 195, 5, 5, th->accent);
	char u_lbl[16], c_lbl[16], f_lbl[16];
	snprintf(u_lbl, sizeof(u_lbl), "U:%luM", used_m);
	snprintf(c_lbl, sizeof(c_lbl), "C:%luM", cach_m);
	snprintf(f_lbl, sizeof(f_lbl), "F:%luM", free_m);
	draw_text(26, 194, u_lbl, 1, th->muted);

	fill_rect(92, 195, 5, 5, th->yellow);
	draw_text(100, 194, c_lbl, 1, th->muted);

	fill_rect(166, 195, 5, 5, th->bg);
	draw_rect(166, 195, 5, 5, th->rule);
	draw_text(174, 194, f_lbl, 1, th->muted);
}

/* ---------------- Page 3: CLASSIC BRAUN AB1 CLOCK ---------------- */
static void draw_page_clock(const struct theme *th, const struct sys_stats *st)
{
	time_t now = time(NULL);
	struct tm t;
	localtime_r(&now, &t);

	/* Left: Iconic Braun AB1 Analog Face (cx=84, cy=122, R=68) */
	const int cx = 84, cy = 122, R = 68;
	fill_circle(cx, cy, R, th->dial_bg);
	draw_circle(cx, cy, R, th->ink);
	draw_circle(cx, cy, R - 1, th->rule);

	/* 60 minute ticks */
	for (int i = 0; i < 60; i++) {
		double rad = (i * 6.0 - 90.0) * M_PI / 180.0;
		bool major = (i % 5 == 0);
		int r_out = R - 4;
		int r_in  = major ? (R - 12) : (R - 7);
		int x0 = cx + (int)lround(cos(rad) * r_in);
		int y0 = cy + (int)lround(sin(rad) * r_in);
		int x1 = cx + (int)lround(cos(rad) * r_out);
		int y1 = cy + (int)lround(sin(rad) * r_out);
		if (major)
			draw_thick_line(x0, y0, x1, y1, 2, th->ink);
		else
			draw_line(x0, y0, x1, y1, th->muted);
	}

	/* Minimalist 12 / 3 / 6 / 9 numerals */
	draw_text(cx - 5, cy - R + 16, "12", 1, th->ink);
	draw_text(cx + R - 20, cy - 3, "3", 1, th->ink);
	draw_text(cx - 2, cy + R - 22, "6", 1, th->ink);
	draw_text(cx - R + 16, cy - 3, "9", 1, th->ink);

	/* Hour hand */
	double h_deg = ((t.tm_hour % 12) + t.tm_min / 60.0) * 30.0 - 90.0;
	double h_rad = h_deg * M_PI / 180.0;
	draw_thick_line(cx, cy,
			cx + (int)lround(cos(h_rad) * 34),
			cy + (int)lround(sin(h_rad) * 34), 3, th->ink);

	/* Minute hand */
	double m_deg = (t.tm_min + t.tm_sec / 60.0) * 6.0 - 90.0;
	double m_rad = m_deg * M_PI / 180.0;
	draw_thick_line(cx, cy,
			cx + (int)lround(cos(m_rad) * 50),
			cy + (int)lround(sin(m_rad) * 50), 2, th->ink);

	/* Iconic Braun Yellow/Orange sweeping second hand with counterweight */
	double s_rad = (t.tm_sec * 6.0 - 90.0) * M_PI / 180.0;
	draw_line(cx - (int)lround(cos(s_rad) * 12),
		  cy - (int)lround(sin(s_rad) * 12),
		  cx + (int)lround(cos(s_rad) * 54),
		  cy + (int)lround(sin(s_rad) * 54), th->accent);
	fill_circle(cx, cy, 4, th->accent);
	fill_circle(cx, cy, 1, th->on_accent);

	/* Right Info Column (x=162..230, y=42..202) */
	fill_rect(162, 42, 68, 160, th->card);
	draw_rect(162, 42, 68, 160, th->rule);

	char hm[8], ss[8], dt[12], tp[12], cp[12];
	snprintf(hm, sizeof(hm), "%02d:%02d", t.tm_hour, t.tm_min);
	snprintf(ss, sizeof(ss), ":%02d", t.tm_sec);
	snprintf(dt, sizeof(dt), "%02d-%02d", t.tm_mon + 1, t.tm_mday);
	snprintf(tp, sizeof(tp), "%.1f*C", st->cpu_temp);
	snprintf(cp, sizeof(cp), "CPU %.0f%%", clamp_d(st->cpu_pct, 0.0, 99.0));

	draw_text(168, 52, hm, 2, th->ink);
	draw_text(192, 72, ss, 1, th->accent);
	fill_rect(168, 86, 56, 1, th->rule);

	draw_text(170, 95, "DATE", 1, th->muted);
	draw_text(170, 107, dt, 1, th->ink);
	fill_rect(168, 121, 56, 1, th->rule);

	draw_text(170, 130, "TEMP", 1, th->muted);
	draw_text(170, 142, tp, 1, th->ink);
	fill_rect(168, 156, 56, 1, th->rule);

	draw_text(170, 165, cp, 1, th->ink);
	char mb[16];
	snprintf(mb, sizeof(mb), "MEM %.0f%%", st->mem_pct);
	draw_text(170, 181, mb, 1, th->muted);
}

/* ---------------- Terminal Key Handling ---------------- */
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
	bool dark_mode = false;
	int page = 0;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			dark_mode = true;
		} else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
			page = atoi(argv[++i]) % NUM_PAGES;
			if (page < 0) page = 0;
		}
	}

	signal(SIGINT, handle_signal);
	signal(SIGTERM, handle_signal);

	int fbfd = open("/dev/fb0", O_RDWR);
	if (fbfd < 0) {
		perror("open /dev/fb0");
		return 1;
	}

	int cfd = open("/sys/class/graphics/fbcon/cursor_blink", O_WRONLY);
	if (cfd >= 0) {
		(void)write(cfd, "0\n", 2);
		close(cfd);
	}

	struct mpu_iio mpu;
	mpu_open(&mpu);

	/* Capture resting roll baseline for relative tilt gesture */
	double base_roll = 0.0;
	if (mpu.ok) {
		double rsum = 0.0, r = 0.0;
		int cnt = 0;
		for (int i = 0; i < 8; i++) {
			if (mpu_read_roll(&mpu, &r)) {
				if (i >= 2) { rsum += r; cnt++; }
			}
			usleep(20000);
		}
		if (cnt > 0) base_roll = rsum / cnt;
	}

	struct sys_stats st;
	memset(&st, 0, sizeof(st));
	read_network_ip(&st);
	read_net_speed(&st, 1.0);
	read_mem_info(&st);
	read_cpu_load(&st);
	read_temperatures(&st, &mpu);

	printf("Braun Desktop Monitor running (/dev/fb0, MPU6050=%s)\n",
	       mpu.ok ? mpu.dir : "not found");
	printf("Controls: Tilt L/R (>28 deg) or [a/d/Space] Page | [t] Theme | [z] Zero tilt | [q] Quit\n");

	tty_enable_raw();

	/* Tilt state machine (0=IDLE, 1=LOCKED_AFTER_FLIP) */
	int tilt_state = 0;
	double hold_start = 0.0;
	int hold_dir = 0;
	double last_flip_time = 0.0;
	double tilt_smooth = 0.0;

	char flash_msg[16] = "";
	double flash_until = 0.0;

	double t_last_stat = now_sec();
	double t_last_draw = 0.0;
	bool dirty = true;

	while (g_running) {
		double t_now = now_sec();

		/* 1. Poll MPU6050 tilt (~20 Hz) */
		double raw_roll = 0.0;
		if (mpu.ok && mpu_read_roll(&mpu, &raw_roll)) {
			double rel = wrap_deg(raw_roll - base_roll);
			tilt_smooth += 0.35 * (rel - tilt_smooth);

			if (tilt_state == 0) {
				int dir = 0;
				if (tilt_smooth > 28.0) dir = 1;
				else if (tilt_smooth < -28.0) dir = -1;

				if (dir != 0) {
					if (hold_dir != dir) {
						hold_dir = dir;
						hold_start = t_now;
					} else if (t_now - hold_start >= 0.14 &&
						   t_now - last_flip_time >= 0.45) {
						page = (page + dir + NUM_PAGES) % NUM_PAGES;
						last_flip_time = t_now;
						tilt_state = 1;
						hold_dir = 0;
						snprintf(flash_msg, sizeof(flash_msg),
							 dir > 0 ? "NEXT >>" : "<< PREV");
						flash_until = t_now + 0.7;
						dirty = true;
					}
				} else {
					hold_dir = 0;
				}
			} else {
				/* Hysteresis: wait until returned near center (<12 deg) */
				if (fabs(tilt_smooth) < 12.0 && t_now - last_flip_time >= 0.35)
					tilt_state = 0;
			}
		}

		/* 2. Keyboard controls */
		int key = poll_key();
		if (key == 'q' || key == 'Q') {
			break;
		} else if (key == 'n' || key == 'N' || key == 'd' || key == 'D' || key == ' ') {
			page = (page + 1) % NUM_PAGES;
			snprintf(flash_msg, sizeof(flash_msg), "NEXT >>");
			flash_until = t_now + 0.6;
			dirty = true;
		} else if (key == 'p' || key == 'P' || key == 'a' || key == 'A') {
			page = (page - 1 + NUM_PAGES) % NUM_PAGES;
			snprintf(flash_msg, sizeof(flash_msg), "<< PREV");
			flash_until = t_now + 0.6;
			dirty = true;
		} else if (key == 't' || key == 'T') {
			dark_mode = !dark_mode;
			snprintf(flash_msg, sizeof(flash_msg), dark_mode ? "DARK" : "LIGHT");
			flash_until = t_now + 0.7;
			dirty = true;
		} else if (key == 'z' || key == 'Z') {
			double r = 0.0;
			if (mpu.ok && mpu_read_roll(&mpu, &r)) {
				base_roll = r;
				tilt_smooth = 0.0;
				tilt_state = 0;
				snprintf(flash_msg, sizeof(flash_msg), "ZEROED");
				flash_until = t_now + 0.7;
				dirty = true;
			}
		}

		/* 3. Refresh system telemetry once per second */
		if (t_now - t_last_stat >= 1.0) {
			double dt = t_now - t_last_stat;
			t_last_stat = t_now;
			read_network_ip(&st);
			read_net_speed(&st, dt);
			read_mem_info(&st);
			read_cpu_load(&st);
			read_temperatures(&st, &mpu);
			dirty = true;
		}

		if (flash_msg[0] && t_now >= flash_until) {
			flash_msg[0] = '\0';
			dirty = true;
		}

		/* 4. Render frame (10 Hz when tilting/active, 1 Hz when idle) */
		if (dirty || (t_now - t_last_draw >= 0.10 && fabs(tilt_smooth) > 4.0)) {
			struct theme th = dark_mode ? make_theme_dark() : make_theme_light();
			draw_chrome(&th, page, &st, tilt_smooth, flash_msg);
			switch (page) {
			case 0: draw_page_overview(&th, &st); break;
			case 1: draw_page_network(&th, &st);  break;
			case 2: draw_page_system(&th, &st);   break;
			case 3: draw_page_clock(&th, &st);    break;
			}
			if (pwrite(fbfd, fb_buf, FB_SIZE, 0) < 0)
				perror("pwrite /dev/fb0");
			t_last_draw = t_now;
			dirty = false;
		}

		usleep(45000); /* ~22 Hz sensor poll, low CPU usage (<2%) */
	}

	tty_restore();
	struct theme th = dark_mode ? make_theme_dark() : make_theme_light();
	fill_rect(0, 0, WIDTH, HEIGHT, th.bg);
	(void)pwrite(fbfd, fb_buf, FB_SIZE, 0);
	close(fbfd);
	mpu_close(&mpu);
	printf("\nBraun Desktop Monitor exited.\n");
	return 0;
}
