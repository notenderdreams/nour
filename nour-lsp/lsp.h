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
} LspDocument;

typedef struct {
	bool		 initialized;
	bool		 shutdown; // `shutdown` received: only `exit` is accepted now
	bool		 exited;
	i32			 exit_code;
	bool		 utf8; // positions count UTF-8 bytes, else UTF-16 units
	char		*root_uri;
	LspDocument *docs;
	usize		 n_docs;
	usize		 cap_docs;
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

// The open document at `uri`, or NULL.
const LspDocument *lsp_document(const LspSession *s, const char *uri);

/* Reads framed messages from `in` until `exit` or end of input, writing replies
 * to `out`. Returns the process exit code. */
i32 lsp_run(FILE *in, FILE *out);
