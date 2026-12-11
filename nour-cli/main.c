#include "cmd.h"
#include "dispatch.h"
#include "types.h"

#include <nour/config.h>

i32 main(i32 argc, char **argv)
{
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
