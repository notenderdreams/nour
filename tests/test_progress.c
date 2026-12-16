#define _XOPEN_SOURCE 700 // posix_openpt and friends
#include "test.h"
#include "progress.h"
#include "theme.h"
#include "utils.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>

/* The live view draws only on a terminal, so these cases give it one: stdout
 * moves onto a pseudo-terminal of a fixed size while the progress handlers run,
 * and what they wrote is read back from its other end with escapes removed. */
typedef struct {
	i32 master;
	i32 slave;
	i32 saved;
} FakeTerm;

static bool term_open(FakeTerm *t, u32 rows, u32 cols)
{
	*t		  = (FakeTerm){.master = -1, .slave = -1, .saved = -1};
	t->master = posix_openpt(O_RDWR | O_NOCTTY);
	if (t->master < 0 || grantpt(t->master) || unlockpt(t->master)) {
		return false;
	}
	t->slave = open(ptsname(t->master), O_RDWR | O_NOCTTY);
	if (t->slave < 0) {
		return false;
	}
	struct termios tio;
	tcgetattr(t->slave, &tio);
	tio.c_oflag &= ~(tcflag_t)OPOST; // keep "\n" as written
	tcsetattr(t->slave, TCSANOW, &tio);
	ioctl(
		t->slave, TIOCSWINSZ,
		&(struct winsize){.ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols}
	);
	fcntl(t->master, F_SETFL, fcntl(t->master, F_GETFL) | O_NONBLOCK);

	unsetenv("NO_COLOR");
	setenv("TERM", "xterm", 1);
	fflush(stdout);
	t->saved = dup(STDOUT_FILENO);
	dup2(t->slave, STDOUT_FILENO);
	theme_init();
	return true;
}

// Puts stdout back and returns what was drawn, without escape sequences.
static void term_close(FakeTerm *t, char *out, usize cap)
{
	fflush(stdout);
	if (t->saved >= 0) {
		dup2(t->saved, STDOUT_FILENO);
		close(t->saved);
	}
	theme_init();

	usize	len = 0;
	char	buf[4096];
	ssize_t n;
	while ((n = read(t->master, buf, sizeof(buf))) > 0) {
		for (ssize_t i = 0; i < n && len + 1 < cap; ++i) {
			if (buf[i] == '\033' && i + 1 < n && buf[i + 1] == '[') {
				for (i += 2; i < n && !(buf[i] >= 0x40 && buf[i] <= 0x7e); ++i) {
				}
				continue;
			}
			out[len++] = buf[i];
		}
	}
	out[len] = '\0';
	close(t->slave);
	close(t->master);
}

// The line of `text` holding `needle`, copied into `line`; empty when there is none.
static const char *line_with(const char *text, const char *needle, char *line, usize cap)
{
	line[0] = '\0';
	const char *hit = strstr(text, needle);
	if (!hit) {
		return line;
	}
	const char *start = hit;
	while (start > text && start[-1] != '\n') {
		start--;
	}
	const char *end = strchr(hit, '\n');
	usize len = end ? (usize)(end - start) : strlen(start);
	len = len < cap - 1 ? len : cap - 1;
	memcpy(line, start, len);
	line[len] = '\0';
	return line;
}

static usize count_lines(const char *text)
{
	usize n = 0;
	for (; *text; ++text) {
		n += *text == '\n';
	}
	return n;
}

static void sleep_ms(long ms)
{
	nanosleep(&(struct timespec){.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000}, NULL);
}

TEST(Progress, live_view_counts_the_whole_build_and_labels_files_by_target)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	ev->target_begin();
	ev->target_begin();
	ev->target_begin();
	ActiveCompile active[] = {
		{.target = "core", .path = "core/util.c", .started = time_ms()},
		{.target = "net", .path = "net/util.c", .started = time_ms()},
		{.target = "app", .path = "src/main.c", .started = time_ms()},
	};
	ASSERT_NOT_NULL(ev->compiling);
	ev->compiling(2, 7, active, 3);
	char out[8192];
	term_close(&t, out, sizeof(out));

	char line[512];
	ASSERT_STR_CONTAINS(line_with(out, "compiling", line, sizeof(line)), "2/7");
	ASSERT_STR_CONTAINS(line_with(out, "core/util.c", line, sizeof(line)), "core ");
	ASSERT_STR_CONTAINS(line_with(out, "net/util.c", line, sizeof(line)), "net ");
	ASSERT_STR_CONTAINS(line_with(out, "src/main.c", line, sizeof(line)), "app ");
	ASSERT_NULL(strstr(out, "core/core"));
	ASSERT_NULL(strstr(out, "app/src"));
}

TEST(Progress, live_view_fits_the_terminal_and_counts_the_files_left_out)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 10, 120));
	const BuildEvents *ev = progress_start();
	ev->target_begin();
	ActiveCompile active[12];
	char paths[12][16];
	for (usize i = 0; i < 12; ++i) {
		snprintf(paths[i], sizeof(paths[i]), "src/f%02zu.c", i);
		active[i] = (ActiveCompile){.target = "app", .path = paths[i], .started = time_ms()};
	}
	ev->compiling(0, 12, active, 12);
	char out[8192];
	term_close(&t, out, sizeof(out));

	// Ten rows leave six for the live area: the counter, five files, then the rest.
	ASSERT_STR_CONTAINS(out, "src/f04.c");
	ASSERT_NULL(strstr(out, "src/f05.c"));
	ASSERT_STR_CONTAINS(out, "+7 more");
	ASSERT_EQ(count_lines(out), 7);
}

