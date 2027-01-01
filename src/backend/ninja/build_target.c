/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-FileCopyrightText: VaiTon <eyadlorenzo@gmail.com>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include "args.h"
#include "backend/common_args.h"
#include "backend/ninja.h"
#include "backend/ninja/build_target.h"
#include "error.h"
#include "functions/build_target.h"
#include "lang/object.h"
#include "lang/object_iterators.h"
#include "lang/workspace.h"
#include "log.h"
#include "platform/assert.h"
#include "platform/filesystem.h"
#include "platform/path.h"
#include "toolchains.h"
#include "tracy.h"

struct write_tgt_source_ctx {
	FILE *out;
	const struct obj_build_target *tgt;
	const struct project *proj;
	struct build_dep args;
	obj joined_args;
	obj joined_args_pch;
	obj link_rule_inputs;
	obj order_deps;
	obj implicit_deps;
	bool have_order_deps;
};

#if 0
static obj
write_vala_two_stage_compilation(struct workspace *wk,
	struct write_tgt_source_ctx *ctx,
	obj val,
	const char *src,
	struct tstr *dest_path,
	struct tstr *src_path)
{
	TSTR(c_path);
	TSTR(vala_basename);
	path_basename(wk, &vala_basename, src);

	TSTR(output_dir);
	path_dirname(wk, &output_dir, dest_path->buf);

	if (vala_basename.len > 5 && strcmp(&vala_basename.buf[vala_basename.len - 5], ".vala") == 0) {
		// if the file ends with .vala, replace it with .c
		TSTR(c_basename);
		tstr_pushn(wk, &c_basename, vala_basename.buf, vala_basename.len - 5);
		tstr_pushs(wk, &c_basename, ".c");
		path_join(wk, &c_path, output_dir.buf, c_basename.buf);
	} else {
		// otherwise, just append .c
		path_join(wk, &c_path, output_dir.buf, vala_basename.buf);
		tstr_pushs(wk, &c_path, ".c");
	}

	// get the Vala compiler rules
	obj vala_rule_name_arr;
	if (!obj_dict_geti(wk, ctx->tgt->required_compilers, compiler_language_vala, &vala_rule_name_arr)) {
		UNREACHABLE;
	}
	obj vala_rule_name = obj_array_index(wk, vala_rule_name_arr, 0);
	obj vala_specialized_rule = obj_array_index(wk, vala_rule_name_arr, 1);

	// escape paths
	TSTR(esc_c_path);
	TSTR(esc_src_path);
	ninja_escape(wk, &esc_c_path, c_path.buf);
	ninja_escape(wk, &esc_src_path, src_path->buf);

	// emit the Vala compilation step
	// build <c_path>: <vala_rule> <src_path>
	fprintf(ctx->out, "build %s: %s %s", esc_c_path.buf, get_cstr(wk, vala_rule_name), esc_src_path.buf);

	// add implicit and order deps
	if (ctx->implicit_deps) {
		fputs(" | ", ctx->out);
		fputs(get_cstr(wk, ctx->implicit_deps), ctx->out);
	}
	if (ctx->have_order_deps) {
		fprintf(ctx->out, " || %s", get_cstr(wk, ctx->order_deps));
	}
	fputc('\n', ctx->out);

	// emit ARGS for vala compilation if necessary
	if (!vala_specialized_rule) {
		obj vala_args = make_obj(wk, obj_array);

		obj vala_comp;
		if (!obj_dict_geti(wk, ctx->proj->toolchains[ctx->tgt->machine], compiler_language_vala, &vala_comp)) {
			LOG_E("No Vala compiler defined");
			return 0;
		}

		obj_array_extend(wk, vala_args, toolchain_compiler_debug(wk, vala_comp));

		obj vala_args_joined = join_args_ninja(wk, vala_args);
		fprintf(ctx->out, " ARGS = %s -d %s\n", get_cstr(wk, vala_args_joined), output_dir.buf);
	} else {
		fprintf(ctx->out, " ARGS = -d %s\n", output_dir.buf);
	}

	// now emit the C compilation step
	obj c_rule_name_arr;
	if (!obj_dict_geti(wk, ctx->tgt->required_compilers, compiler_language_c, &c_rule_name_arr)) {
		LOG_E("No C compiler available for compiling Vala-generated C code");
		return 0;
	}
	obj c_rule_name = obj_array_index(wk, c_rule_name_arr, 0);
	obj c_specialized_rule = obj_array_index(wk, c_rule_name_arr, 1);

	TSTR(esc_dest_path);
	ninja_escape(wk, &esc_dest_path, dest_path->buf);

