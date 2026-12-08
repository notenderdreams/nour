#include "dispatch.h"
#include "arena.h"
#include "str.h"
#include "theme.h"
#include "ui.h"

#include <nour/config.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Flag *flag_find_sv(Flag *flags, StrView name)
{
	for (i32 i = 0; flags && flags[i].name; ++i) {
		if (sv_eq_cstr(name, flags[i].name))
			return &flags[i];
	}
	return NULL;
}

static Flag *flag_find(Flag *flags, const char *name)
{
	if (!name)
		return NULL;
	return flag_find_sv(flags, sv_fromc(name));
}

static Flag *flag_find_short(Flag *flags, char c)
{
	for (i32 i = 0; flags && flags[i].name; ++i) {
		if (flags[i].shorthand == c)
			return &flags[i];
	}
	return NULL;
}

static Command *find_cmd(Command **cmds, const char *name)
{
	for (i32 i = 0; cmds && cmds[i]; ++i) {
		if (strcmp(cmds[i]->name, name) == 0)
			return cmds[i];
		if (cmds[i]->alias && strcmp(cmds[i]->alias, name) == 0)
			return cmds[i];
	}
	return NULL;
}

static usize levenshtein_dist_sv(StrView s1, StrView s2)
{
	usize l1 = s1.len;
	usize l2 = s2.len;
	if (l1 == 0)
		return l2;
	if (l2 == 0)
		return l1;

	usize d[64][64];
	if (l1 >= 64)
		l1 = 63;
	if (l2 >= 64)
		l2 = 63;

	for (usize i = 0; i <= l1; ++i)
		d[i][0] = i;
	for (usize j = 0; j <= l2; ++j)
		d[0][j] = j;

	for (usize i = 1; i <= l1; ++i) {
		for (usize j = 1; j <= l2; ++j) {
			usize cost =
				(tolower((unsigned char)s1.data[i - 1]) == tolower((unsigned char)s2.data[j - 1])) ?
					0 :
					1;
			usize del = d[i - 1][j] + 1;
			usize ins = d[i][j - 1] + 1;
			usize sub = d[i - 1][j - 1] + cost;
			usize min = del < ins ? del : ins;
			d[i][j] = sub < min ? sub : min;
		}
	}
	return d[l1][l2];
}

static Command *find_closest_cmd(Command **cmds, const char *name)
{
	if (!cmds || !name)
		return NULL;
	Command *best = NULL;
	usize best_dist = (usize)-1;
	StrView name_sv = sv_fromc(name);

	for (i32 i = 0; cmds[i]; ++i) {
		usize d = levenshtein_dist_sv(name_sv, sv_fromc(cmds[i]->name));
		if (d < best_dist) {
			best_dist = d;
			best = cmds[i];
		}
	}

	usize threshold = name_sv.len <= 3 ? 1 : name_sv.len <= 6 ? 2 : 3;
	if (best_dist <= threshold)
		return best;
	return NULL;
}

static Flag *find_closest_flag_sv(Flag *flags, StrView name)
{
	if (!flags || sv_empty(name))
		return NULL;
	Flag *best = NULL;
	usize best_dist = (usize)-1;

	for (i32 i = 0; flags[i].name; ++i) {
		usize d = levenshtein_dist_sv(name, sv_fromc(flags[i].name));
		if (d < best_dist) {
			best_dist = d;
			best = &flags[i];
		}
	}

	usize threshold = name.len <= 3 ? 1 : name.len <= 6 ? 2 : 3;
	if (best_dist <= threshold)
		return best;
	return NULL;
}

static const char *flag_hint(const Flag *f)
{
	if (f->hint)
		return f->hint;
	if (f->type == FLAG_INT)
		return "<int>";
	if (f->type != FLAG_STR)
		return "";
	if (strcmp(f->name, "dir") == 0)
		return "<path>";
	if (strcmp(f->name, "target") == 0 || strcmp(f->name, "profile") == 0)
		return "<name>";
	return "<value>";
}

// Usage text starts in this column, or two spaces after a longer label.
static i32 usage_padding(usize label_len)
{
	i32 pad = 24 - (i32)label_len;
	return pad < 2 ? 2 : pad;
}