TEST(Progress, each_status_line_times_its_target_from_the_one_before)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	// Every target is planned before anything compiles.
	ev->target_begin();
	ev->target_begin();
	sleep_ms(250);
	ev->compiles_end();
	ev->target_end("core", 1, 0, "archived");
	ev->target_end("app", 1, 0, "linked");
	char out[8192];
	term_close(&t, out, sizeof(out));

	char line[512];
	ASSERT_STR_CONTAINS(line_with(out, " core ", line, sizeof(line)), "archived (0.");
	ASSERT_NULL(strstr(line, "(0.0s)"));
	ASSERT_STR_CONTAINS(line_with(out, " app ", line, sizeof(line)), "(0.0s)");
}

// The last line of `text` holding `needle`: a view draws a frame at a time, and the last is what stays.
static const char *last_line_with(const char *text, const char *needle, char *line, usize cap)
{
	const char *last = NULL;
	for (const char *hit = strstr(text, needle); hit; hit = strstr(hit + 1, needle)) {
		last = hit;
	}
	return last ? line_with(last, needle, line, cap) : (line[0] = '\0', line);
}

static void recipe_step_of(
	const BuildEvents *ev, const char *step, i32 percent, const char *file, bool done, f64 ms
) {
	RecipeStatus st = {.name = "zlib", .step = step, .percent = percent, .done = done, .ms = ms};
	snprintf(st.file, sizeof(st.file), "%s", file);
	ev->recipe_step(&st);
}

TEST(Progress, a_cmake_block_lists_the_steps_and_fills_the_bar_from_cmakes_count)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	ASSERT_NOT_NULL(ev->recipe_begin);
	ev->recipe_begin("zlib", "cmake");
	recipe_step_of(ev, "configure", -1, "", true, 800);
	recipe_step_of(ev, "build", 54, "inflate.c", false, 2000);
	char out[16384];
	term_close(&t, out, sizeof(out));

	char line[512];
	ASSERT_STR_CONTAINS(last_line_with(out, "cmake zlib", line, sizeof(line)), "cmake zlib");
	ASSERT_STR_CONTAINS(last_line_with(out, "configure", line, sizeof(line)), "done  0.8s");
	// 54% of 24 cells is 12.
	last_line_with(out, "build ", line, sizeof(line));
	ASSERT_STR_CONTAINS(line, "[xxxxxxxxxxxx............]");
	ASSERT_STR_CONTAINS(line, " 54%");
	ASSERT_STR_CONTAINS(line, "inflate.c");
	ASSERT_STR_CONTAINS(line, "~2s left"); // 2.0s for 54%
	ASSERT_STR_CONTAINS(last_line_with(out, "install", line, sizeof(line)), "waiting");
}

TEST(Progress, the_bar_is_empty_before_cmake_says_and_full_at_a_hundred)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	ev->recipe_begin("zlib", "cmake");
	recipe_step_of(ev, "configure", -1, "", true, 100);
	recipe_step_of(ev, "build", -1, "", false, 10);
	char first[16384];
	term_close(&t, first, sizeof(first));
	char line[512];
	ASSERT_STR_CONTAINS(
		last_line_with(first, "build ", line, sizeof(line)), "[........................]"
	);

	ASSERT_TRUE(term_open(&t, 24, 120));
	ev = progress_start();
	ev->recipe_begin("zlib", "cmake");
	recipe_step_of(ev, "build", 100, "libz.a", false, 3000);
	char second[16384];
	term_close(&t, second, sizeof(second));
	last_line_with(second, "build ", line, sizeof(line));
	ASSERT_STR_CONTAINS(line, "[xxxxxxxxxxxxxxxxxxxxxxxx]");
	ASSERT_STR_CONTAINS(line, "100%");
	ASSERT_NULL(strstr(line, "left")); // nothing is left to wait for
}

TEST(Progress, a_vcpkg_block_shows_only_its_install_step)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	ev->recipe_begin("png", "vcpkg");
	recipe_step_of(ev, "install", -1, "", false, 1500);
	char out[16384];
	term_close(&t, out, sizeof(out));

	char line[512];
	ASSERT_STR_CONTAINS(last_line_with(out, "vcpkg png", line, sizeof(line)), "vcpkg png");
	ASSERT_STR_CONTAINS(last_line_with(out, "install", line, sizeof(line)), "running  1.5s");
	ASSERT_NULL(strstr(out, "configure"));
	ASSERT_NULL(strstr(out, "build "));
}

TEST(Progress, a_finished_recipe_leaves_one_ok_line_and_a_failed_one_leaves_none)
{
	FakeTerm t;
	ASSERT_TRUE(term_open(&t, 24, 120));
	const BuildEvents *ev = progress_start();
	ev->recipe_begin("zlib", "cmake");
	recipe_step_of(ev, "configure", -1, "", true, 800);
	recipe_step_of(ev, "build", 100, "libz.a", true, 2000);
	recipe_step_of(ev, "install", -1, "", true, 100);
	ev->recipe_end("zlib", true, 2900);
	ev->recipe_begin("png", "vcpkg");
	recipe_step_of(ev, "install", -1, "", true, 3000);
	ev->recipe_end("png", true, 3000);
	ev->recipe_begin("bad", "cmake");
	ev->recipe_end("bad", false, 50);
	char out[16384];
	term_close(&t, out, sizeof(out));

	char line[512];
	ASSERT_STR_CONTAINS(last_line_with(out, "ok  ", line, sizeof(line)), "png");
	ASSERT_STR_CONTAINS(
		line_with(out, "ok        zlib", line, sizeof(line)),
		"configure 0.8s, build 2.0s, install 0.1s (2.9s)"
	);
	ASSERT_STR_CONTAINS(
		line_with(out, "ok        png", line, sizeof(line)), "install 3.0s (vcpkg)"
	);
	ASSERT_NULL(strstr(out, "ok        bad")); // the error says what failed
}
