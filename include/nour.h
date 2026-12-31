#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Target	  Target;
typedef struct Executable Executable;
typedef struct Library	  Library;
typedef struct Project	  Project;
typedef struct Module	  Module;
typedef struct Test		  Test;
typedef struct Profile	  Profile;
typedef struct Action	  Action;
typedef struct Git		  Git;
typedef struct Recipe	  Recipe;
typedef struct Toolchain  Toolchain;

typedef enum {
	T_EXECUTABLE,
	T_LIBRARY,
	T_TEST,
} TargetKind;

typedef enum {
	STATIC,
	SHARED,
} LibraryType;

struct Target {
	TargetKind	kind;
	const char *name;
};

struct Module {
	const char	*name;
	const char **sources;
	const char **includes;
	Module	   **mods;
};

struct Executable {
	TargetKind	 kind;
	const char	*name;
	const char	*root;
	const char **sources;
	const char **includes;
	const char **defines;
	Module	   **mods;
	const char	*std; // of its C sources, such as "c11"
	int32_t		 warnings;
	const char **cflags;
	const char **ldflags;
	const char **system; // pkg-config modules, such as "zlib >= 1.2"
	void	   **deps;
	Action	   **before; // run before the target builds
	Action	   **after; // run after the target links
};

typedef enum {
	R_CMAKE,
	R_VCPKG,
} RecipeTool;

/* An external build Nour runs to make a prebuilt Library: CMake on its `.from`, or a
 * vcpkg package. Written in the manifest as `Library name = cmake(git_name, "file", ...);`
 * or `Library name = vcpkg("package", ...);`, never by hand: `.options`, `.pc` and
 * `.features` of the call land here, the other fields on the Library. */
struct Recipe {
	RecipeTool	 tool;
	const char	*lib; // the file to take from the install: "z" is libz.a
	const char **options; // for the configure step, after Nour's own
	// A vcpkg() Library: `.lib` is its package.
	const char	*pc; // the pkg-config module it installs, when not the package's name
	const char **features; // optional parts of the package
	bool		 resolved; // set by Nour once the Library's flags are filled in
};

struct Library {
	TargetKind	 kind;
	const char	*name;
	LibraryType	 type;
	const char	*path; // a prebuilt .a, .so, .so.<version> or .dylib, used instead of building
	Git			*from; // the fetched repository its paths are relative to
	const char	*import; // the export of .from's own project.nour this Library stands for
	Recipe		*recipe; // an external build of .from that fills .path and .public_includes
	const char **sources;
	const char **includes;
	Module	   **mods;
	const char **public_includes;
	const char **defines;
	const char **public_defines;
	const char	*std; // of its C sources, such as "c11"
	int32_t		 warnings;
	const char **cflags;
	const char **ldflags;
	const char **system; // pkg-config modules, such as "zlib >= 1.2"
	void	   **deps;
	Action	   **before; // run before the target builds
	Action	   **after; // run after the target links
	// Set by Nour on a Library that came from another manifest, for its config header.
	const Project *package;
	const char	  *package_target;
};

// Each source matched by `sources` builds into its own test binary.
struct Test {
	TargetKind	 kind;
	const char	*name;
	const char **sources;
	const char **includes;
	const char **defines;
	Module	   **mods;
	const char	*std; // of its C sources, such as "c11"
	int32_t		 warnings;
	const char **cflags;
	const char **ldflags;
	const char **system; // pkg-config modules, such as "zlib >= 1.2"
	void	   **deps;
	const char	*data;
};

// Flags for a whole build, chosen by name with --profile. A profile named
// `debug` or `release` replaces the built-in flags for that name.
struct Profile {
	const char	*name;
	const char **cflags;
	const char **ldflags;
	const char **defines;
};

// A step of shell (or of the program named by a `#!` first line), written in
// the manifest as `Action name = script(options) { body };`.
struct Action {
	const char	*name;
	const char	*doc; // the `///` comment above the declaration
	const char	*run; // the body
	const char **needs; // files it reads: it reruns when they change
	const char **makes; // files it writes: it reruns when one is missing
	const char **only; // profiles it runs in; every one when NULL
	Action	   **after; // actions that run first
	const char	*in; // folder it runs in; the project root when NULL
	const char **env; // "NAME=value" pairs set for it alone
};

/* A git repository Nour fetches into .nour/deps/<name>, written in the manifest
 * as `Git name = github("owner/repo", "rev");` or `git("url", "rev")`. `rev` is
 * a tag, branch or commit. */
struct Git {
	const char *name;
	const char *url;
	const char *rev;
};

// The fields of a Git; the preprocessor wraps them in the declaration's braces.
#define github(repo, rev_) .url = "https://github.com/" repo ".git", .rev = (rev_)
#define git(url_, rev_)	   .url = (url_), .rev = (rev_)

/* A Library that stands for one the repository's own project.nour exports,
 * written as `Library name = import(git_name, "export");`. */
#define import(git_, name_) .from = &(git_), .import = (name_)
// The same, named for the build system, beside `cmake()`.
#define nour(git_, name_) import(git_, name_)

/* The machine to build for, chosen with --toolchain. `target` is a clang triple;
 * a gcc cross compiler named by `cc` already knows its own. `sysroot` is
 * relative to the project. At least one of `target` and `cc` is required. */
struct Toolchain {
	const char	*name;
	const char	*cc;
	const char	*ar;
	const char	*target;
	const char	*sysroot;
	const char **cflags;
	const char **ldflags;
};

struct Project {
	const char *name;
	const char *version;
	const char *cc;
	const char *std; // of C sources, for targets that set none
	int32_t		warnings;
	const char *build_dir;
	void	  **targets;
	void	  **tests;
	void	  **exports; // Libraries others may import; every one in .targets when NULL
	Profile	  **profiles; // set by Nour to every Profile declared
	Action	  **actions; // set by Nour to every Action declared
	Git		  **gits; // set by Nour to every Git declared
	Toolchain **toolchains; // set by Nour to every Toolchain declared
	Library	  **libraries; // set by Nour to every Library declared
};
