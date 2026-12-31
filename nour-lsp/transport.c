/* The LSP base protocol: `Content-Length` framed messages over two streams. */

#include "lsp.h"

#include <ctype.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <poll.h>
#endif
#include <string.h>
#include <strings.h>

// Bounds a corrupt or hostile header so it cannot ask for unbounded memory.
#define MAX_MESSAGE_LEN (64u * 1024u * 1024u)
#define MAX_HEADER_LEN	1024
// How long input must stay quiet before pending checks run, so a burst of edits runs one.
#define DEBOUNCE_MS 200

// One header line without its "\r\n". Returns false at end of input.
static bool read_header_line(FILE *in, char *buf, usize cap)
{
	usize n = 0;
	i32 c;
	while ((c = fgetc(in)) != EOF) {
		if (c == '\n') {
			break;
		}
		if (n + 1 < cap) {
			buf[n++] = (char)c;
		}
	}
	if (c == EOF && n == 0) {
		return false;
	}
	if (n > 0 && buf[n - 1] == '\r') {
		n--;
	}
	buf[n] = '\0';
	return true;
}

/* Reads one framed message body into `a`. Ok(NULL) means the input ended
 * cleanly between messages. */
static Result read_message(FILE *in, Arena *a, StrView *body)
{
	char line[MAX_HEADER_LEN];
	i64 len = -1;
	bool any = false;
	usize prefix = strlen("Content-Length:");
	for (;;) {
		if (!read_header_line(in, line, sizeof(line))) {
			if (any) {
				return Err("input ended inside a message header");
			}
			return Ok(NULL);
		}
		if (line[0] == '\0') {
			if (any) {
				break;
			}
			continue; // stray blank lines between messages
		}
		any = true;
		if (strncasecmp(line, "Content-Length:", prefix) == 0) {
			char *end = NULL;
			len = strtoll(line + prefix, &end, 10);
			while (end && isspace((u8)*end)) {
				end++;
			}
			if (!end || *end || len < 0) {
				return Err("invalid Content-Length header: %s", line);
			}
		}
	}
	if (len < 0) {
		return Err("message has no Content-Length header");
	}
	if ((u64)len > MAX_MESSAGE_LEN) {
		return Err("message of %lld bytes is too large", (long long)len);
	}

	char *buf = arena_alloc(a, (usize)len + 1);
	if (len > 0 && fread(buf, 1, (usize)len, in) != (usize)len) {
		return Err("input ended inside a message body");
	}
	buf[len] = '\0';
	*body	 = sv_new(buf, (usize)len);
	return Ok(body);
}

static void write_message(FILE *out, const char *body)
{
	fprintf(out, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
	fflush(out);
}

static void write_replies(FILE *out, LspReplies replies)
{
	for (usize i = 0; i < replies.len; i++) {
		write_message(out, replies.items[i]);
	}
}

// Whether no input arrives within DEBOUNCE_MS. Needs `in` unbuffered, or poll would miss what stdio holds.
static bool input_quiet(FILE *in)
{
#ifdef _WIN32
	(void)in;
	// Check eagerly until the Windows editor transport supports debounce.
	return true;
#else
	struct pollfd p = {.fd = fileno(in), .events = POLLIN};
	return poll(&p, 1, DEBOUNCE_MS) == 0;
#endif
}

i32 lsp_run(FILE *in, FILE *out)
{
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
#ifdef _WIN32
	_setmode(_fileno(in), _O_BINARY);
	_setmode(_fileno(out), _O_BINARY);
#endif
	setvbuf(in, NULL, _IONBF, 0);

	while (!s.exited) {
		if (lsp_checks_pending(&s) && input_quiet(in)) {
			arena_scratch(idle, 16 * 1024);
			write_replies(out, lsp_idle(&s, &idle));
		}

		arena_scratch(a, 16 * 1024);
		StrView body;
		Result	r = read_message(in, &a, &body);
		if (!r.ok) {
			// Framing is lost, so no later message can be found reliably.
			fprintf(stderr, "nour lsp: %s\n", r.error);
			result_free(&r);
			return 1;
		}
		if (!r.value) {
			break; // the editor closed the stream without `exit`
		}

		write_replies(out, lsp_handle(&s, &a, body));
	}
	return s.exited ? s.exit_code : (s.shutdown ? 0 : 1);
}
