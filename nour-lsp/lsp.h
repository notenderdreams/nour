#pragma once

/* `nour lsp`: a Language Server Protocol server for manifests. */

#include "arena.h"
#include "str.h"
#include "types.h"

typedef struct {
	char *uri;
	char *text;
	usize text_len;
	i64	  version;
	bool  check_pending; // changed since its diagnostics were last published
} LspDocument;

typedef struct LspPublished LspPublished;

typedef struct {
	bool		 initialized;
	bool		 shutdown; // `shutdown` received: only `exit` is accepted now
	bool		 exited;
	i32			 exit_code;
	bool		 utf8; // positions count UTF-8 bytes, else UTF-16 units
	bool		 snippets; // the client expands `$1` blanks in completions
	LspDocument *docs;
	usize		 n_docs;
	usize		 cap_docs;
	// Files whose last published diagnostics were not empty (diagnostics.c).
	LspPublished *published;
	usize		  n_published;
	usize		  cap_published;
} LspSession;

// Outgoing messages, each the JSON body of one framed message.
typedef struct {
	const char **items;
	usize		 len;
	usize		 cap;
} LspReplies;

void lsp_session_init(LspSession *s);
void lsp_session_free(LspSession *s);

/* Handles one message body and returns what to send back: responses plus
 * notifications. Does no I/O; replies live in `a`. A message that cannot be
 * handled is answered with an error and leaves the session usable. */
LspReplies lsp_handle(LspSession *s, Arena *a, StrView message);

/* Runs the checks that changes since the last call asked for and returns the
 * diagnostics to publish. The run loop calls it once input goes quiet, so a
 * burst of changes is checked once, at its latest version. */
LspReplies lsp_idle(LspSession *s, Arena *a);
// Whether lsp_idle has work.
bool lsp_checks_pending(const LspSession *s);

void lsp_replies_push(Arena *a, LspReplies *out, const char *msg);
void lsp_published_free(LspSession *s);
/* Publishes an empty list for `uri` and forgets it was published: a closed
 * document keeps no diagnostics. */
void lsp_clear_diagnostics(LspSession *s, Arena *a, LspReplies *out, const char *uri);

// The open document at `uri`, or NULL.
const LspDocument *lsp_document(const LspSession *s, const char *uri);
// The open document of the file at `path`, whichever way its URI is encoded, or NULL.
const LspDocument *lsp_document_at(const LspSession *s, const char *path);

/* Reads framed messages from `in` until `exit` or end of input, writing replies
 * to `out`. Returns the process exit code. */
i32 lsp_run(FILE *in, FILE *out);
