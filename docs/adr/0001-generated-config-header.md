# Project metadata reaches C code through a generated header

Nour writes `<nour/config.h>` per target and profile with the package name,
version and its parts, the target name, and `NOUR_PROFILE_<NAME>`. Cargo
instead sets `CARGO_PKG_*` environment variables, but Rust reads those at
compile time with `env!()`; C has no equivalent, so the alternative here was
passing the values as `-D` flags. We kept the header because the object cache
keys on compile flags: a `-D` value would rebuild every object on a version
bump, while the header rebuilds only the sources that include it. It is also
opt-in, so the macros never reach code that does not ask for them, and editors
resolve it without a `compile_commands.json`.

The header holds only what Cargo exposes. Debug and release are told apart by
`NDEBUG`, not Nour macros. `NOUR_PROFILE_<NAME>` stays because a custom profile
carries no compiler flags, so the macro is the only way code can see it.
