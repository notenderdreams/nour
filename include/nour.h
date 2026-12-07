#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct Target	  Target;
typedef struct Executable Executable;
typedef struct Library	  Library;
typedef struct Project	  Project;
typedef struct Module	  Module;
typedef struct Test		  Test;
typedef struct Profile	  Profile;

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
	const char **cflags;
	const char **ldflags;
	const char **system; // pkg-config modules, such as "zlib >= 1.2"
	void	   **deps;
};

struct Library {
	TargetKind	 kind;
	const char	*name;
	LibraryType	 type;
	const char	*path; // a prebuilt .a, .so, .so.<version> or .dylib, used instead of building
	const char **sources;
	const char **includes;
	Module	   **mods;
	const char **public_includes;
	const char **defines;
	const char **public_defines;
	const char **cflags;
	const char **ldflags;
	const char **system; // pkg-config modules, such as "zlib >= 1.2"
	void	   **deps;
};

// Each source matched by `sources` builds into its own test binary.
struct Test {
	TargetKind	 kind;
	const char	*name;
	const char **sources;
	const char **includes;
	const char **defines;
	Module	   **mods;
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

struct Project {
	const char *name;
	const char *version;
	const char *cc;
	const char *build_dir;
	void	  **targets;
	void	  **tests;
	Profile	  **profiles; // set by Nour to every Profile declared
};
