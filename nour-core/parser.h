#pragma once

#include "types.h"

// Preprocesses manifest text; *output_str is malloc'd and the caller frees it.
Result preprocess_str(const char *input_str, char **output_str);
// Preprocesses the manifest at input_path; *out_text is malloc'd and the caller frees it.
Result preprocess_file(const char *input_path, char **out_text);
// Preprocesses the manifest at input_path, writing the C to output_path.
Result preprocess(const char *input_path, const char *output_path);
