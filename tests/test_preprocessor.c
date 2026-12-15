#include "test.h"
#include "support.h"
#include "parser.h"
#include "arena.h"
#include <sys/stat.h>

TEST(Preprocessor, root_rewritten_in_included_manifest)
{
	TMPDIR_AUTO(td);

	// A manifest included from a subdirectory: its scalar `.root` must be
	// rewritten to stay relative to the top-level project, exactly like
	// .sources/.includes arrays already are.
	write_test_file(td.path, "sub/mod.nour", "Executable app = {\n    .root = \"main.c\",\n};\n");
	write_test_file(
		td.path, "project.nour", "#include \"sub/mod.nour\"\nProject P = { .targets = { &app } };\n"
	);

	arena_scratch(a, 4096);
	const char *in_path = rnstr_sprintf(&a, "%s/project.nour", td.path);
	const char *out_path = rnstr_sprintf(&a, "%s/out.c", td.path);

	ASSERT_RESULT_OK(preprocess(in_path, out_path));

	char content[8192] = {0};
	FILE *f = fopen(out_path, "r");
	ASSERT_NOT_NULL(f);
	defer(fclose, f);
	usize n = fread(content, 1, sizeof(content) - 1, f);
	content[n] = '\0';

	ASSERT_STR_CONTAINS(content, ".root = \"sub/main.c\",");
}

TEST(Preprocessor, test_paths_rewritten_in_included_manifest)
{
	TMPDIR_AUTO(td);

	write_test_file(
		td.path, "sub/mod.nour",
		"Test unit = {\n    .sources = { \"t/*.c\" },\n    .data = \"fixtures\",\n};\n"
	);
	write_test_file(
		td.path, "project.nour", "#include \"sub/mod.nour\"\nProject P = { .tests = { &unit } };\n"
	);

	arena_scratch(a, 4096);
	const char *in_path = rnstr_path(&a, td.path, "project.nour", NULL);
	char *out __attribute__((cleanup(tf_free_str))) = NULL;
	ASSERT_RESULT_OK(preprocess_file(in_path, &out));

	ASSERT_STR_CONTAINS(out, "\"sub/t/*.c\"");
	ASSERT_STR_CONTAINS(out, ".data = \"sub/fixtures\",");
}

TEST(Preprocessor, test_declaration)
{
	ASSERT_PREPROCESS(
		"Executable app = { .root = \"src/main.c\", .sources = { \"src/*.c\" } };\n"
		"Test unit = {\n"
		"    .sources = { \"tests/test_*.c\" },\n"
		"    .deps = { &app },\n"
		"    .data = \"tests/fixtures\",\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"    .tests = { &unit },\n"
		"};\n",
		".kind = T_TEST,", ".name = \"unit\",", "(const char*[]){ \"tests/test_*.c\" , NULL }",
		".deps = (void*[]){ &app , NULL }", ".data = \"tests/fixtures\",",
		".tests = (void*[]){ &unit , NULL }"
	);
}

TEST(Preprocessor, one_line_test_declaration)
{
	ASSERT_PREPROCESS(
		"Test unit = { .sources = { \"t/*.c\" }, .data = \"d\" };\n"
		"Project P = { .tests = { &unit } };\n",
		".kind = T_TEST,", ".name = \"unit\",", "(const char*[]){ \"t/*.c\" , NULL }",
		".data = \"d\","
	);
}

TEST(Preprocessor, invalid_test_name_rejected)
{
	ASSERT_PREPROCESS_ERR("Test my-tests = { .sources = { \"t/*.c\" } };\nProject P = { };\n");
}

TEST(Preprocessor, invalid_declaration_name_rejected)
{
	char *out __attribute__((cleanup(tf_free_str))) = NULL;

	Result res = preprocess_str(
		"Executable my-app = {\n"
		"    .root = \"src/main.c\",\n"
		"};\n"
		"Project BadName = { .targets = { &app } };\n",
		&out
	);
	ASSERT_FALSE(res.ok);
	ASSERT_TRUE(res.error != NULL);
	ASSERT_STR_CONTAINS(res.error, "invalid declaration name 'my-app'");
	result_free(&res);
}