static void print_flag(const Flag *f)
{
	arena_scratch(a, 256);
	const char *hint = flag_hint(f);
	// Flags without a shorthand line up with the long names of those with one.
	const char *indent = f->shorthand ? "" : "    ";
	const char *names = f->shorthand ? rnstr_sprintf(&a, "-%c, --%s", f->shorthand, f->name) :
										   rnstr_sprintf(&a, "--%s", f->name);
	usize label_len = strlen(indent) + strlen(names) + (hint[0] ? strlen(hint) + 1 : 0);

	printf("  %s%s%s%s", indent, th.teal, names, th.reset);
	if (hint[0]) {
		printf(" %s%s%s", th.slate, hint, th.reset);
	}
	printf("%*s%s", usage_padding(label_len), "", f->usage ? f->usage : "");

	switch (f->type) {
	case FLAG_BOOL:
		if (f->val.b)
			printf(" %s(default: true)%s", th.slate, th.reset);
		break;
	case FLAG_STR:
		if (f->val.s && *f->val.s)
			printf(" %s(default: \"%s\")%s", th.slate, f->val.s, th.reset);
		break;
	case FLAG_INT:
		if (f->val.i)
			printf(" %s(default: %d)%s", th.slate, f->val.i, th.reset);
		break;
	}
	if (f->required)
		printf(" %s[required]%s", th.crimson, th.reset);
	printf("\n");
}

static void print_flags(Flag *flags, const char *header)
{
	if (!flags || !flags[0].name)
		return;
	printf("\n%s\n", header);
	for (i32 i = 0; flags[i].name; ++i) {
		print_flag(&flags[i]);
	}
}

static void print_global_flags(void)
{
	printf("\nFLAGS\n");
	printf("  %s-h, --help%s%*sShow help\n", th.teal, th.reset, 14, "");
	printf("  %s-V, --version%s%*sPrint version\n", th.teal, th.reset, 11, "");
}

// A command or subcommand line of the help.
static void print_entry(const char *label, const char *usage)
{
	printf(
		"  %s%s%s%*s%s\n", th.white, label, th.reset, usage_padding(strlen(label)), "",
		usage ? usage : ""
	);
}

static void help_cli(CLI *cli)
{
	ui_header(cli->version ? cli->version : NOUR_PKG_VERSION);

	printf("USAGE\n");
	printf("  $ %s [COMMAND] [OPTIONS]\n\n", cli->name);

	printf("COMMANDS\n");
	arena_scratch(a, 512);
	for (i32 i = 0; i < DISPATCH_MAX_COMMANDS && cli->commands[i]; ++i) {
		Command *cmd = cli->commands[i];
		const char *label =
			cmd->alias ? rnstr_sprintf(&a, "%s, %s", cmd->name, cmd->alias) : cmd->name;
		print_entry(label, cmd->usage);
	}
	print_global_flags();
	printf("\n");
}

static void help_cmd(CLI *cli, Command *cmd)
{
	printf(
		"\n%s%s%s — %s\n\n", th.bold, cmd->name, th.reset,
		cmd->description ? cmd->description : (cmd->usage ? cmd->usage : "")
	);
	printf("USAGE\n");
	printf("  $ %s %s%s%s [options]\n", cli->name, th.teal, cmd->name, th.reset);

	if (cmd->subcommands[0]) {
		printf("\nSUBCOMMANDS\n");
		for (i32 i = 0; cmd->subcommands[i]; ++i) {
			print_entry(cmd->subcommands[i]->name, cmd->subcommands[i]->usage);
		}
	}
	print_flags(cmd->flags, "OPTIONS");
	print_global_flags();
	printf("\n");
}

/* ─── Flag parsing ─── */

typedef struct {
	bool	show_help;
	StrView unknown_flag; // a long flag that matched none, for a suggestion
} ParseOutcome;

// Stores `val` into a string or integer flag. False when an integer flag gets
// something else.
static bool set_flag_value(Flag *f, const char *val)
{
	if (f->type == FLAG_STR) {
		f->val.s = val;
	} else if (f->type == FLAG_INT) {
		char *end;
		f->val.i = (i32)strtol(val, &end, 10);
		return end != val && *end == '\0';
	}
	return true;
}

