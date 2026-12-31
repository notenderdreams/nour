#include "schema.h"

#include <nour.h>
#include <stddef.h>

#define FIELD(Kind, field, type, doc) {#field, type, doc, offsetof(Kind, field)}
#define COUNT(arr)					  (sizeof(arr) / sizeof((arr)[0]))

// Fields several kinds share, worded once.
#define DOC_SOURCES	 "Source files to compile. Globs such as \"src/*.c\" match many."
#define DOC_INCLUDES "Include directories for this target's own sources."
#define DOC_DEFINES	 "Preprocessor definitions, such as \"NAME\" or \"NAME=value\"."
#define DOC_MODS	 "Modules whose sources and includes are compiled in."
#define DOC_STANDARD "The C standard of its .c sources, such as \"c11\". Defaults to the Project's."
#define DOC_CFLAGS	 "Extra compiler flags."
#define DOC_LDFLAGS	 "Extra linker flags."
#define DOC_SYSTEM	 "pkg-config modules, such as \"zlib >= 1.2\"."

static const SchemaField module_fields[] = {
	FIELD(Module, sources, "string list", DOC_SOURCES),
	FIELD(
		Module, includes, "string list",
		"Include directories, given to every target that uses this module."
	),
	FIELD(Module, mods, "Module list", "Further modules compiled in with this one."),
};

#define DOC_BEFORE "Actions run before the target builds."
#define DOC_AFTER  "Actions run after the target links."

static const SchemaField executable_fields[] = {
	FIELD(Executable, root, "string", "The file with main(). Defaults to src/main.c, then main.c."),
	FIELD(Executable, sources, "string list", DOC_SOURCES),
	FIELD(Executable, includes, "string list", DOC_INCLUDES),
	FIELD(Executable, defines, "string list", DOC_DEFINES),
	FIELD(Executable, mods, "Module list", DOC_MODS),
	FIELD(Executable, std, "string", DOC_STANDARD),
	FIELD(
		Executable, warnings, "integer", "Warning level, from 1 to 3. Zero inherits the default."
	),
	FIELD(Executable, cflags, "string list", DOC_CFLAGS),
	FIELD(Executable, ldflags, "string list", DOC_LDFLAGS),
	FIELD(Executable, system, "string list", DOC_SYSTEM),
	FIELD(Executable, deps, "target list", "Libraries to link."),
	FIELD(Executable, before, "Action list", DOC_BEFORE),
	FIELD(Executable, after, "Action list", DOC_AFTER),
};

static const SchemaField library_fields[] = {
	FIELD(Library, type, "STATIC or SHARED", "Whether to build a static or a shared library."),
	FIELD(
		Library, path, "string",
		"A prebuilt .a, .so, .so.<version> or .dylib, used instead of building."
	),
	FIELD(
		Library, from, "Git",
		"The fetched repository its sources, includes and path are relative to."
	),
	FIELD(
		Library, import, "string",
		"The export of .from's own project.nour this stands for. Set by import()."
	),
	FIELD(Library, sources, "string list", DOC_SOURCES " With none, the library is header-only."),
	FIELD(Library, includes, "string list", DOC_INCLUDES),
	FIELD(Library, mods, "Module list", DOC_MODS),
	FIELD(
		Library, public_includes, "string list",
		"Include directories also given to targets that depend on this library."
	),
	FIELD(Library, defines, "string list", DOC_DEFINES),
	FIELD(
		Library, public_defines, "string list",
		"Definitions also given to targets that depend on this library."
	),
	FIELD(Library, std, "string", DOC_STANDARD),
	FIELD(Library, warnings, "integer", "Warning level, from 1 to 3. Zero inherits the default."),
	FIELD(Library, cflags, "string list", DOC_CFLAGS),
	FIELD(Library, ldflags, "string list", DOC_LDFLAGS),
	FIELD(Library, system, "string list", DOC_SYSTEM),
	FIELD(Library, deps, "target list", "Libraries this library depends on."),
	FIELD(Library, before, "Action list", DOC_BEFORE),
	FIELD(Library, after, "Action list", DOC_AFTER),
};

static const SchemaField test_fields[] = {
	FIELD(
		Test, sources, "string list",
		"Test files. Each file matched builds into its own test binary."
	),
	FIELD(Test, includes, "string list", DOC_INCLUDES),
	FIELD(Test, defines, "string list", DOC_DEFINES),
	FIELD(Test, mods, "Module list", "Modules compiled into every binary of this test."),
	FIELD(Test, std, "string", DOC_STANDARD),
	FIELD(Test, warnings, "integer", "Warning level, from 1 to 3. Zero inherits the default."),
	FIELD(Test, cflags, "string list", DOC_CFLAGS),
	FIELD(Test, ldflags, "string list", DOC_LDFLAGS),
	FIELD(Test, system, "string list", DOC_SYSTEM),
	FIELD(
		Test, deps, "target list",
		"Libraries, or executables to test: an executable gives its sources and modules, minus its root."
	),
	FIELD(
		Test, data, "string",
		"Working directory of the test binaries, also passed as NOUR_TEST_DATA."
	),
};

