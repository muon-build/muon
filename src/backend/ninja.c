/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include <string.h>

#include "args.h"
#include "backend/common_args.h"
#include "backend/ninja.h"
#include "backend/ninja/alias_target.h"
#include "backend/ninja/build_target.h"
#include "backend/ninja/clang_format.h"
#include "backend/ninja/coverage.h"
#include "backend/ninja/custom_target.h"
#include "backend/ninja/rules.h"
#include "backend/output.h"
#include "error.h"
#include "external/samurai.h"
#include "functions/external_program.h"
#include "functions/kernel.h"
#include "log.h"
#include "platform/assert.h"
#include "platform/filesystem.h"
#include "platform/path.h"
#include "platform/run_cmd.h"
#include "tracy.h"

struct check_tgt_ctx {
	bool need_phony;
};

static enum iteration_result
check_tgt_iter(struct workspace *wk, void *_ctx, obj tgt_id)
{
	struct check_tgt_ctx *ctx = _ctx;

	enum obj_type t = get_obj_type(wk, tgt_id);
	switch (t) {
	case obj_custom_target: {
		struct obj_custom_target *tgt = get_obj_custom_target(wk, tgt_id);

		if (tgt->flags & custom_target_build_always_stale) {
			ctx->need_phony = true;
		}
		break;
	}
	case obj_alias_target:
	case obj_build_target:
	case obj_both_libs: break;
	default: UNREACHABLE;
	}

	return ir_cont;
}

static enum iteration_result
write_tgt_iter(struct workspace *wk, void *_ctx, obj tgt_id)
{
	TracyCZoneAutoS;
	enum iteration_result ret;
	struct write_tgt_ctx *ctx = _ctx;

	struct obj_clear_mark mk;
	obj_set_clear_mark(wk, &mk);

	enum obj_type t = get_obj_type(wk, tgt_id);
	const char *name = get_cstr(wk, ca_backend_tgt_name(wk, tgt_id));

	obj_array_push(wk, wk->backend_output_stack, make_strf(wk, "writing target %s", name));

	switch (t) {
	case obj_alias_target: ret = ninja_write_alias_tgt(wk, tgt_id, ctx); break;
	case obj_build_target: ret = ninja_write_build_tgt(wk, tgt_id, ctx); break;
	case obj_custom_target: ret = ninja_write_custom_tgt(wk, tgt_id, ctx); break;
	default: UNREACHABLE;
	}

	if (!ret) {
		LOG_E("failed to write %s '%s'", obj_type_to_s(t), name);
	}

	obj_array_pop(wk, wk->backend_output_stack);

	obj_clear(wk, &mk);

	TracyCZoneAutoE;
	log_progress_inc(wk);
	return ret;
}

struct write_build_ctx {
	obj compiler_rule_arr;
};

static bool
ninja_write_build(struct workspace *wk, void *_ctx, FILE *out)
{
	struct write_build_ctx *ctx = _ctx;
	struct check_tgt_ctx check_ctx = { 0 };

	bool coverage_enabled = ninja_coverage_is_enabled_and_available(wk);
	bool clang_format_enabled = ninja_clang_format_is_enabled_and_available(wk);
	check_ctx.need_phony = coverage_enabled || clang_format_enabled;

	uint32_t i;
	for (i = 0; i < wk->projects.len; ++i) {
		struct project *proj = arr_get(&wk->projects, i);
		if (proj->not_ok) {
			continue;
		}

		obj_array_foreach(wk, proj->targets, &check_ctx, check_tgt_iter);
	}

	if (!ninja_write_rules(out, wk, arr_get(&wk->projects, 0), check_ctx.need_phony, ctx->compiler_rule_arr)) {
		return false;
	}

	bool wrote_default = false;

	for (i = 0; i < wk->projects.len; ++i) {
		struct project *proj = arr_get(&wk->projects, i);
		if (proj->not_ok) {
			continue;
		}

		wk->cur_project = i;

		struct write_tgt_ctx ctx = { .out = out, .proj = proj };

		if (!obj_array_foreach(wk, proj->targets, &ctx, write_tgt_iter)) {
			LOG_E("failed to write rules for project %s", get_cstr(wk, proj->cfg.name));
			return false;
		}

		wrote_default |= ctx.wrote_default;
	}

	wk->cur_project = 0;

	if (coverage_enabled) {
		ninja_coverage_write_targets(wk, out);
	}

	if (clang_format_enabled) {
		ninja_clang_format_write_targets(wk, out);
	}

	{ // Add install target for compatibility with meson
		fprintf(out,
			"build install: phony muon-internal__install\n"
			"build muon-internal__install: CUSTOM_COMMAND\n"
			" desc = Installing$ files\n"
			" COMMAND = %s install\n"
			" pool = console\n\n",
			wk->argv0);
	}

	if (!wrote_default) {
		fprintf(out,
			"build muon_do_nothing: phony\n"
			"default muon_do_nothing\n");
	}

	return true;
}