TEST(Preprocessor, long_lines_not_truncated)
{
	// A path-array line far beyond the old 1024-byte fgets buffer must be
	// processed whole instead of being split mid-string-literal.
	char input[16384];
	usize used = 0;
	used += (usize)snprintf(
		input + used, sizeof(input) - used, "Executable app = {\n    .sources = { "
	);
	for (int i = 0; i < 60; ++i) {
		used += (usize)snprintf(
			input + used, sizeof(input) - used, "\"very/long/path/segment%02d/file.c\", ", i
		);
	}
	ASSERT_TRUE(
		snprintf(
			input + used, sizeof(input) - used,
			"NULL },\n};\nProject LongLine = { .targets = { &app } };\n"
		) >= 0
	);

	char *out __attribute__((cleanup(tf_free_str))) = NULL;
	ASSERT_RESULT_OK(preprocess_str(input, &out));
	ASSERT_NOT_NULL(out);
	ASSERT_STR_CONTAINS(out, "segment59/file.c");
	ASSERT_STR_CONTAINS(out, "NULL }");
}

TEST(Preprocessor, simple_executable)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .sources = { \"src/main.c\" },\n"
		"};\n"
		"Project SimpleProj = {\n"
		"    .targets = { &app },\n"
		"};\n",
		".kind = T_EXECUTABLE,", ".name = \"app\",", "(const char*[]){ \"src/main.c\" , NULL }",
		".name = \"SimpleProj\",", "(void*[]){ &app , NULL }",
		"Project *nour_get_project(void) { SimpleProj.profiles = nour_profiles; SimpleProj.actions = nour_actions; SimpleProj.gits = nour_gits; SimpleProj.toolchains = nour_toolchains; SimpleProj.libraries = nour_libraries; if (!SimpleProj.tests) SimpleProj.tests = nour_tests; return &SimpleProj; }"
	);
}

TEST(Preprocessor, executable_with_root)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .root = \"src/main.c\",\n"
		"    .sources = { \"src/utils.c\" },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		".kind = T_EXECUTABLE,", ".name = \"app\",", ".root = \"src/main.c\",",
		"(const char*[]){ \"src/utils.c\" , NULL }"
	);
}

TEST(Preprocessor, library_and_deps)

{
	ASSERT_PREPROCESS(
		"Library math = {\n"
		"    .type = STATIC,\n"
		"    .sources = { \"src/math.c\" },\n"
		"};\n"
		"Executable app = {\n"
		"    .sources = { \"src/main.c\" },\n"
		"    .deps = { &math },\n"
		"};\n"
		"Project LibProj = {\n"
		"    .targets = { &math, &app },\n"
		"};\n",
		".kind = T_LIBRARY,", ".name = \"math\",", ".deps = (void*[]){ &math , NULL }",
		"(void*[]){ &math, &app , NULL }"
	);
}

TEST(Preprocessor, multiline_array)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .cflags = {\n"
		"        \"-Wall\",\n"
		"        \"-O2\"\n"
		"    },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		"(const char*[]){\n", "NULL\n\t}"
	);
}

TEST(Preprocessor, empty_array)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .defines = {},\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		"(const char*[]){ NULL }"
	);
}

TEST(Preprocessor, trailing_comma)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .sources = { \"src/main.c\", },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		"(const char*[]){ \"src/main.c\",", "NULL }"
	);
}

TEST(Preprocessor, comments)
{
	ASSERT_PREPROCESS(
		"// Comment above\n"
		"Executable app = {\n"
		"    // Comment inside struct\n"
		"    .sources = { \"main.c\" },\n"
		"};\n"
		"// Comment between declarations\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		"// Comment above\n", "// Comment inside struct\n", "// Comment between declarations\n"
	);
}

TEST(Preprocessor, string_with_braces)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"    .defines = { \"BRACE_STR=\\\"{hello}\\\"\" },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		"BRACE_STR"
	);
}

TEST(Preprocessor, error_missing_project)
{
	ASSERT_PREPROCESS_ERR(
		"Executable app = {\n"
		"    .sources = { \"src/main.c\" },\n"
		"};\n"
	);
}

