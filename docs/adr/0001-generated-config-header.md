# Project metadata reaches C code through a generated header

Nour writes `<nour/config.h>` per target and profile with the package name,
version and its parts, the target name, and `NOUR_PROFILE_<NAME>`. Cargo
instead sets `CARGO_PKG_*` environment variables, but Rust reads those at
compile time with `env!()`; C has no equivalent, so the alternative here was
passing the values as `-D` flags. We kept the header because the object cache
keys on compile flags: a `-D` value would rebuild every object on a version
bump, while the header rebuilds only the sources that include it. The macros
are available through an explicit include, and the generated compilation
database records the header's include directory for editors.

The built-in release profile sets `NDEBUG` to disable assertions. A declared
profile supplies its own flags and defines. `NOUR_PROFILE_<NAME>` gives code
the selected profile even when the profile supplies no flags.