	// build <dest_path>: <c_rule> <c_path>
	fprintf(ctx->out, "build %s: %s %s", esc_dest_path.buf, get_cstr(wk, c_rule_name), esc_c_path.buf);
	// add implicit and order deps
	if (ctx->implicit_deps) {
		fputs(" | ", ctx->out);
		fputs(get_cstr(wk, ctx->implicit_deps), ctx->out);
	}
	if (ctx->have_order_deps) {
		fprintf(ctx->out, " || %s", get_cstr(wk, ctx->order_deps));
	}
	fputc('\n', ctx->out);

	// emit ARGS for C compilation if necessary
	if (!c_specialized_rule) {
		obj processed_args = ctx->tgt->processed_args;
		obj *joined_args = &ctx->joined_args;
		if (!*joined_args) {
			*joined_args = ca_build_target_joined_args(wk, processed_args);
		}
		obj c_args;
		if (!obj_dict_geti(wk, *joined_args, compiler_language_c, &c_args)) {
			LOG_E("No compiler defined for language c");
			return 0;
		}
		fprintf(ctx->out, " ARGS = %s\n", get_cstr(wk, c_args));
	}

	return tstr_into_str(wk, dest_path);
}
#endif

struct write_tgt_source_opts {
	obj joined_args;
	bool use_generic_rule;
};

static void
write_tgt_source_impl(struct workspace *wk,
	const struct write_tgt_source_ctx *ctx,
	struct compiler_language lang,
	const struct str *src_path,
	const struct str *dest_path,
	const struct write_tgt_source_opts *opts)
{
	TracyCZoneAutoS;
	workspace_scratch_begin(wk);

	/* build rules and args */

	obj comp_id;
	if (!obj_dict_get_language(wk, ctx->proj->toolchains[ctx->tgt->machine], lang, &comp_id)) {
		UNREACHABLE;
	}
	bool per_source_output = toolchain_compiler_per_source_output(wk, comp_id);

	obj rule_name, specialized_rule;
	if (opts->use_generic_rule || per_source_output) {
		if (!obj_dict_get_language(wk, ctx->proj->generic_rules[ctx->tgt->machine], lang, &rule_name)) {
			UNREACHABLE;
		}
		specialized_rule = 0;
	} else {
		obj rule_name_arr;
		if (!obj_dict_get_language(wk, ctx->tgt->required_compilers, lang, &rule_name_arr)) {
			UNREACHABLE;
		}

		rule_name = obj_array_index(wk, rule_name_arr, 0);
		specialized_rule = obj_array_index(wk, rule_name_arr, 1);
	}

	TSTR(esc_dest_path);
	TSTR(esc_path);

	ninja_escape(wk, &esc_dest_path, dest_path->s);
	ninja_escape(wk, &esc_path, src_path->s);

	fprintf(ctx->out, "build %s: %s %s", esc_dest_path.buf, get_cstr(wk, rule_name), esc_path.buf);
	if (ctx->implicit_deps) {
		fputs(" | ", ctx->out);
		fputs(get_cstr(wk, ctx->implicit_deps), ctx->out);
	}
	if (ctx->have_order_deps) {
		fprintf(ctx->out, " || %s", get_cstr(wk, ctx->order_deps));
	}
	fputc('\n', ctx->out);

	if (!specialized_rule) {
		obj args;
		if (!obj_dict_get_language(wk, opts->joined_args, lang, &args)) {
			UNREACHABLE;
		}

		fprintf(ctx->out, " ARGS = %s", get_cstr(wk, args));

		if (per_source_output) {
			obj output = toolchain_compiler_output(wk, comp_id, dest_path->s);
			obj joined = join_args_ninja(wk, output);
			fprintf(ctx->out, " %s", get_cstr(wk, joined));
		}

		fprintf(ctx->out, "\n");
	}

	TracyCZoneAutoE;
	workspace_scratch_end(wk);
}