TEST(Preprocessor, error_unclosed_array)
{
	ASSERT_PREPROCESS_ERR(
		"Executable app = {\n"
		"    .sources = {\n"
		"        \"src/main.c\"\n"
		";\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n"
	);
}

TEST(Preprocessor, module_and_mods)
{
	ASSERT_PREPROCESS(
		"Module core = {\n"
		"    .sources = { \"core/a.c\" },\n"
		"    .includes = { \"core\" },\n"
		"};\n"
		"Executable app = {\n"
		"    .sources = { \"src/main.c\" },\n"
		"    .mods = { &core },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n",
		".name = \"core\",", ".mods = (Module*[]){ &core , NULL }"
	);
}

TEST(Preprocessor, include_multifile_nour)
{
	TMPDIR_AUTO(td);

	char sub_dir[512];
	snprintf(sub_dir, sizeof(sub_dir), "%s/core", td.path);
	mkdir(sub_dir, 0755);

	char mod_path[512];
	snprintf(mod_path, sizeof(mod_path), "%s/core/mod.nour", td.path);
	{
		FILE *mf = fopen(mod_path, "w");
		ASSERT_NOT_NULL(mf);
		defer(fclose, mf);
		fputs("Module core = {\n    .sources = { \"*.c\" },\n};\n", mf);
	}

	char main_path[512];
	snprintf(main_path, sizeof(main_path), "%s/project.nour", td.path);
	{
		FILE *pf = fopen(main_path, "w");
		ASSERT_NOT_NULL(pf);
		defer(fclose, pf);
		fputs(
			"#include \"core/mod.nour\"\n"
			"Executable app = {\n"
			"    .mods = { &core },\n"
			"};\n"
			"Project P = {\n"
			"    .targets = { &app },\n"
			"};\n",
			pf
		);
	}

	char out_path[512];
	snprintf(out_path, sizeof(out_path), "%s/out.c", td.path);

	Result res = preprocess(main_path, out_path);
	ASSERT_RESULT_OK(res);

	FILE *out_f = fopen(out_path, "r");
	ASSERT_NOT_NULL(out_f);
	defer(fclose, out_f);
	char buf[16384];
	usize n = fread(buf, 1, sizeof(buf) - 1, out_f);
	buf[n] = '\0';

	ASSERT_TRUE(strstr(buf, "// ─────────────────── core/mod.nour ───────────────────") != NULL);
	ASSERT_TRUE(strstr(buf, "// ─────────────────── project.nour ───────────────────") != NULL);
	ASSERT_TRUE(strstr(buf, ".name = \"core\"") != NULL);
	ASSERT_TRUE(strstr(buf, "\"core/*.c\"") != NULL);
	ASSERT_TRUE(strstr(buf, ".mods = (Module*[]){ &core , NULL }") != NULL);
	ASSERT_TRUE(strstr(buf, "Project *nour_get_project(void)") != NULL);
}