// The argument after `*i` as a flag's value, if it is not itself a flag.
static const char *take_value(i32 argc, char **argv, i32 *i)
{
	if (*i + 1 >= argc || argv[*i + 1][0] == '-') {
		return NULL;
	}
	return argv[++*i];
}

// `--name`, `--name=value` or `--name value`. Leaves `*i` on the last argument used.
static Result parse_long_flag(Command *cmd, i32 argc, char **argv, i32 *i, ParseOutcome *out)
{
	StrView key, inline_val;
	bool	has_eq = sv_split(sv_fromc(argv[*i] + 2), '=', &key, &inline_val);

	Flag *f = flag_find_sv(cmd->flags, key);
	if (!f) {
		out->unknown_flag = key;
		return Err(ERR_UNKNOWN_FLAG, (int)key.len, key.data);
	}
	f->_set = true;

	if (f->type == FLAG_BOOL) {
		f->val.b = !has_eq || sv_eq_cstr(inline_val, "true") || sv_eq_cstr(inline_val, "1");
		return Ok(NULL);
	}

	const char *val = has_eq ? inline_val.data : take_value(argc, argv, i);
	if (!val) {
		return Err(ERR_FLAG_REQUIRES_VAL, (int)key.len, key.data);
	}
	if (!set_flag_value(f, val)) {
		return Err(ERR_FLAG_EXPECTS_INT, (int)key.len, key.data);
	}
	return Ok(NULL);
}

// `-abc`, `-ovalue` or `-o value`. Leaves `*i` on the last argument used.
static Result parse_short_flags(Command *cmd, i32 argc, char **argv, i32 *i)
{
	const char *arg = argv[*i];
	for (const char *c = arg + 1; *c; ++c) {
		Flag *f = flag_find_short(cmd->flags, *c);
		if (!f) {
			return Err(ERR_UNKNOWN_SHORT_FLAG, *c);
		}
		f->_set = true;

		if (f->type == FLAG_BOOL) {
			f->val.b = true;
			continue;
		}

		// The rest of the argument is the value, or else the next argument is.
		const char *val = c[1] ? c + 1 : take_value(argc, argv, i);
		if (!val) {
			return Err(ERR_SHORT_REQUIRES_VAL, *c);
		}
		if (!set_flag_value(f, val)) {
			return Err(ERR_SHORT_EXPECTS_INT, *c);
		}
		break;
	}
	return Ok(NULL);
}

static Result
parse_flags(Command *cmd, i32 argc, char **argv, i32 start, Context *ctx, ParseOutcome *out)
{
	*out = (ParseOutcome){0};
	for (i32 i = 0; i < DISPATCH_MAX_FLAGS && cmd->flags[i].name; ++i) {
		cmd->flags[i]._set = false;
	}
	ctx->n_args = 0;
	ctx->n_forwarded = 0;

	for (i32 i = start; i < argc; ++i) {
		const char *arg = argv[i];

		// Everything after `--` belongs to the program being run.
		if (strcmp(arg, "--") == 0) {
			while (++i < argc && ctx->n_forwarded < MAX_ARGS) {
				ctx->forwarded_args[ctx->n_forwarded++] = argv[i];
			}
			break;
		}

		if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
			out->show_help = true;
			return Ok(NULL);
		}

		if (arg[0] == '-' && arg[1] == '-') {
			Try(parse_long_flag(cmd, argc, argv, &i, out));
		} else if (arg[0] == '-' && arg[1]) {
			Try(parse_short_flags(cmd, argc, argv, &i));
		} else if (ctx->n_args < MAX_ARGS) {
			ctx->args[ctx->n_args++] = arg;
		} else {
			return Err(ERR_TOO_MANY_ARGS);
		}
	}

	for (i32 i = 0; i < DISPATCH_MAX_FLAGS && cmd->flags[i].name; ++i) {
		if (cmd->flags[i].required && !cmd->flags[i]._set) {
			return Err(ERR_MISSING_REQ_FLAG, cmd->flags[i].name);
		}
	}
	return Ok(NULL);
}

/* ─── Dispatch ─── */

static bool is_any(const char *arg, const char *a, const char *b, const char *c)
{
	return strcmp(arg, a) == 0 || strcmp(arg, b) == 0 || (c && strcmp(arg, c) == 0);
}