static bool
write_tgt_source(struct workspace *wk,
	const struct write_tgt_source_ctx *ctx,
	struct compiler_language lang,
	obj src_file)
{
	obj res = false;
	TracyCZoneAutoS;
	workspace_scratch_begin(wk);

	const struct language *compiles_to = toolchain_language_get(wk, toolchain_language_get(wk, lang)->compiles_to);

	TSTR(dest_path);
	TSTR(src_path);
	{
		/* build paths */
		if (!tgt_src_to_output_path(wk,
			    ctx->tgt,
			    lang,
			    src_file,
			    &(struct tgt_src_to_output_path_opts){ .relative = true },
			    &dest_path)) {
			goto done;
		}

		if (compiles_to->is_linkable) {
			obj_array_push(wk, ctx->link_rule_inputs, tstr_into_str(wk, &dest_path));
		}

		const char *src = get_file_path(wk, src_file);
		relativize_build_file_path(wk, &src_path, src);
	}

	write_tgt_source_impl(wk,
		ctx,
		lang,
		&TSTR_STR(&src_path),
		&TSTR_STR(&dest_path),
		&(struct write_tgt_source_opts){
			.joined_args = ctx->joined_args,
		});

	if (!compiles_to->is_linkable) {
		obj dest_file = make_obj(wk, obj_file);
		TSTR(dest_abs);
		path_join(wk, &dest_abs, wk->build_root, dest_path.buf);
		*get_obj_file(wk, dest_file) = tstr_into_str(wk, &dest_abs);
		if (!write_tgt_source(wk, ctx, compiles_to->id, dest_file)) {
			goto done;
		}
	}

	res = true;
done:
	TracyCZoneAutoE;
	workspace_scratch_end(wk);
	return res;
}

static obj
write_pch_source(struct workspace *wk,
	struct write_tgt_source_ctx *ctx,
	struct compiler_language lang,
	obj src_file)
{
	obj res = 0;
	TracyCZoneAutoS;
	workspace_scratch_begin(wk);

	obj dest = 0;
	TSTR(dest_path);
	TSTR(src_path);
	{
		/* build paths */
		if (!tgt_src_to_pch_path(wk, ctx->tgt, lang, src_file, &dest_path)) {
			goto done;
		}
		dest = tstr_into_str(wk, &dest_path);

		if (get_obj_type(wk, src_file) == obj_build_target) {
			return dest;
		}

		const char *src = get_file_path(wk, src_file);
		relativize_build_file_path(wk, &src_path, src);
	}

	write_tgt_source_impl(wk,
		ctx,
		lang,
		&TSTR_STR(&src_path),
		&TSTR_STR(&dest_path),
		&(struct write_tgt_source_opts){
			.joined_args = ctx->joined_args_pch,
			.use_generic_rule = true,
		});

	res = dest;
done:
	TracyCZoneAutoE;
	workspace_scratch_end(wk);
	return res;
}