TEST(Preprocessor, include_nested_modules)
{
	TMPDIR_AUTO(td);

	char dir_core[512], dir_sub[512], dir_deep[512];
	snprintf(dir_core, sizeof(dir_core), "%s/core", td.path);
	snprintf(dir_sub, sizeof(dir_sub), "%s/core/sub", td.path);
	snprintf(dir_deep, sizeof(dir_deep), "%s/core/sub/deep", td.path);
	mkdir(dir_core, 0755);
	mkdir(dir_sub, 0755);
	mkdir(dir_deep, 0755);

	// 1. core/sub/deep/mod.nour
	char deep_mod_path[512];
	snprintf(deep_mod_path, sizeof(deep_mod_path), "%s/core/sub/deep/mod.nour", td.path);
	{
		FILE *df = fopen(deep_mod_path, "w");
		ASSERT_NOT_NULL(df);
		defer(fclose, df);
		fputs("Module deep = {\n    .sources = { \"*.c\" },\n    .includes = { \".\" },\n};\n", df);
	}

	// 2. core/sub/mod.nour (includes deep/mod.nour)
	char sub_mod_path[512];
	snprintf(sub_mod_path, sizeof(sub_mod_path), "%s/core/sub/mod.nour", td.path);
	{
		FILE *sf = fopen(sub_mod_path, "w");
		ASSERT_NOT_NULL(sf);
		defer(fclose, sf);
		fputs(
			"#include \"deep/mod.nour\"\n"
			"Module sub = {\n"
			"    .sources = { \"*.c\" },\n"
			"    .includes = { \".\" },\n"
			"    .mods = { &deep },\n"
			"};\n",
			sf
		);
	}

	// 3. core/mod.nour (includes sub/mod.nour)
	char core_mod_path[512];
	snprintf(core_mod_path, sizeof(core_mod_path), "%s/core/mod.nour", td.path);
	{
		FILE *cf = fopen(core_mod_path, "w");
		ASSERT_NOT_NULL(cf);
		defer(fclose, cf);
		fputs(
			"#include \"sub/mod.nour\"\n"
			"Module core = {\n"
			"    .sources = { \"*.c\" },\n"
			"    .includes = { \".\", \"../include\" },\n"
			"    .mods = { &sub },\n"
			"};\n",
			cf
		);
	}

	// 4. project.nour (includes core/mod.nour)
	char main_path[512];
	snprintf(main_path, sizeof(main_path), "%s/project.nour", td.path);
	{
		FILE *pf = fopen(main_path, "w");
		ASSERT_NOT_NULL(pf);
		defer(fclose, pf);
		fputs(
			"#include \"core/mod.nour\"\n"
			"Executable app = {\n"
			"    .sources = { \"src/main.c\" },\n"
			"    .mods = { &core },\n"
			"};\n"
			"Project NestedProj = {\n"
			"    .targets = { &app },\n"
			"};\n",
			pf
		);
	}

	char out_path[512];
	snprintf(out_path, sizeof(out_path), "%s/out.c", td.path);

	Result res = preprocess(main_path, out_path);
	ASSERT_RESULT_OK(res);

	FILE *out_f = fopen(out_path, "r");
	ASSERT_NOT_NULL(out_f);
	defer(fclose, out_f);
	char buf[32768];
	usize n = fread(buf, 1, sizeof(buf) - 1, out_f);
	buf[n] = '\0';

	// Check banners
	ASSERT_TRUE(
		strstr(buf, "// ─────────────────── core/sub/deep/mod.nour ───────────────────") != NULL
	);
	ASSERT_TRUE(
		strstr(buf, "// ─────────────────── core/sub/mod.nour ───────────────────") != NULL
	);
	ASSERT_TRUE(strstr(buf, "// ─────────────────── core/mod.nour ───────────────────") != NULL);
	ASSERT_TRUE(strstr(buf, "// ─────────────────── project.nour ───────────────────") != NULL);
	ASSERT_TRUE(strstr(buf, "// ─────────────────── Entrypoint ───────────────────") != NULL);

	// Check computed paths for deep
	ASSERT_TRUE(strstr(buf, "\"core/sub/deep/*.c\"") != NULL);
	ASSERT_TRUE(strstr(buf, "\"core/sub/deep\"") != NULL);

	// Check computed paths for sub
	ASSERT_TRUE(strstr(buf, "\"core/sub/*.c\"") != NULL);
	ASSERT_TRUE(strstr(buf, "\"core/sub\"") != NULL);

	// Check computed paths for core
	ASSERT_TRUE(strstr(buf, "\"core/*.c\"") != NULL);
	ASSERT_TRUE(strstr(buf, "\"core/../include\"") != NULL);

	// Check entrypoint function
	ASSERT_TRUE(
		strstr(
			buf,
			"Project *nour_get_project(void) { NestedProj.profiles = nour_profiles; NestedProj.actions = nour_actions; NestedProj.gits = nour_gits; NestedProj.toolchains = nour_toolchains; NestedProj.libraries = nour_libraries; if (!NestedProj.tests) NestedProj.tests = nour_tests; return &NestedProj; }"
		) != NULL
	);
}

/* A declaration written on one line must preprocess exactly like the same one
 * spread over several lines, which is the form the preprocessor always handled. */
