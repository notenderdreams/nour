#include "cmd.h"
#include "dispatch.h"
#include "types.h"

#include <nour/config.h>

#ifdef _WIN32
#include "win_utf.h"

i32 wmain(i32 argc, wchar_t **wide)
{
	arena_scratch(a, 4096);
	char **argv = arena_alloc(&a, (argc + 1) * sizeof(*argv));
	bool forwarded = false;
	for (i32 i = 0; i < argc; ++i) {
		argv[i] = win_utf8(&a, wide[i]);
		if (!forwarded && i > 0 && (!strcmp(argv[i - 1], "-C") || !strcmp(argv[i - 1], "--dir"))) {
			for (char *p = argv[i]; *p; ++p) {
				if (*p == '\\')
					*p = '/';
			}
		}
		forwarded |= !strcmp(argv[i], "--");
	}
	argv[argc] = NULL;
#else
i32 main(i32 argc, char **argv)
{
#endif
	CLI cli = {
		.name		 = "nour",
		.version	 = NOUR_PKG_VERSION,
		.description = "A fast, zero-dependency C build system.",
		.commands =
			{&new_cmd, &init_cmd, &build_cmd, &run_cmd, &test_cmd, &clean_cmd, &gc_cmd, &lsp_cmd,
			 &actions_cmd, &update_cmd, &add_cmd, CMD_END},
		.fallback = &action_cmd,
	};

	return dispatch(&cli, argc, argv);
}