static const SchemaField profile_fields[] = {
	FIELD(Profile, cflags, "string list", "Compiler flags for every compile under this profile."),
	FIELD(Profile, ldflags, "string list", "Linker flags for every link under this profile."),
	FIELD(
		Profile, defines, "string list",
		"Preprocessor definitions for every compile under this profile."
	),
};

static const SchemaField git_fields[] = {
	FIELD(Git, url, "string", "Any url git can fetch. Set by github() or git()."),
	FIELD(Git, rev, "string", "A tag, branch or full commit. Set by github() or git()."),
};

static const SchemaField toolchain_fields[] = {
	FIELD(
		Toolchain, cc, "string",
		"The cross compiler. Without it, the Project's .cc, else clang when .target is set."
	),
	FIELD(Toolchain, ar, "string", "The archiver for static libraries. Defaults to \"ar\"."),
	FIELD(
		Toolchain, target, "string",
		"The machine to build for, as a triple such as \"aarch64-linux-gnu\"."
	),
	FIELD(
		Toolchain, sysroot, "string",
		"The target system's headers and libraries, relative to the project."
	),
	FIELD(Toolchain, cflags, "string list", "Compiler flags for every compile and link."),
	FIELD(Toolchain, ldflags, "string list", "Linker flags for every link."),
};

static const SchemaField project_fields[] = {
	FIELD(Project, version, "string", "Project version. Defaults to \"0.1.0\"."),
	FIELD(Project, cc, "string", "The C compiler. Defaults to \"cc\"."),
	FIELD(
		Project, std, "string", "The C standard for every target that sets none, such as \"c11\"."
	),
	FIELD(
		Project, build_dir, "string",
		"Where outputs go, under <build_dir>/<profile>. Defaults to \"build\"."
	),
	FIELD(Project, warnings, "integer", "Warning level, from 1 to 3. Zero inherits the default."),
	FIELD(Project, targets, "target list", "Executables and libraries that nour build builds."),
	FIELD(
		Project, exports, "Library list",
		"What others may import. Every library in .targets when not set."
	),
	FIELD(
		Project, tests, "Test list",
		"Set by Nour to every Test declared. List some to run only those."
	),
};

static const SchemaKind kinds[] = {
	{"Executable", "A program, built from its sources and linked with its deps.", executable_fields,
	 COUNT(executable_fields)},
	{"Library", "A static or shared library, or a prebuilt one named by .path.", library_fields,
	 COUNT(library_fields)},
	{"Module", "A set of sources and include directories that targets pull in with .mods.",
	 module_fields, COUNT(module_fields)},
	{"Test",
	 "Tests that nour test builds and runs. Each source matched builds into its own test binary.",
	 test_fields, COUNT(test_fields)},
	{"Profile",
	 "Flags for a whole build, chosen by name with --profile. A profile named debug or release "
	 "replaces the built-in flags for that name.",
	 profile_fields, COUNT(profile_fields)},
	{"Action",
	 "A step of shell, or of the program its #! line names, written as "
	 "script(options) { body }. Options: needs, makes, only, after, in and env.",
	 NULL, 0},
	{"Git",
	 "A git repository that Libraries build from with .from, written as "
	 "github(\"owner/repo\", rev) or git(url, rev). Its commit is pinned in nour.lock.",
	 git_fields, COUNT(git_fields)},
	{"Toolchain",
	 "A machine to build for, chosen by name with --toolchain. Needs a target or a cc. Outputs "
	 "go to <build_dir>/<toolchain>/<profile>.",
	 toolchain_fields, COUNT(toolchain_fields)},
	{"Project", "The project: its version, compiler, build directory, targets and tests.",
	 project_fields, COUNT(project_fields)},
};

const SchemaKind *schema_kinds(usize *out_count)
{
	*out_count = COUNT(kinds);
	return kinds;
}

const SchemaKind *schema_kind(StrView name)
{
	for (usize i = 0; i < COUNT(kinds); i++) {
		if (sv_eq_cstr(name, kinds[i].name)) {
			return &kinds[i];
		}
	}
	return NULL;
}

const SchemaField *schema_field(const SchemaKind *kind, StrView name)
{
	for (usize i = 0; kind && i < kind->n_fields; i++) {
		if (sv_eq_cstr(name, kind->fields[i].name)) {
			return &kind->fields[i];
		}
	}
	return NULL;
}