static void assert_same_output(const char *one_line, const char *multi_line)
{
	char *a __attribute__((cleanup(tf_free_str))) = NULL;
	char *b __attribute__((cleanup(tf_free_str))) = NULL;
	ASSERT_RESULT_OK(preprocess_str(one_line, &a));
	ASSERT_RESULT_OK(preprocess_str(multi_line, &b));
	drop_line_markers(a);
	drop_line_markers(b);
	ASSERT_STR_EQ(a, b);
}

TEST(Preprocessor, one_line_declaration_matches_the_multiline_form)
{
	assert_same_output(
		"Library nums = { .type = STATIC, .sources = { \"src/*.c\" } };\n"
		"Project P = { .targets = { &nums } };\n",

		"Library nums = {\n"
		"    .type = STATIC,\n"
		"    .sources = { \"src/*.c\" },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &nums },\n"
		"};\n"
	);
}

TEST(Preprocessor, one_line_fields_with_commas_and_braces_in_strings)
{
	assert_same_output(
		"Executable app = { .root = \"a,b}.c\", .defines = { \"X=1,2\", \"Y\" }, .deps = { &lib } };\n"
		"Project P = { .targets = { &app } };\n",

		"Executable app = {\n"
		"    .root = \"a,b}.c\",\n"
		"    .defines = { \"X=1,2\", \"Y\" },\n"
		"    .deps = { &lib },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n"
	);
}

TEST(Preprocessor, declaration_that_starts_on_the_first_line_and_continues)
{
	assert_same_output(
		"Library nums = { .type = STATIC,\n"
		"    .sources = {\n"
		"        \"a.c\",\n"
		"        \"b.c\"\n"
		"    },\n"
		"};\n"
		"Project P = { .targets = { &nums } };\n",

		"Library nums = {\n"
		"    .type = STATIC,\n"
		"    .sources = {\n"
		"        \"a.c\",\n"
		"        \"b.c\"\n"
		"    },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &nums },\n"
		"};\n"
	);
}

/* A marker comes only where the generated C stops counting lines like the
 * source: after added fields, inside a split one-line declaration, and on
 * entering and leaving an included manifest. */
TEST(Preprocessor, line_markers_map_output_to_manifest_lines)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	write_test_file(td.path, "core/mod.nour", "Module core = { .sources = { \"*.c\" } };\n");
	write_test_file(
		td.path, "project.nour",
		"#include \"core/mod.nour\"\n"
		"Executable app = {\n"
		"    .mods = { &core },\n"
		"};\n"
		"Project P = {\n"
		"    .targets = { &app },\n"
		"};\n"
	);
	const char *project = rnstr_path(&a, td.path, "project.nour", NULL);
	const char *mod = rnstr_path(&a, td.path, "core/mod.nour", NULL);

	char *out __attribute__((cleanup(tf_free_str))) = NULL;
	ASSERT_RESULT_OK(preprocess_file(project, &out));

	// Both lines the one-line declaration became point back at line 1.
	ASSERT_STR_CONTAINS(out, rnstr_sprintf(&a, "#line 1 \"%s\"\nModule core = {\n", mod));
	ASSERT_STR_CONTAINS(out, rnstr_sprintf(&a, "#line 1 \"%s\"\n    .sources = ", mod));
	ASSERT_STR_CONTAINS(out, rnstr_sprintf(&a, "#line 2 \"%s\"\nExecutable app = {\n", project));
	// `.kind` and `.name` were added after line 2, so line 3 needs a marker.
	ASSERT_STR_CONTAINS(out, rnstr_sprintf(&a, "#line 3 \"%s\"\n    .mods = ", project));
	// Line 4 follows line 3 with nothing added between: no marker.
	ASSERT_TRUE(strstr(out, rnstr_sprintf(&a, "#line 4 \"%s\"", project)) == NULL);
	// The include directive itself writes nothing and gets no marker.
	ASSERT_TRUE(strstr(out, rnstr_sprintf(&a, "#line 1 \"%s\"", project)) == NULL);
}

TEST(Preprocessor, empty_and_multiline_declarations_are_untouched)
{
	assert_same_output(
		"Module m = {};\nProject P = { .targets = { &m } };\n",
		"Module m = {\n};\nProject P = {\n    .targets = { &m },\n};\n"
	);
}