bool
ninja_write_build_tgt(struct workspace *wk, obj tgt_id, struct write_tgt_ctx *wctx)
{
	TracyCZoneAutoS;

	struct obj_build_target *tgt = get_obj_build_target(wk, tgt_id);
	L("writing rules for target '%s'", get_cstr(wk, tgt->build_name));

	TSTR(esc_path);
	TSTR(rel_build_path);
	{
		relativize_build_file_path(wk, &rel_build_path, get_cstr(wk, tgt->build_path));
		ninja_escape(wk, &esc_path, rel_build_path.buf);
	}

	struct write_tgt_source_ctx ctx = {
		.tgt = tgt,
		.proj = wctx->proj,
		.out = wctx->out,
	};

	ctx.link_rule_inputs = make_obj(wk, obj_array);

	ctx.args = tgt->dep_internal;

	obj implicit_deps = 0;

	bool have_custom_order_deps = false;
	{ /* order deps */
		if ((ctx.have_order_deps = (get_obj_array(wk, ctx.args.order_deps)->len > 0))) {
			obj deduped;
			obj_array_dedup(wk, ctx.args.order_deps, &deduped);
			obj order_deps = join_args_ninja(wk, deduped);

			if (get_obj_array(wk, deduped)->len > 1) {
				fprintf(wctx->out,
					"build %s-order_deps: phony || %s\n",
					esc_path.buf,
					get_cstr(wk, order_deps));
				ctx.have_order_deps = false;
				implicit_deps = make_obj(wk, obj_array);
				obj_array_push(wk, implicit_deps, make_strf(wk, "%s-order_deps", rel_build_path.buf));
				have_custom_order_deps = true;
			} else {
				ctx.order_deps = order_deps;
			}
		}
	}

	if (implicit_deps) {
		// We need to go ahead and join implicit deps here so that they can be
		// used by pch generation if necessary.  The pch will then be added to
		// the list of implicit deps for the rest of the compiled sources.
		ctx.implicit_deps = join_args_ninja(wk, implicit_deps);
	}

	if (tgt->pch) { /* pch */
		if (ctx.tgt->processed_args_pch) {
			ctx.joined_args_pch = ca_build_target_joined_args(wk, ctx.tgt->processed_args_pch);
		}
		obj k, v;
		obj_dict_for(wk, tgt->pch, k, v) {
			struct compiler_language lang = { k };

			if (!implicit_deps) {
				implicit_deps = make_obj(wk, obj_array);
			}
			obj src = write_pch_source(wk, &ctx, lang, v);
			if (!src) {
				UNREACHABLE;
			}
			obj_array_push(wk, implicit_deps, src);
		}

		ctx.implicit_deps = join_args_ninja(wk, implicit_deps);
	}


	{ /* sources */
		ctx.joined_args = ca_build_target_joined_args(wk, ctx.tgt->processed_args);

		obj v;
		obj_array_for(wk, tgt->objects, v)
		{
			const char *src = get_file_path(wk, v);

			TSTR(path);
			relativize_build_file_path(wk, &path, src);
			obj_array_push(wk, ctx.link_rule_inputs , tstr_into_str(wk, &path));
		}

		obj_array_for(wk, tgt->src, v) {
			struct compiler_language lang;
			if (!filename_to_compiler_language(wk, get_file_path_str(wk, v), &lang)) {
				UNREACHABLE;
			}

			LO("%s - %o\n", compiler_language_to_s(wk, lang), v);

			if (!write_tgt_source(wk, &ctx, lang, v)) {
				return false;
			}
		}
	}

	obj implicit_link_deps;
	implicit_link_deps = make_obj(wk, obj_array);
	if (have_custom_order_deps) {
		obj_array_push(wk, implicit_link_deps, make_strf(wk, "%s-order_deps", rel_build_path.buf));
	}

	if (!(tgt->type & tgt_static_library)) {
		if (get_obj_array(wk, ctx.args.link_with)->len) {
			obj_array_extend(wk, implicit_link_deps, ctx.args.link_with);
		}

		if (get_obj_array(wk, ctx.args.link_whole)->len) {
			obj_array_extend(wk, implicit_link_deps, ctx.args.link_whole);
		}
	}

	if (tgt->link_depends) {
		obj arr;
		if (!arr_to_args(wk, arr_to_args_relativize_paths, tgt->link_depends, &arr)) {
			return false;
		}

		obj_array_extend_nodup(wk, implicit_link_deps, arr);
	}

	TSTR(link_rule);
	tstr_pushf(wk, &link_rule, "%s_%s_", get_cstr(wk, ctx.proj->rule_prefix), machine_kind_to_s(tgt->machine));

	const char *link_args = 0, *link_early_args = 0;
	switch (tgt->type) {
	case tgt_shared_module:
	case tgt_dynamic_library:
	case tgt_executable:
		tstr_pushf(wk, &link_rule, "%s_linker", compiler_language_to_s(wk, tgt->dep_internal.link_language));
		link_args = get_cstr(wk, join_args_shell_ninja(wk, ctx.args.link_args));

		if (tgt->dep_internal.link_early_args) {
			link_early_args = get_cstr(wk, join_args_shell_ninja(wk, ctx.args.link_early_args));
		}
		break;
	case tgt_static_library:
		tstr_pushs(wk, &link_rule, "archiver");
		break;
	default: UNREACHABLE_RETURN;
	}

	fprintf(wctx->out, "build %s", esc_path.buf);

	if (tgt->implib) {
		obj rel;
		ca_relativize_path(wk, tgt->implib, true, &rel);
		fprintf(wctx->out, " | %s", get_cstr(wk, rel));
	}

	fprintf(wctx->out, ": %s ", link_rule.buf);

	fputs(get_cstr(wk, join_args_ninja(wk, ctx.link_rule_inputs)), wctx->out);

	if (get_obj_array(wk, implicit_link_deps)->len) {
		implicit_link_deps = join_args_ninja(wk, implicit_link_deps);
		fputs(" | ", wctx->out);
		fputs(get_cstr(wk, implicit_link_deps), wctx->out);
	}
	if (ctx.have_order_deps) {
		fputs(" || ", wctx->out);
		fputs(get_cstr(wk, ctx.order_deps), wctx->out);
	}

	fputc('\n', wctx->out);

	if (link_early_args) {
		fprintf(wctx->out, " LINK_EARLY_ARGS = %s\n", link_early_args);
	}

	if (link_args) {
		fprintf(wctx->out, " LINK_ARGS = %s\n", link_args);
	}

	if (tgt->flags & build_tgt_flag_build_by_default) {
		wctx->wrote_default = true;
		fprintf(wctx->out, "default %s\n", esc_path.buf);
	}

	fprintf(wctx->out, "\n");
	TracyCZoneAutoE;
	return true;
}