// The deepest command named by the leading words of argv; `*arg_start` is left
// on the first argument after them.
static Command *resolve_command(CLI *cli, i32 argc, char **argv, i32 *arg_start)
{
	Command *cmd = NULL;
	Command **search_in = cli->commands;
	for (*arg_start = 1; *arg_start < argc && argv[*arg_start][0] != '-'; ++*arg_start) {
		Command *found = find_cmd(search_in, argv[*arg_start]);
		if (!found)
			break;
		cmd = found;
		search_in = cmd->subcommands;
	}
	return cmd;
}

static i32 report_unknown_command(CLI *cli, const char *name)
{
	ui_error("unknown command '%s'", name);
	Command *best = find_closest_cmd(cli->commands, name);
	if (best) {
		ui_info("Did you mean '%s'?", best->name);
	}
	ui_info("Run '%s --help' to see all available commands.", cli->name);
	return 1;
}

static i32 report_flag_error(CLI *cli, Command *cmd, const Result *res, const ParseOutcome *outcome)
{
	ui_error("%s", res->error);
	if (!sv_empty(outcome->unknown_flag)) {
		Flag *best = find_closest_flag_sv(cmd->flags, outcome->unknown_flag);
		if (best) {
			ui_info("Did you mean '--%s'?", best->name);
		}
	}
	ui_info("Run '%s %s --help' for flag usage.", cli->name, cmd->name);
	return 1;
}

static bool is_help(const char *arg)
{
	return is_any(arg, "--help", "-h", "help");
}

static bool is_version(const char *arg)
{
	return is_any(arg, "--version", "-V", "-v");
}

bool dispatch_is_builtin(const char *word)
{
	return is_help(word) || is_version(word);
}

i32 dispatch(CLI *cli, i32 argc, char **argv)
{
	theme_init();

	if (argc < 2 || is_help(argv[1])) {
		Command *sub = (argc > 2) ? find_cmd(cli->commands, argv[2]) : NULL;
		if (sub) {
			help_cmd(cli, sub);
		} else {
			help_cli(cli);
		}
		return 0;
	}
	if (is_version(argv[1])) {
		printf("%s v%s\n", cli->name, cli->version ? cli->version : NOUR_PKG_VERSION);
		return 0;
	}

	i32 arg_start = 1;
	Command *cmd = resolve_command(cli, argc, argv, &arg_start);
	if (!cmd && cli->fallback && argv[1][0] != '-') {
		cmd = cli->fallback;
	}
	if (!cmd) {
		return report_unknown_command(cli, argv[1]);
	}
	if (!cmd->action) {
		help_cmd(cli, cmd);
		return 0;
	}

	Context ctx = {.cmd = cmd, .cli = cli};
	ParseOutcome outcome;
	Result res = parse_flags(cmd, argc, argv, arg_start, &ctx, &outcome);
	defer(result_free, &res);
	if (!res.ok) {
		return report_flag_error(cli, cmd, &res, &outcome);
	}
	if (outcome.show_help) {
		help_cmd(cli, cmd);
		return 0;
	}

	res = cmd->action(&ctx);
	if (res.ok && ctx.unknown_command) {
		return report_unknown_command(cli, argv[1]);
	}
	if (!res.ok) {
		ui_error("%s", res.error);
		return ctx.exit_code ? ctx.exit_code : 1;
	}
	return ctx.exit_code;
}

bool dispatch_flag_bool(Context *ctx, const char *name, bool fallback)
{
	Flag *f = flag_find(ctx->cmd->flags, name);
	if (!f)
		return fallback;
	return f->_set ? f->val.b : fallback;
}

const char *dispatch_flag_str(Context *ctx, const char *name, const char *fallback)
{
	Flag *f = flag_find(ctx->cmd->flags, name);
	if (!f)
		return fallback;
	if (f->_set && f->val.s)
		return f->val.s;
	if (fallback && fallback[0])
		return fallback;
	return f->val.s ? f->val.s : fallback;
}

i32 dispatch_flag_int(Context *ctx, const char *name, i32 fallback)
{
	Flag *f = flag_find(ctx->cmd->flags, name);
	if (!f)
		return fallback;
	return f->_set ? f->val.i : fallback;
}