TEST(Preprocessor, every_path_on_a_long_line_in_an_included_manifest_is_rewritten)
{
	TMPDIR_AUTO(td);

	// 100 sources on one line, well past any fixed-size table.
	char mod[8192];
	usize used = (usize)snprintf(mod, sizeof(mod), "Module m = {\n    .sources = { ");
	for (i32 i = 0; i < 100; ++i) {
		used += (usize)snprintf(mod + used, sizeof(mod) - used, "\"f%d.c\", ", i);
	}
	snprintf(mod + used, sizeof(mod) - used, "},\n};\n");
	write_test_file(td.path, "sub/mod.nour", mod);
	write_test_file(
		td.path, "project.nour", "#include \"sub/mod.nour\"\nProject P = { .targets = { &m } };\n"
	);

	arena_scratch(a, 4096);
	const char *in_path = rnstr_sprintf(&a, "%s/project.nour", td.path);
	const char *out_path = rnstr_sprintf(&a, "%s/out.c", td.path);
	ASSERT_RESULT_OK(preprocess(in_path, out_path));

	char content[16384] = {0};
	FILE *f = fopen(out_path, "r");
	ASSERT_NOT_NULL(f);
	defer(fclose, f);
	content[fread(content, 1, sizeof(content) - 1, f)] = '\0';

	ASSERT_STR_CONTAINS(content, "\"sub/f0.c\"");
	ASSERT_STR_CONTAINS(content, "\"sub/f99.c\"");
	ASSERT_TRUE(strstr(content, "\"f99.c\"") == NULL);
}

TEST(Preprocessor, action_is_named_and_found)
{
	ASSERT_PREPROCESS(
		"Action hello = script { echo hi };\n"
		"Project P = { };\n",
		"Action hello = {\n    .name = \"hello\",\n    .run = \"echo hi\\n\",\n};\n",
		"static Action *nour_actions[] = { &hello, NULL };", "P.actions = nour_actions;"
	);
}

TEST(Preprocessor, script_body_keeps_shell_text_and_drops_common_indent)
{
	ASSERT_PREPROCESS(
		"Action gen = script {\n"
		"\tout=$(date +%s) && echo \"${HOME}\" | tr 'a' 'b'\n"
		"\tcat <<EOF > notes\n"
		"\t  path\\with\\backslash ?\?=\n"
		"\n"
		"\tEOF\n"
		"};\n"
		"Project P = { };\n",
		"    .run =\n"
		"        \"out=$(date +%s) && echo \\\"${HOME}\\\" | tr 'a' 'b'\\n\"\n"
		"        \"cat <<EOF > notes\\n\"\n"
		"        \"  path\\\\with\\\\backslash \\?\?=\\n\"\n"
		"        \"\\n\"\n"
		"        \"EOF\\n\",\n"
		"};\n"
	);
}

TEST(Preprocessor, action_options_and_doc)
{
	ASSERT_PREPROCESS(
		"/// Generate C bindings\n"
		"/// from the schema\n"
		"Action gen = script(\n"
		"\tneeds: \"schema/*.json\", \"tools/gen.py\",\n"
		"\tmakes: \"src/gen.c\",\n"
		"\tonly:  debug, release,\n"
		"\tafter: fetch,\n"
		"\tin:    \"tools/\",\n"
		"\tenv:   \"A=1\", \"B={profile}\"\n"
		") {\n"
		"\tpython3 gen.py\n"
		"};\n"
		"Action fetch = script { true };\n"
		"Project P = { };\n",
		// Declared first, so `after:` may name one declared below.
		"extern Action gen;\nextern Action fetch;\n",
		"    .name = \"gen\",\n"
		"    .doc = \"Generate C bindings from the schema\",\n"
		"    .run = \"python3 gen.py\\n\",\n"
		"    .needs = (const char*[]){ \"schema/*.json\", \"tools/gen.py\", NULL },\n"
		"    .makes = (const char*[]){ \"src/gen.c\", NULL },\n"
		"    .only = (const char*[]){ \"debug\", \"release\", NULL },\n"
		"    .after = (Action*[]){ &fetch, NULL },\n"
		"    .in = \"tools/\",\n"
		"    .env = (const char*[]){ \"A=1\", \"B={profile}\", NULL },\n"
		"};\n"
	);
}