bool
ninja_write_all(struct workspace *wk)
{
	struct write_build_ctx ctx = { 0 };
	ctx.compiler_rule_arr = make_obj(wk, obj_array);

	obj_array_push(wk, wk->backend_output_stack, make_str(wk, "ninja_write_all"));

	if (!(with_open(wk->build_root, "build.ninja", wk, &ctx, ninja_write_build))) {
		return false;
	}

	obj_array_pop(wk, wk->backend_output_stack);

	{
		TSTR(ninja_log);
		path_join(wk, &ninja_log, wk->build_root, ".ninja_log");

		if (fs_file_exists(ninja_log.buf)) {
			obj args = make_obj(wk, obj_array);
			obj_array_push(wk, args, make_str(wk, "-t"));
			obj_array_push(wk, args, make_str(wk, "restat"));

			ninja_run(wk,
				args,
				wk->build_root,
				0,
				ninja_run_flag_ignore_errors | ninja_run_flag_require_ninja);
		}
	}

	{ /* compile_commands.json */
		TracyCZoneN(tctx_compdb, "output compile_commands.json", true);
		workspace_scratch_begin(wk);

		obj compdb_args;
		compdb_args = make_obj(wk, obj_array);
		obj_array_push(wk, compdb_args, make_str(wk, "-t"));
		obj_array_push(wk, compdb_args, make_str(wk, "compdb"));
		obj_array_extend_nodup(wk, compdb_args, ctx.compiler_rule_arr);
		if (!ninja_run(wk, compdb_args, wk->build_root, "compile_commands.json", 0)) {
			LOG_E("error writing compile_commands.json");
		}

		workspace_scratch_end(wk);
		TracyCZoneEnd(tctx_compdb);
	}

	return true;
}

bool
ninja_run(struct workspace *wk, obj args, const char *chdir, const char *capture, enum ninja_run_flag flags)
{
	TracyCZoneAutoS;

	const char *argstr;
	uint32_t argstr_argc;
	char *const *argv = NULL;
	uint32_t argc;
	TSTR(cwd);
	bool ret = false;
	bool use_internal_samurai = false;
	bool did_chdir = false;

	{
		TracyCZoneN(tctx_func, "determine ninja", true)

		obj found_ninja;
		obj version = make_obj(wk, obj_array);
		obj_array_push(wk, version, make_str(wk, ">=1.7.1"));
		struct find_program_ctx fp_ctx = {
			.res = &found_ninja,
			.version = version,
			.requirement = requirement_required,
			.machine = machine_kind_build,
		};

		const char *ninja_impls[] = { "ninja", "samu" };

		for (uint32_t i = 0; i < ARRAY_LEN(ninja_impls); ++i) {
			if (find_program(wk, &fp_ctx, make_str(wk, ninja_impls[i])) && fp_ctx.found) {
				break;
			}
		}

		if (!fp_ctx.found) {
			goto ret;
		}

		struct obj_external_program *ep = get_obj_external_program(wk, found_ninja);
		obj cmd_array = obj_external_program_cmd_array(wk, ep, 0);

		if (str_eql(get_str(wk, obj_array_index(wk, cmd_array, 0)), &STRL(wk->argv0))) {
			use_internal_samurai = true;
		} else {
			obj cmd_array_dup;
			obj_array_dup(wk, cmd_array, &cmd_array_dup);
			obj_array_extend_nodup(wk, cmd_array_dup, args);
			args = cmd_array_dup;
		}

		TracyCZoneEnd(tctx_func)
	}

	if (chdir) {
		path_copy_cwd(wk, &cwd);

		if (!path_chdir(wk, chdir)) {
			goto ret;
		}

		did_chdir = true;
	}

	if (use_internal_samurai) {
		if (flags & ninja_run_flag_require_ninja) {
			if (!(flags & ninja_run_flag_ignore_errors)) {
				obj_lprintf(wk, log_error, "ninja is required for the command `ninja %o`, but only internal samurai was found\n", args);
			}
			goto ret;
		}
		join_args_argstr(wk, &argstr, &argstr_argc, args);
		argc = argstr_to_argv(wk, argstr, argstr_argc, "samu", &argv);

		struct samu_opts samu_opts = { .out = stdout };
		if (capture) {
			if (!(samu_opts.out = fs_fopen(capture, "wb"))) {
				goto ret;
			}
		}

		ret = samu_main(wk, argc, (char **)argv, &samu_opts);

		if (capture) {
			if (!fs_fclose(samu_opts.out)) {
				goto ret;
			}
		}
	} else {
		struct run_cmd_ctx cmd_ctx = { 0 };

		TSTR(cmd);
		const char *prepend = NULL;

		join_args_argstr(wk, &argstr, &argstr_argc, args);
		argc = argstr_to_argv(wk, argstr, argstr_argc, prepend, &argv);

		if (!capture && !(flags & ninja_run_flag_ignore_errors)) {
			cmd_ctx.flags |= run_cmd_ctx_flag_dont_capture;
		}

		if (!run_cmd_argv(wk, &cmd_ctx, argv, NULL, 0)) {
			if (!(flags & ninja_run_flag_ignore_errors)) {
				LOG_E("%s", cmd_ctx.err_msg);
			}
			goto run_cmd_done;
		}

		if (capture) {
			if (!fs_write_entire_file(capture, (uint8_t *)cmd_ctx.out.buf, cmd_ctx.out.len)) {
				goto run_cmd_done;
			}
		}

		ret = cmd_ctx.status == 0;
run_cmd_done:
		run_cmd_ctx_destroy(&cmd_ctx);
	}

ret:
	if (did_chdir) {
		path_chdir(wk, cwd.buf);
	}

	TracyCZoneAutoE;
	return ret;
}
