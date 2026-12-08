#pragma once

#include "str.h"
#include "types.h"

// Preprocesses manifest text; *output_str is malloc'd and the caller frees it.
Result preprocess_str(const char *input_str, char **output_str);
// Preprocesses the manifest at input_path; *out_text is malloc'd and the caller frees it.
Result preprocess_file(const char *input_path, char **out_text);
// Preprocesses the manifest at input_path, writing the C to output_path.
Result preprocess(const char *input_path, const char *output_path);

/* Reads the included manifest at `path` into *out, which must outlive the
 * preprocessing. */
typedef Result (*ManifestReadFn)(void *ctx, const char *path, const char **out);

typedef struct {
	ManifestReadFn read; // NULL reads included manifests from disk
	void		  *ctx;
	// For checking a manifest rather than building it.
	bool project_optional; // a manifest without a Project, such as a lone mod.nour, is fine
	bool include_errors_inline; // an unreadable include becomes an `#error` on its line
} PreprocessOptions;

/* Preprocesses `text`, the manifest at `source_name`; *out_text is malloc'd and
 * the caller frees it. */
Result preprocess_manifest(
	const char *source_name, const char *text, const PreprocessOptions *opt, char **out_text
);

// Whether the trimmed line can close a `script { }` body: `}`, `};`, `},` or `} },`.
bool script_closing_line(StrView trimmed);
// The width of the whitespace that starts `line`; a body closes no deeper than its `script`.
usize script_indent(const char *line);