TEST(Preprocessor, inline_scripts_in_hooks)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"\t.root = \"main.c\",\n"
		"\t.before = { &gen, script { echo {a,b} } },\n"
		"\t.after = {\n"
		"\t\tscript(only: release) {\n"
		"\t\t\tstrip {out}\n"
		"\t\t},\n"
		"\t},\n"
		"};\n"
		"Project P = { .targets = { &app } };\n",
		".before = (Action*[]){ &gen, &(Action){ .run = \"echo {a,b}\\n\" } , NULL },",
		".after = (Action*[]){\n"
		"\t\t&(Action){ .run = \"strip {out}\\n\", .only = (const char*[]){ \"release\", NULL } },\n"
		"\t    NULL\n"
		"\t},",
		"static Action *nour_actions[] = { NULL };"
	);
}

TEST(Preprocessor, script_body_closes_on_a_line_that_also_closes_its_list)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"\t.root = \"main.c\",\n"
		"\t.after = { script {\n"
		"\t\tstrip {out}\n"
		"\t} },\n"
		"};\n"
		"Project P = { .targets = { &app } };\n",
		".after = (Action*[]){ &(Action){ .run = \"strip {out}\\n\" } , NULL },\n};"
	);
	ASSERT_PREPROCESS(
		"Executable app = { .root = \"main.c\", .before = { script {\n"
		"\techo hi\n"
		"}}};\n"
		"Project P = { .targets = { &app } };\n",
		".before = (Action*[]){ &(Action){ .run = \"echo hi\\n\" }, NULL },\n};"
	);
}

TEST(Preprocessor, brace_lines_indented_deeper_than_script_are_body_text)
{
	ASSERT_PREPROCESS(
		"Action gen = script {\n"
		"\tf() {\n"
		"\t\techo hi\n"
		"\t}\n"
		"\tf\n"
		"};\n"
		"Project P = { };\n",
		"    .run =\n"
		"        \"f() {\\n\"\n"
		"        \"\\techo hi\\n\"\n"
		"        \"}\\n\"\n"
		"        \"f\\n\",\n"
		"};\n"
	);
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"\t.root = \"main.c\",\n"
		"\t.after = {\n"
		"\t\tscript {\n"
		"\t\t\t#!/usr/bin/env python3\n"
		"\t\t\td = {\n"
		"\t\t\t\t\"a\": 1,\n"
		"\t\t\t};\n"
		"\t\t\tprint(d)\n"
		"\t\t},\n"
		"\t},\n"
		"};\n"
		"Project P = { .targets = { &app } };\n",
		"&(Action){ .run = \"#!/usr/bin/env python3\\n\" \"d = {\\n\" \"\\t\\\"a\\\": 1,\\n\" "
		"\"};\\n\" \"print(d)\\n\" }"
	);
}

TEST(Preprocessor, leading_blank_lines_of_a_body_are_dropped)
{
	ASSERT_PREPROCESS(
		"Action gen = script {\n"
		"\n"
		"\t\n"
		"\t#!/usr/bin/env python3\n"
		"\tprint(1)\n"
		"};\n"
		"Project P = { };\n",
		"    .run =\n"
		"        \"#!/usr/bin/env python3\\n\"\n"
		"        \"print(1)\\n\",\n"
		"};\n"
	);
}

TEST(Preprocessor, array_cast_follows_the_field_name_not_the_values)
{
	ASSERT_PREPROCESS(
		"Executable app = {\n"
		"\t.sources = { \"src/config.after.c\", \"src/x.deps.c\" },\n"
		"\t.includes = {\n"
		"\t\t\"gen/.before\", \"gen/.mods\",\n"
		"\t},\n"
		"};\n"
		"Project P = { .targets = { &app } };\n",
		".sources = (const char*[]){ \"src/config.after.c\", \"src/x.deps.c\" , NULL },",
		".includes = (const char*[]){"
	);
}

TEST(Preprocessor, one_line_target_with_an_inline_script)
{
	ASSERT_PREPROCESS(
		"Executable app = { .root = \"main.c\", .after = { script { echo a, b } } };\n"
		"Project P = { .targets = { &app } };\n",
		".after = (Action*[]){ &(Action){ .run = \"echo a, b\\n\" } , NULL }"
	);
}

static void expect_manifest_error(const char *manifest, const char *message)
{
	char *out __attribute__((cleanup(tf_free_str))) = NULL;
	Result res = preprocess_str(manifest, &out);
	ASSERT_FALSE(res.ok);
	ASSERT_STR_CONTAINS(res.error, message);
	result_free(&res);
}

TEST(Preprocessor, malformed_script_headers_name_their_line)
{
	expect_manifest_error(
		"Project P = { };\n\nAction a = script(needs: \"x\", nedes: \"y\") {\n\ttrue\n};\n",
		"syntax error in '<memory>' at line 3: unknown option 'nedes'"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script(\n\tneeds \"x\"\n) {\n\ttrue\n};\n",
		"at line 3: missing ':' after 'needs'"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script(needs: \"x\", makes \"y\") { true };\n",
		"at line 2: missing ':' after 'makes'"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script(after: \"b\") { true };\n",
		"at line 2: option 'after' takes names, not '\"b\"'"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script(in: \"a\", \"b\") { true };\n",
		"at line 2: option 'in' takes one folder"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script(after: b) { true };\n",
		"at line 2: 'after: b' names no action"
	);
	expect_manifest_error(
		"Project P = { };\nAction a = script {\n\ttrue\n",
		"at line 2: script body has no closing line"
	);
}

TEST(Preprocessor, git_is_named_found_and_declared_ahead)
{
	ASSERT_PREPROCESS(
		"Library fmt_lib = { .from = &fmt };\n"
		"Git fmt = github(\"fmtlib/fmt\", \"11.0.2\"); // pinned (see #12)\n"
		"Git foo = { .url = \"file:///x\", .rev = \"main\" };\n"
		"Project P = { };\n",
		"extern Git fmt;\nextern Git foo;\n",
		"Git fmt = {\n    .name = \"fmt\",\n    github(\"fmtlib/fmt\", \"11.0.2\"),\n};",
		"static Git *nour_gits[] = { &fmt, &foo, NULL };", "P.gits = nour_gits;"
	);
}

TEST(Preprocessor, import_is_a_library_declaration_and_exports_a_list)
{
	ASSERT_PREPROCESS(
		"Library core = import(foo, \"core\"); // theirs\n"
		"Git foo = github(\"x/foo\", \"v1\");\n"
		"Project P = { .targets = { &core }, .exports = { &core } };\n",
		"Library core = {\n    .kind = T_LIBRARY,\n    .name = \"core\",\n"
		"    import(foo, \"core\"),\n};",
		".exports = (void*[]){ &core , NULL }"
	);
}

TEST(Preprocessor, nour_call_is_the_same_declaration_as_import)
{
	ASSERT_PREPROCESS(
		"Git foo = github(\"x/foo\", \"v1\");\n"
		"Library core = nour(foo, \"core\");\n"
		"Executable nour = { .deps = { &core } };\n"
		"Project P = { .targets = { &core, &nour } };\n",
		"Library core = {\n    .kind = T_LIBRARY,\n    .name = \"core\",\n"
		"    nour(foo, \"core\"),\n};",
		"Executable nour = {"
	);
}

TEST(Preprocessor, toolchain_is_named_found_and_declared_ahead)
{
	ASSERT_PREPROCESS(
		"Executable app = { .sources = { \"a.c\" } };\n"
		"Toolchain pi = { .target = \"aarch64-linux-gnu\" };\n"
		"Project P = { };\n"
		"Toolchain win = { .cc = \"mingw-gcc\" };\n",
		"extern Toolchain pi;\nextern Toolchain win;\n", "Toolchain pi = {\n    .name = \"pi\",",
		"static Toolchain *nour_toolchains[] = { &pi, &win, NULL };",
		"P.toolchains = nour_toolchains;"
	);
}
