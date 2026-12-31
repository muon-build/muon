/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-FileCopyrightText: dffdff2423 <dffdff2423@gmail.com>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include <string.h>

#include "args.h"
#include "buf_size.h"
#include "coerce.h"
#include "error.h"
#include "external/samurai.h"
#include "formats/ansi.h"
#include "functions/environment.h"
#include "functions/external_program.h"
#include "functions/kernel.h"
#include "functions/kernel/build_target.h"
#include "functions/kernel/configure_file.h"
#include "functions/kernel/custom_target.h"
#include "functions/kernel/dependency.h"
#include "functions/kernel/install.h"
#include "functions/kernel/options.h"
#include "functions/kernel/subproject.h"
#include "functions/modules.h"
#include "functions/string.h"
#include "lang/func_lookup.h"
#include "lang/object_iterators.h"
#include "lang/typecheck.h"
#include "log.h"
#include "options.h"
#include "platform/assert.h"
#include "platform/filesystem.h"
#include "platform/path.h"
#include "platform/run_cmd.h"
#include "version.h"
#include "wrap.h"

static bool
project_add_language(struct workspace *wk,
	uint32_t err_node,
	obj str,
	obj compiler,
	enum machine_kind machine,
	enum requirement_type req,
	enum toolchain_detect_flag detect_flags,
	bool *found)
{
	if (req == requirement_skip) {
		return true;
	}

	obj comp_id;
	obj res;
	struct compiler_language l;

	if (!s_to_compiler_language(wk, get_str(wk, str), &l)) {
		if (req == requirement_required) {
			vm_error_at(wk, err_node, "%o is not a valid language", str);
			return false;
		} else {
			return true;
		}
	}

	if (obj_dict_get_language(wk, current_project(wk)->toolchains[machine], l, &res)) {
		*found = true;
		return true;
	}

	if (compiler) {
		comp_id = make_obj(wk, obj_compiler);
		struct obj_compiler *c = get_obj_compiler(wk, comp_id);
		*c = *get_obj_compiler(wk, compiler);
		c->lang = l;

		enum toolchain_component component;
		for (component = 0; component < toolchain_component_count; ++component) {
			if (!c->cmd_arr[component]) {
				vm_error(wk, "compiler %s is not configured", toolchain_component_to_s(component));
			}
		}

		obj_dict_set_language(wk, wk->toolchains[machine], l, comp_id);
	} else {
		if (!toolchain_detect(wk, &comp_id, machine, l, detect_flags)) {
			if (req == requirement_required) {
				vm_error_at(wk, err_node, "unable to detect %s compiler", get_cstr(wk, str));
				return false;
			} else {
				return true;
			}
		}
	}

	struct obj_compiler *comp = get_obj_compiler(wk, comp_id);
	comp->machine = machine;

	obj_dict_set_language(wk, current_project(wk)->toolchains[machine], l, comp_id);

	const struct language *lang = toolchain_language_get(wk, l);
	if (lang->on_added) {
		struct args_norm an[] = { { .val = comp_id }, { ARG_TYPE_NULL } };
		obj _res;
		if (!vm_eval_closure(wk, lang->on_added, an, 0, &_res)) {
			return false;
		}
	}

	{
		obj link_compiler;
		if (!obj_dict_get_language(wk, current_project(wk)->toolchains[machine], lang->link_language, &link_compiler)) {
			bool found;
			if (!project_add_language(wk,
				    err_node,
				    make_strs(wk, &toolchain_language_get(wk, lang->link_language)->name),
				    0,
				    machine,
				    req,
				    0,
				    &found)) {
				return false;
			}
		}
	}

#if 0
	switch (l) {
	case compiler_language_assembly:
	case compiler_language_nasm:
	case compiler_language_objc:
	case compiler_language_vala: {
		obj c_compiler;
		if (!obj_dict_geti(wk, current_project(wk)->toolchains[machine], compiler_language_c, &c_compiler)
			&& !obj_dict_geti(
				wk, current_project(wk)->toolchains[machine], compiler_language_cpp, &c_compiler)) {
			bool c_found;
			if (!project_add_language(wk, err_node, make_str(wk, "c"), compiler, machine, req, 0, &c_found)) {
				return false;
			}
		}
	} break;
	case compiler_language_objcpp: {
		obj cpp_compiler;
		if (!obj_dict_geti(
			    wk, current_project(wk)->toolchains[machine], compiler_language_cpp, &cpp_compiler)) {
			bool cpp_found;
			if (!project_add_language(
				    wk, err_node, make_str(wk, "cpp"), compiler, machine, req, 0, &cpp_found)) {
				return false;
			}
		}
	} break;
	default: break;
	}
#endif

	*found = true;
	return true;
}

FUNC_IMPL(kernel, project, 0)
{
	struct args_norm an[] = { { obj_string }, { TYPE_TAG_GLOB | tc_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_default_options,
		kw_license,
		kw_license_files,
		kw_meson_version,
		kw_subproject_dir,
		kw_module_dir,
		kw_version,
	};
	struct args_kw akw[] = {
		[kw_default_options] = { "default_options", COMPLEX_TYPE_PRESET(tc_cx_options_dict_or_list) },
		[kw_license] = { "license", TYPE_TAG_LISTIFY | obj_string },
		[kw_license_files] = { "license_files", TYPE_TAG_LISTIFY | obj_string },
		[kw_meson_version] = { "meson_version", obj_string },
		[kw_subproject_dir] = { "subproject_dir", obj_string },
		[kw_module_dir] = { "module_dir",
			obj_string,
			.desc = "Specify a directory to search for .meson files in when import()-ing modules",
			.extension = true },
		[kw_version] = { "version", tc_string | tc_file },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (!current_project(wk)) {
		vm_error(wk, "project may not be called in this context");
		return false;
	}

	if (current_project(wk)->initialized) {
		vm_error(wk, "project may only be called once");
		return false;
	}

	if (akw[kw_subproject_dir].set) {
		current_project(wk)->subprojects_dir = akw[kw_subproject_dir].val;
	}

	if (akw[kw_module_dir].set) {
		current_project(wk)->module_dir = akw[kw_module_dir].val;
	}

	current_project(wk)->cfg.name = an[0].val;

	if (wk->vm.in_analyzer) {
		return true;
	}

#ifndef MUON_BOOTSTRAPPED
	if (wk->cur_project == 0 && !str_eql(get_str(wk, an[0].val), &STR("muon"))) {
		vm_error_at(wk,
			an[0].node,
			"This muon has not been fully bootstrapped. It can only be used to setup muon itself.");
		return false;
	}
#endif

#ifdef MUON_BOOTSTRAPPED
	if (akw[kw_meson_version].set) {
		if (!version_compare(&STRL(muon_version.meson_compat), get_str(wk, akw[kw_meson_version].val))) {
			vm_error_at(wk,
				akw[kw_meson_version].node,
				"meson compatibility version %s does not meet requirement: %o",
				muon_version.meson_compat,
				akw[kw_meson_version].val);
			return false;
		}
	}
#endif

	obj val;
	obj_array_for(wk, an[1].val, val) {
		bool _found;
		if (!project_add_language(wk, an[1].node, val, 0, machine_kind_host, requirement_required, 0, &_found)) {
			return false;
		}
		if (!project_add_language(wk, an[1].node, val, 0, machine_kind_build, requirement_auto, 0, &_found)) {
			return false;
		}
	}

	current_project(wk)->cfg.license = akw[kw_license].val;
	current_project(wk)->cfg.license_files = akw[kw_license_files].val;

	if (akw[kw_version].set) {
		if (get_obj_type(wk, akw[kw_version].val) == obj_string) {
			current_project(wk)->cfg.version = akw[kw_version].val;
		} else {
			struct source ver_src = { 0 };
			if (!fs_read_entire_file(wk->a_scratch, get_file_path(wk, akw[kw_version].val), &ver_src)) {
				vm_error_at(wk, akw[kw_version].node, "failed to read version file");
				return false;
			}

			const struct str ver_str = { ver_src.src, ver_src.len };
			obj stripped = str_strip(wk, &ver_str, 0, 0);

			current_project(wk)->cfg.version = stripped;
		}
	} else {
		current_project(wk)->cfg.version = make_str(wk, "undefined");
		current_project(wk)->cfg.no_version = true;
	}

	if (akw[kw_default_options].set) {
		if (!parse_and_set_default_options(
			    wk, akw[kw_default_options].node, akw[kw_default_options].val, 0, false)) {
			return false;
		}
	}

	if (wk->cur_project == 0) {
		if (!prefix_dir_opts(wk)) {
			return false;
		}
	}

	{ // subprojects
		TSTR(subprojects_path);
		path_join(wk,
			&subprojects_path,
			get_cstr(wk, current_project(wk)->source_root),
			get_cstr(wk, current_project(wk)->subprojects_dir));

		if (!wrap_load_all_provides(wk, subprojects_path.buf)) {
			LOG_E("failed loading wrap provides");
			return false;
		}
	}

	LLOG_I(CLR(c_bold, c_magenta) "%s" CLR(0), get_cstr(wk, current_project(wk)->cfg.name));
	log_plain_version_string(log_info, get_cstr(wk, current_project(wk)->cfg.version));
	log_plain(log_info, "\n");

	current_project(wk)->initialized = true;
	return true;
}

static obj
get_project_argument_array(struct workspace *wk, obj dict, struct compiler_language l)
{
	obj arg_arr;
	if (!obj_dict_get_language(wk, dict, l, &arg_arr)) {
		arg_arr = make_obj(wk, obj_array);
		obj_dict_set_language(wk, dict, l, arg_arr);
	}

	return arg_arr;
}

struct add_arguments_ctx {
	uint32_t lang_node;
	uint32_t args_node;
	obj args_dict;
	obj args_to_add;
	obj arg_arr;
};

static enum iteration_result
add_arguments_language_iter(struct workspace *wk, void *_ctx, obj val_id)
{
	struct add_arguments_ctx *ctx = _ctx;

	if (!typecheck(wk, ctx->args_node, val_id, obj_string)) {
		return ir_err;
	}

	obj_array_push(wk, ctx->arg_arr, val_id);

	return ir_cont;
}

static enum iteration_result
add_arguments_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct add_arguments_ctx *ctx = _ctx;
	struct compiler_language l;

	if (!s_to_compiler_language(wk, get_str(wk, val), &l)) {
		vm_error_at(wk, ctx->lang_node, "unknown language '%s'", get_cstr(wk, val));
		return ir_err;
	}

	ctx->arg_arr = get_project_argument_array(wk, ctx->args_dict, l);

	if (!obj_array_foreach_flat(wk, ctx->args_to_add, ctx, add_arguments_language_iter)) {
		return ir_err;
	}

	return ir_cont;
}

static bool
add_arguments_common(struct workspace *wk, obj args_dict[machine_kind_count], obj *res)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_language,
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_language] = { "language", TYPE_TAG_LISTIFY | obj_string, .required = true },
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	struct add_arguments_ctx ctx = {
		.lang_node = akw[kw_language].node,
		.args_node = an[0].node,
		.args_dict = args_dict[coerce_machine_kind(wk, &akw[kw_native])],
		.args_to_add = an[0].val,
	};
	return obj_array_foreach(wk, akw[kw_language].val, &ctx, add_arguments_iter);
}

FUNC_IMPL(kernel, add_project_arguments, 0, func_impl_flag_impure)
{
	return add_arguments_common(wk, current_project(wk)->args, res);
}

FUNC_IMPL(kernel, add_global_arguments, 0, func_impl_flag_impure)
{
	if (wk->cur_project != 0) {
		vm_error(wk, "add_global_arguments cannot be called from a subproject");
		return false;
	}

	return add_arguments_common(wk, wk->global_args, res);
}

FUNC_IMPL(kernel, add_project_link_arguments, 0, func_impl_flag_impure)
{
	return add_arguments_common(wk, current_project(wk)->link_args, res);
}

FUNC_IMPL(kernel, add_global_link_arguments, 0, func_impl_flag_impure)
{
	if (wk->cur_project != 0) {
		vm_error(wk, "add_global_link_arguments cannot be called from a subproject");
		return false;
	}

	return add_arguments_common(wk, wk->global_link_args, res);
}

FUNC_IMPL(kernel, add_project_dependencies, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_dependency }, ARG_TYPE_NULL };
	enum kwargs {
		kw_language,
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_language] = { "language", TYPE_TAG_LISTIFY | obj_string, .required = true },
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum machine_kind machine = coerce_machine_kind(wk, &akw[kw_native]);

	struct build_dep d = { 0 };
	dep_process_deps(wk, an[0].val, &d);

	obj lang;
	obj_array_for(wk, akw[kw_language].val, lang) {
		struct compiler_language l;

		if (!s_to_compiler_language(wk, get_str(wk, lang), &l)) {
			vm_error_at(wk, akw[kw_language].node, "unknown language '%s'", get_cstr(wk, lang));
			return false;
		}

		obj res;
		if (!obj_dict_get_language(wk, current_project(wk)->toolchains[machine], l, &res)) {
			// NOTE: Its a little weird that the other add_project_xxx
			// functions don't check this and this function does, but that
			// is how meson does it.
			vm_error_at(wk, akw[kw_language].node, "undeclared language '%s'", get_cstr(wk, lang));
			return false;
		}

		obj_array_extend(
			wk, get_project_argument_array(wk, current_project(wk)->args[machine], l), d.compile_args);
		obj_array_extend(
			wk, get_project_argument_array(wk, current_project(wk)->link_args[machine], l), d.link_args);
		obj_array_extend(wk,
			get_project_argument_array(wk, current_project(wk)->include_dirs[machine], l),
			d.include_directories);
		obj_array_extend(
			wk, get_project_argument_array(wk, current_project(wk)->link_with[machine], l), d.link_with);
	}

	return true;
}

static bool
add_languages(struct workspace *wk,
	uint32_t node,
	obj langs,
	obj compiler,
	enum machine_kind machine,
	enum requirement_type required,
	enum toolchain_detect_flag detect_flags,
	bool *missing)
{
	obj val;
	obj_array_for(wk, langs, val) {
		bool found = false;
		if (!project_add_language(wk, node, val, compiler, machine, required, detect_flags, &found)) {
			return false;
		}

		if (!found) {
			*missing = true;
		}
	}

	return true;
}

FUNC_IMPL(kernel, add_languages, tc_bool, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_required,
		kw_native,
		kw_toolchain,
		kw_silent,
	};
	struct args_kw akw[] = {
		[kw_required] = { "required", tc_required_kw },
		[kw_native] = { "native", obj_bool },
		[kw_toolchain] = { "toolchain",
			tc_compiler,
			.desc = "Instead of detecting a toolchain, use the compiler `toolchain` for this language.",
			.extension = true },
		[kw_silent] = { "silent",
			obj_bool,
			.desc = "do not print the detection header for this toolchain",
			.extension = true },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum requirement_type required;
	if (!coerce_requirement(wk, &akw[kw_required], &required)) {
		return false;
	}

	enum machine_kind machine = coerce_machine_kind(wk, &akw[kw_native]);

	enum toolchain_detect_flag detect_flags = 0;

	if (get_obj_bool_with_default(wk, akw[kw_silent].val, false)) {
		detect_flags |= toolchain_detect_flag_silent;
	}

	bool missing = false;
	if (!add_languages(
		    wk, an[0].node, an[0].val, akw[kw_toolchain].val, machine, required, detect_flags, &missing)) {
		return false;
	}

	if (!akw[kw_native].set) {
		bool _missing = false;
		if (!add_languages(wk,
			    an[0].node,
			    an[0].val,
			    akw[kw_toolchain].val,
			    machine_kind_build,
			    requirement_auto,
			    detect_flags,
			    &_missing)) {
			return false;
		}
	}

	*res = make_obj_bool(wk, !missing);
	return true;
}

FUNC_IMPL(kernel, files, tc_array, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | obj_string }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	return coerce_files(wk, 0, an[0].val, res);
}

struct find_program_custom_dir_ctx {
	const char *prog;
	struct tstr *buf;
	bool found;
};

static enum iteration_result
find_program_custom_dir_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct find_program_custom_dir_ctx *ctx = _ctx;

	path_join(wk, ctx->buf, get_cstr(wk, val), ctx->prog);

	if (fs_file_exists(ctx->buf->buf)) {
		ctx->found = true;
		return ir_done;
	}

	return ir_cont;
}

bool
find_program_check_override(struct workspace *wk, struct find_program_ctx *ctx, obj prog)
{
	obj override;
	if (!obj_dict_index(wk, wk->find_program_overrides[ctx->machine], prog, &override)) {
		return true;
	}
	struct obj_external_program *ep = get_obj_external_program(wk, override);
	if (!ep->found) {
		return true;
	}

	if (ctx->version && ep->ver) {
		if (!version_compare_list(wk, get_str(wk, ep->ver), ctx->version)) {
			return true;
		}
	}

	ctx->found = true;
	*ctx->res = override;
	return true;
}

static bool
find_program_check_fallback(struct workspace *wk, struct find_program_ctx *ctx, obj prog)
{
	obj fallback_arr, subproj_name;
	if (obj_dict_index(wk, current_project(wk)->wrap_provides_exes, prog, &fallback_arr)) {
		obj_array_flatten_one(wk, fallback_arr, &subproj_name);

		obj subproj;
		if (!(subproject(wk, subproj_name, requirement_auto, ctx->default_options, NULL, &subproj)
			    && get_obj_subproject(wk, subproj)->found)) {
			return true;
		}

		if (!find_program_check_override(wk, ctx, prog)) {
			return false;
		} else if (!ctx->found) {
			obj _;
			if (!obj_dict_index(wk, wk->find_program_overrides[ctx->machine], prog, &_)) {
				vm_warning_at(wk,
					0,
					"subproject %o claims to provide %o for the %s machine, but did not override it",
					subproj_name,
					prog,
					machine_kind_to_s(ctx->machine));
			}
		}
	}

	return true;
}

bool
find_program_check_version(struct workspace *wk, struct find_program_ctx *ctx, obj ver)
{
	if (!ctx->version) {
		return true;
	}

	if (!ver) {
		return true; // no version to check against
	}

	if (!version_compare_list(wk, get_str(wk, ver), ctx->version)) {
		LO("version %o does not meet requirement: %o\n", ver, ctx->version);
		return false;
	}

	return true;
}

bool
find_program(struct workspace *wk, struct find_program_ctx *ctx, obj prog)
{
	const char *str;
	obj ver = 0;
	obj cmd_array = 0;

	type_tag tc_allowed = tc_file | tc_string | tc_external_program | tc_python_installation;
	if (!typecheck(wk, ctx->node, prog, tc_allowed)) {
		return false;
	}

	enum obj_type t = get_obj_type(wk, prog);
	switch (t) {
	case obj_file: str = get_file_path(wk, prog); break;
	case obj_string: str = get_cstr(wk, prog); break;
	case obj_python_installation: prog = get_obj_python_installation(wk, prog)->prog;
	/* fallthrough */
	case obj_external_program:
		if (get_obj_external_program(wk, prog)->found) {
			*ctx->res = prog;
			ctx->found = true;
		}
		return true;
	default: UNREACHABLE_RETURN;
	}

	const char *path = 0;

	TSTR(buf);
	struct find_program_custom_dir_ctx dir_ctx = {
		.buf = &buf,
		.prog = str,
	};
	enum wrap_mode wrap_mode = current_project(wk) ? get_option_wrap_mode(wk) : wrap_mode_nofallback;

	/* 0. Special case overrides, not skippable */
	if (t == obj_string) {
		const bool is_meson = strcmp(str, "meson") == 0;
		const bool is_muon = !is_meson && strcmp(str, "muon") == 0;
		if (is_meson || is_muon) {
			const char *argv0_resolved;
			TSTR(argv0);
			if (fs_find_cmd(wk, &argv0, wk->argv0)) {
				argv0_resolved = argv0.buf;
			} else {
				argv0_resolved = wk->argv0;
			}

			obj ver = 0;
			cmd_array = make_obj(wk, obj_array);
			obj_array_push(wk, cmd_array, make_str(wk, argv0_resolved));

			if (is_meson) {
				obj_array_push(wk, cmd_array, make_str(wk, "meson"));
				ver = make_str(wk, muon_version.meson_compat);
			} else {
				ver = make_str(wk, muon_version.version);
			}

			if (!find_program_check_version(wk, ctx, ver)) {
				return true;
			}

			*ctx->res = make_obj(wk, obj_external_program);
			struct obj_external_program *ep = get_obj_external_program(wk, *ctx->res);
			ep->found = true;
			ep->impl.cmd_array = cmd_array;
			ep->ver = ver;
			ctx->found = true;
			return true;
		}
	}

	if (wk->vm.lang_mode == language_internal) {
		goto find_program_step_4;
	}

	/* 1. Program overrides set via meson.override_find_program() */
	if (!ctx->dont_check_overrides) {
		if (t == obj_string) {
			if (!find_program_check_override(wk, ctx, prog)) {
				return false;
			}

			if (ctx->found) {
				return true;
			}
		}
	}

	/* 2. [provide] sections in subproject wrap files, if wrap_mode is set to forcefallback */
	if (!ctx->dont_check_overrides && current_project(wk)) {
		if (t == obj_string && wrap_mode == wrap_mode_forcefallback) {
			if (!find_program_check_fallback(wk, ctx, prog)) {
				return false;
			}

			if (ctx->found) {
				return true;
			}
		}
	}

	/* 3. [binaries] section in your machine files */
	/* no-op: This is handled using the same mechanism as meson.override_find_program() */

find_program_step_4:
	/* 4. Directories provided using the dirs: kwarg */
	if (ctx->dirs) {
		obj_array_foreach(wk, ctx->dirs, &dir_ctx, find_program_custom_dir_iter);
		if (dir_ctx.found) {
			path = buf.buf;
			goto found;
		}
	}

	/* 5. Project's source tree relative to the current subdir */
	/*       If you use the return value of configure_file(), the current subdir inside the build tree is used instead */
	if (current_project(wk)) {
		path_join(wk, &buf, workspace_cwd(wk), str);
		if (fs_file_exists(buf.buf)) {
			path = buf.buf;
			goto found;
		}
	}

	/* 6. PATH environment variable, and program specific environment variables */
	{
		// TODO: avoid duplicating this
		// TODO: should this apply to compiler envvars, e.g. env.CC?
		const char *program_specific_envvar = 0;
		if (strcmp(str, "ninja") == 0) {
			program_specific_envvar = "env.NINJA";
		} else if (strcmp(str, "pkg-config") == 0 || strcmp(str, "pkgconf") == 0) {
			program_specific_envvar = "env.PKG_CONFIG";
		}

		if (program_specific_envvar) {
			obj option_value;
			get_option_value(wk, NULL, program_specific_envvar, &option_value);
			cmd_array = obj_array_dup_light(wk, option_value);
			if (get_obj_array(wk, cmd_array)->len < 1) {
				LOG_E("program option %s is an empty array", program_specific_envvar);
				return false;
			}
			str = get_cstr(wk, obj_array_index(wk, cmd_array, 0));
		}
	}

	if (fs_find_cmd(wk, &buf, str)) {
		path = buf.buf;

		if (cmd_array) {
			obj_array_set(wk, cmd_array, 0, tstr_into_str(wk, &buf));
		}
		goto found;
	}

	if (wk->vm.lang_mode == language_internal) {
		goto find_program_step_8;
	}

	/* 7. [provide] sections in subproject wrap files, if wrap_mode is set to anything other than nofallback */
	if (!ctx->dont_check_overrides && current_project(wk)) {
		if (t == obj_string && wrap_mode != wrap_mode_nofallback && ctx->requirement == requirement_required) {
			if (!find_program_check_fallback(wk, ctx, prog)) {
				return false;
			}

			if (ctx->found) {
				return true;
			}
		}
	}

find_program_step_8:
	/* 8. Special cases, only if the binary was not found by regular means */
	if (!ctx->dont_check_overrides && t == obj_string) {
		if (have_samurai && (strcmp(str, "ninja") == 0 || strcmp(str, "samu") == 0)) {
			obj ver = make_strf(wk, "%d.%d.0", samu_ninjamajor, samu_ninjaminor);
			if (!find_program_check_version(wk, ctx, ver)) {
				return true;
			}

			*ctx->res = make_obj(wk, obj_external_program);
			struct obj_external_program *ep = get_obj_external_program(wk, *ctx->res);
			ep->found = true;
			ep->impl.cmd_array = make_obj(wk, obj_array);
			obj_array_push(wk, ep->impl.cmd_array, make_str(wk, wk->argv0));
			obj_array_push(wk, ep->impl.cmd_array, make_str(wk, "samu"));
			ep->ver = ver;
			ctx->found = true;
			return true;
		}
	}

	return true;
found: {
	obj original_argv0 = 0;

	if (!cmd_array) {
		cmd_array = make_obj(wk, obj_array);
		obj path_str = make_str(wk, path);

		if (fs_exe_exists(wk, path)) {
			obj_array_push(wk, cmd_array, path_str);
		} else {
			if (fs_file_exists(path)) {
				const char *err_msg = 0, *new_argv0 = 0, *new_argv1 = 0;
				if (!run_cmd_determine_interpreter(wk, path, &err_msg, &new_argv0, &new_argv1)) {
					return false;
				}

				obj new_argv0_str = make_str(wk, new_argv0);
				// This can happen if the shebang is #!/usr/bin/env python3 and
				// /usr/bin/env gets stripped (e.g. on windows).
				bool resolve_interpreter = !path_is_absolute(new_argv0);

				if (resolve_interpreter) {
					obj found_interpreter;
					struct find_program_ctx interpreter_ctx = {
						.res = &found_interpreter,
						.requirement = ctx->requirement,
						.machine = ctx->machine,
					};
					if (!find_program(wk, &interpreter_ctx, new_argv0_str)) {
						return false;
					} else if (!interpreter_ctx.found) {
						ctx->not_found_explanation = make_strf(
							wk, "interpreter '%s' for '%s' not found", new_argv0, path);
						return true;
					}

					obj_array_extend(wk,
						cmd_array,
						obj_external_program_cmd_array(
							wk, get_obj_external_program(wk, found_interpreter), 0));
				} else {
					obj_array_push(wk, cmd_array, new_argv0_str);
				}

				if (new_argv1) {
					obj_array_push(wk, cmd_array, make_str(wk, new_argv1));
				}

				original_argv0 = path_str;
			}

			obj_array_push(wk, cmd_array, path_str);
		}
	}

	obj prog = make_obj(wk, obj_external_program);
	struct obj_external_program *ep = get_obj_external_program(wk, prog);
	ep->found = true;
	ep->impl.cmd_array = cmd_array;
	ep->ver = ver;
	ep->impl.original_argv0 = original_argv0;

	if (ctx->version) {
		find_program_guess_version(wk, ep, ctx->version_argument);

		if (!find_program_check_version(wk, ctx, ep->ver)) {
			return true;
		}
	}

	*ctx->res = prog;
	ctx->found = true;
	return true;
}
}

FUNC_IMPL(kernel, find_program, tc_external_program, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_string | tc_file }, ARG_TYPE_NULL };
	enum kwargs {
		kw_required,
		kw_native,
		kw_disabler,
		kw_dirs,
		kw_version,
		kw_version_argument,
		kw_default_options,
	};
	struct args_kw akw[] = {
		[kw_required] = { "required", tc_required_kw },
		[kw_native] = { "native", obj_bool },
		[kw_disabler] = { "disabler", obj_bool },
		[kw_dirs] = { "dirs", TYPE_TAG_LISTIFY | obj_string },
		[kw_version] = { "version", TYPE_TAG_LISTIFY | obj_string },
		[kw_version_argument] = { "version_argument", obj_string },
		[kw_default_options] = { "default_options", COMPLEX_TYPE_PRESET(tc_cx_options_dict_or_list) },
		0,
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum requirement_type requirement;
	if (!coerce_requirement(wk, &akw[kw_required], &requirement)) {
		return false;
	}

	if (requirement == requirement_skip) {
		if (akw[kw_disabler].set && get_obj_bool(wk, akw[kw_disabler].val)) {
			*res = obj_disabler;
		} else {
			*res = make_obj(wk, obj_external_program);
			get_obj_external_program(wk, *res)->found = false;
		}
		return true;
	}

	struct find_program_ctx ctx = {
		.node = an[0].node,
		.version = akw[kw_version].val,
		.version_argument = akw[kw_version_argument].val,
		.dirs = akw[kw_dirs].val,
		.res = res,
		.requirement = requirement,
		.default_options = &akw[kw_default_options],
		.machine = coerce_machine_kind(wk, &akw[kw_native]),
	};
	obj not_found_explanations = make_obj(wk, obj_array);
	{
		obj val;
		obj_array_flat_for_(wk, an[0].val, val, flat_iter) {
			ctx.not_found_explanation = 0;
			if (!find_program(wk, &ctx, val)) {
				obj_array_flat_iter_end(wk, &flat_iter);
				break;
			} else if (ctx.found) {
				obj_array_flat_iter_end(wk, &flat_iter);
				break;
			} else {
				obj exp = make_obj(wk, obj_array);
				obj_array_push(wk, exp, val);
				obj_array_push(wk, exp, ctx.not_found_explanation);
				obj_array_push(wk, not_found_explanations, exp);
			}
		}
	}

	if (!ctx.found) {
		if (requirement == requirement_required) {
			bool multiple = get_obj_array(wk, not_found_explanations)->len > 1;
			TSTR(msg);
			tstr_pushf(wk, &msg, "program%s not found:", multiple ? "s" : "");
			obj exp;
			obj_array_for(wk, not_found_explanations, exp) {
				tstr_pushs(wk, &msg, multiple ? "\n" : " ");
				obj prog = obj_array_get_head(wk, exp);
				obj_to_s(wk, prog, &msg);
				obj explanation = obj_array_get_tail(wk, exp);
				if (explanation) {
					const struct str *e = get_str(wk, explanation);
					tstr_pushs(wk, &msg, " - ");
					tstr_pushn(wk, &msg, e->s, e->len);
				} else if (multiple) {
					tstr_pushs(wk, &msg, " - not found");
				}
			}

			vm_error_at(wk, an[0].node, "%s", msg.buf);
			return false;
		}

		if (akw[kw_disabler].set && get_obj_bool(wk, akw[kw_disabler].val)) {
			*res = obj_disabler;
		} else {
			*res = make_obj(wk, obj_external_program);
			get_obj_external_program(wk, *res)->found = false;
		}
	}

	return true;
}

FUNC_IMPL(kernel, include_directories, tc_array, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_coercible_inc }, ARG_TYPE_NULL };
	enum kwargs {
		kw_is_system,
	};
	struct args_kw akw[] = { [kw_is_system] = { "is_system", obj_bool }, 0 };
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	bool is_system = akw[kw_is_system].set ? get_obj_bool(wk, akw[kw_is_system].val) : false;

	if (!coerce_include_dirs(wk, an[0].node, an[0].val, is_system, res)) {
		return false;
	}

	return true;
}

FUNC_IMPL(kernel, generator, tc_generator, func_impl_flag_impure)
{
	struct args_norm an[] = { { tc_exe }, ARG_TYPE_NULL };
	enum kwargs {
		kw_output,
		kw_arguments,
		kw_capture,
		kw_depfile,
		kw_depends,
	};
	struct args_kw akw[] = { [kw_output] = { "output", TYPE_TAG_LISTIFY | obj_string, .required = true },
		[kw_arguments] = { "arguments", obj_array, .required = true },
		[kw_capture] = { "capture", obj_bool },
		[kw_depfile] = { "depfile", obj_string },
		[kw_depends] = { "depends", tc_depends_kw },
		0 };

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj command;
	command = make_obj(wk, obj_array);
	obj_array_push(wk, command, an[0].val);
	obj_array_extend(wk, command, akw[kw_arguments].val);

	*res = make_obj(wk, obj_generator);
	struct obj_generator *gen = get_obj_generator(wk, *res);

	gen->output = akw[kw_output].val;
	gen->raw_command = command;
	gen->depfile = akw[kw_depfile].val;
	gen->capture = akw[kw_capture].set && get_obj_bool(wk, akw[kw_capture].val);

	if (akw[kw_depends].set) {
		obj depends;
		if (!coerce_files(wk, akw[kw_depends].node, akw[kw_depends].val, &depends)) {
			return false;
		}

		gen->depends = depends;
	}
	return true;
}

static void
print_assert_or_error_prefix(struct workspace *wk)
{
	struct source *src = 0;
	struct source_location loc = { 0 };
	vm_lookup_inst_location(&wk->vm, wk->vm.ip - 1, &loc, &src);

	struct detailed_source_location dloc = { 0 };
	get_detailed_source_location(src, loc, &dloc, get_detailed_source_location_flag_multiline);

	LLOG_E("%s", "");
	log_plain(log_error, "%s:%d:%d: ", src->label, dloc.line, dloc.col);
}

FUNC_IMPL(kernel, assert, 0, func_impl_flag_impure | func_impl_flag_throws_error)
{
	struct args_norm an[] = { { obj_bool }, { obj_string, .optional = true }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	*res = 0;

	if (!get_obj_bool(wk, an[0].val)) {
		if (an[1].set) {
			print_assert_or_error_prefix(wk);
			obj_lprintf(wk, log_error, "%#o\n", an[1].val);
		} else {
			vm_error(wk, "assertion failed");
		}
		return false;
	}

	return true;
}

static bool
func_log_common(struct workspace *wk, enum log_level lvl)
{
	struct args_norm an[] = { { tc_message }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	if (lvl == log_error) {
		print_assert_or_error_prefix(wk);
	} else {
		log_print(false, lvl, "%s", "");
	}

	obj val;
	obj_array_for_(wk, an[0].val, val, iter) {
		obj_lprintf(wk, lvl, "%#o%s", val, iter.i + 1 < iter.len ? " " : "");
	}
	log_plain(lvl, "\n");

	return true;
}

FUNC_IMPL(kernel, debug, 0, func_impl_flag_impure)
{
	return func_log_common(wk, log_debug);
}

FUNC_IMPL(kernel, message, 0, func_impl_flag_impure)
{
	return func_log_common(wk, log_note);
}

FUNC_IMPL(kernel, error, 0, func_impl_flag_impure | func_impl_flag_throws_error)
{
	func_log_common(wk, log_error);
	return false;
}

FUNC_IMPL(kernel, warning, 0, func_impl_flag_impure)
{
	return func_log_common(wk, log_warn);
}

FUNC_IMPL(kernel, print, tc_any)
{
	struct args_norm an[] = { { tc_string }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	log_plain(log_info, "%s", "");
	const struct str *s = get_str(wk, an[0].val);
	log_printn(log_info, s->s, s->len);
	*res = 0;

	return true;
}

FUNC_IMPL(kernel, run_command, tc_run_result, func_impl_flag_impure | func_impl_flag_sandbox_disable)
{
	type_tag tc_allowed_an = tc_string | tc_file | tc_external_program | tc_compiler | tc_python_installation;
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_allowed_an }, ARG_TYPE_NULL };
	enum kwargs {
		kw_check,
		kw_env,
		kw_capture,
		kw_console,
		kw_feed,
	};
	struct args_kw akw[] = {
		[kw_check] = { "check", obj_bool },
		[kw_env] = { "env", complex_type_preset_get(wk, tc_cx_coercible_env) },
		[kw_capture] = { "capture", obj_bool },
		[kw_console] = { "console", obj_bool },
		[kw_feed] = { "feed",
			tc_coercible_files,
			.desc = "Specify a file to be used for stdin",
			.extension = true },
		0,
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	bool capture = get_obj_bool_with_default(wk, akw[kw_capture].val, true);

	const char *argstr, *envstr;
	uint32_t argc, envc;

	{
		obj arg0;
		obj cmd_file = 0;
		struct find_program_ctx find_program_ctx = {
			.node = an[0].node,
			.res = &cmd_file,
			.requirement = requirement_auto,
			.machine = coerce_machine_kind(wk, 0),
		};

		if (!get_obj_array(wk, an[0].val)->len) {
			vm_error(wk, "missing command");
			return false;
		}

		arg0 = obj_array_index(wk, an[0].val, 0);

		if (get_obj_type(wk, arg0) == obj_compiler) {
			obj cmd_arr = get_obj_compiler(wk, arg0)->cmd_arr[toolchain_component_compiler];

			obj tail;
			obj_array_tail(wk, an[0].val, &tail);
			obj_array_dup(wk, cmd_arr, &an[0].val);
			obj_array_extend_nodup(wk, an[0].val, tail);
		} else {
			if (!find_program(wk, &find_program_ctx, arg0)) {
				return false;
			} else if (!find_program_ctx.found) {
				vm_error(wk, "unable to find program %o", arg0);
				return false;
			} else if (get_obj_external_program(wk, cmd_file)->impl.build_target) {
				vm_error(wk, "unable to use build target %o as argv0 during setup", cmd_file);
				return false;
			}
			obj_array_set(wk, an[0].val, 0, cmd_file);
		}

		obj args;
		if (!arr_to_args(wk, arr_to_args_external_program, an[0].val, &args)) {
			return false;
		}

		if (wk->vm.lang_mode != language_internal) {
			workspace_add_regenerate_deps(wk, args);
		}

		join_args_argstr(wk, &argstr, &argc, args);
	}

	{
		obj env;
		if (!coerce_environment_from_kwarg(wk, &akw[kw_env], make_obj_environment_flag_set_subdir, &env)) {
			return false;
		}
		env_to_envstr(wk, &envstr, &envc, env);
	}

	obj feed = 0;
	if (akw[kw_feed].set) {
		if (!coerce_file(wk, akw[kw_feed].node, akw[kw_feed].val, &feed)) {
			return false;
		}
	}

	bool ret = false;
	struct run_cmd_ctx cmd_ctx = {
		.chdir = current_project(wk) ? get_cstr(wk, current_project(wk)->cwd) : 0,
		.stdin_path = feed ? get_file_path(wk, feed) : 0,
	};

	if (capture) {
		// We only have to worry about console if capture is true, since when
		// capture is false, console is implicitly false
		//
		// NOTE: this won't support capture: false, console: false (e.g. >/dev/null 2>&1)
		if (get_obj_bool_with_default(wk, akw[kw_console].val, false)) {
			cmd_ctx.flags |= run_cmd_ctx_flag_tee;
		}
	} else {
		cmd_ctx.flags |= run_cmd_ctx_flag_dont_capture;
		// Ensure any pending logs are printed prior to this command's execution.
		log_flush();
	}

	if (!run_cmd(wk, &cmd_ctx, argstr, argc, envstr, envc)) {
		vm_error(wk, "%s", cmd_ctx.err_msg);
		if (cmd_ctx.out.len) {
			log_plain(log_info, "stdout:\n%s", cmd_ctx.out.buf);
		}
		if (cmd_ctx.err.len) {
			log_plain(log_info, "stderr:\n%s", cmd_ctx.err.buf);
		}

		goto ret;
	}

	if (get_obj_bool_with_default(wk, akw[kw_check].val, false) && cmd_ctx.status != 0) {
		vm_error(wk, "command failed");
		if (cmd_ctx.out.len) {
			log_plain(log_info, "stdout:\n%s", cmd_ctx.out.buf);
		}
		if (cmd_ctx.err.len) {
			log_plain(log_info, "stderr:\n%s", cmd_ctx.err.buf);
		}

		goto ret;
	}

	*res = make_obj(wk, obj_run_result);
	struct obj_run_result *run_result = get_obj_run_result(wk, *res);
	run_result->status = cmd_ctx.status;
	if (capture) {
		run_result->out = tstr_into_str(wk, &cmd_ctx.out);
		run_result->err = tstr_into_str(wk, &cmd_ctx.err);
	} else {
		run_result->out = make_str(wk, "");
		run_result->err = make_str(wk, "");
	}

	ret = true;
ret:
	run_cmd_ctx_destroy(&cmd_ctx);
	return ret;
}

FUNC_IMPL(kernel, run_target, tc_custom_target, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_command,
		kw_depends,
		kw_env,
	};
	struct args_kw akw[] = { [kw_command] = { "command", tc_command_array, .required = true },
		[kw_depends] = { "depends", tc_depends_kw },
		[kw_env] = { "env", complex_type_preset_get(wk, tc_cx_coercible_env) },
		0 };
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	struct make_custom_target_opts opts = {
		.name = an[0].val,
		.command_node = akw[kw_command].node,
		.command_orig = akw[kw_command].val,
	};

	if (!make_custom_target(wk, &opts, res)) {
		return false;
	}

	struct obj_custom_target *tgt = get_obj_custom_target(wk, *res);
	tgt->flags |= custom_target_console;

	if (akw[kw_depends].set) {
		obj depends;
		if (!coerce_files(wk, akw[kw_depends].node, akw[kw_depends].val, &depends)) {
			return false;
		}

		obj_array_extend_nodup(wk, tgt->depends, depends);
	}

	if (!coerce_environment_from_kwarg(wk, &akw[kw_env], make_obj_environment_flag_set_subdir, &tgt->env)) {
		return false;
	}

	L("adding run target '%s'", get_cstr(wk, tgt->name));
	obj_array_push(wk, current_project(wk)->targets, *res);
	return true;
}

static enum iteration_result
subdir_if_found_iter(struct workspace *wk, void *_ctx, obj v)
{
	struct obj_dependency *dep = get_obj_dependency(wk, v);

	bool *all_found = _ctx;

	if (!(dep->flags & dep_flag_found)) {
		*all_found = false;
		return ir_done;
	}

	return ir_cont;
}

FUNC_IMPL(kernel, subdir, 0, func_impl_flag_is_subdir | func_impl_flag_allow_impure_args_except_first)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_if_found,
	};
	struct args_kw akw[] = { [kw_if_found] = { "if_found", TYPE_TAG_LISTIFY | tc_dependency }, 0 };
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (akw[kw_if_found].set && !wk->vm.in_analyzer) {
		bool all_found = true;
		obj_array_foreach(wk, akw[kw_if_found].val, &all_found, subdir_if_found_iter);

		if (!all_found) {
			return true;
		}
	}

	TSTR(build_dir);

	obj old_cwd = current_project(wk)->cwd;
	obj old_build_dir = current_project(wk)->build_dir;

	TSTR(new_cwd);
	path_join(wk, &new_cwd, get_cstr(wk, old_cwd), get_cstr(wk, an[0].val));
	current_project(wk)->cwd = tstr_into_str(wk, &new_cwd);

	path_join(wk, &build_dir, get_cstr(wk, old_build_dir), get_cstr(wk, an[0].val));
	current_project(wk)->build_dir = tstr_into_str(wk, &build_dir);

	bool ret = false;
	if (!wk->vm.in_analyzer) {
		if (!fs_mkdir_p(wk, build_dir.buf)) {
			goto ret;
		}
	}

	wk->vm.dbg_state.eval_trace_subdir = true;

	{
		enum build_language lang;
		const char *build_file = determine_build_file(wk, new_cwd.buf, &lang, false);
		if (!build_file) {
			goto ret;
		}
		ret = wk->vm.behavior.eval_project_file(wk, build_file, lang, language_external, 0, 0);
	}

ret:
	current_project(wk)->cwd = old_cwd;
	current_project(wk)->build_dir = old_build_dir;

	return ret;
}

FUNC_IMPL(kernel, configuration_data, tc_configuration_data, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_dict, .optional = true }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	*res = make_obj(wk, obj_configuration_data);

	if (an[0].set) {
		get_obj_configuration_data(wk, *res)->dict = an[0].val;
	} else {
		obj dict;
		dict = make_obj(wk, obj_dict);
		get_obj_configuration_data(wk, *res)->dict = dict;
	}

	return true;
}

FUNC_IMPL(kernel, add_test_setup, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_env,
		kw_exclude_suites,
		kw_exe_wrapper,
		kw_gdb,
		kw_is_default,
		kw_timeout_multiplier,
	};
	struct args_kw akw[] = {
		[kw_env] = { "env", complex_type_preset_get(wk, tc_cx_coercible_env) },
		[kw_exclude_suites] = { "exclude_suites", TYPE_TAG_LISTIFY | obj_string },
		[kw_exe_wrapper] = { "exe_wrapper", tc_command_array },
		[kw_gdb] = { "gdb", obj_bool },
		[kw_is_default] = { "is_default", obj_bool },
		[kw_timeout_multiplier] = { "timeout_multiplier", obj_number },
		0
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj test_setup;
	test_setup = make_obj(wk, obj_array);

	obj env = 0;
	if (akw[kw_env].set && !coerce_environment_from_kwarg(wk, &akw[kw_env], 0, &env)) {
		return false;
	}

	obj exe_wrapper = 0;
	if (akw[kw_exe_wrapper].set
		&& !arr_to_args(wk,
			arr_to_args_build_target | arr_to_args_custom_target | arr_to_args_external_program,
			akw[kw_exe_wrapper].val,
			&exe_wrapper)) {
		return false;
	}

	/* [name, env, exclude_suites, exe_wrapper, is_default, timeout_multiplier] */

	obj_array_push(wk, test_setup, an[0].val);
	obj_array_push(wk, test_setup, env);
	obj_array_push(wk, test_setup, akw[kw_exclude_suites].val);
	obj_array_push(wk, test_setup, exe_wrapper);
	obj_array_push(wk, test_setup, akw[kw_is_default].val);
	obj_array_push(wk, test_setup, akw[kw_timeout_multiplier].val);

	if (!current_project(wk)->test_setups) {
		current_project(wk)->test_setups = make_obj(wk, obj_array);
	}

	obj_array_push(wk, current_project(wk)->test_setups, test_setup);
	return true;
}

static bool
add_test_dep_lib_path_to_env(struct workspace *wk, struct obj_test *t, struct obj_build_target *tgt)
{
	if (!(tgt->type == tgt_dynamic_library || tgt->type == tgt_shared_module)) {
		return true;
	}

	const char *env_var = 0;
	switch (machine_definitions[tgt->machine]->sys) {
	case machine_system_darwin: env_var = "DYLD_LIBRARY_PATH"; break;
	case machine_system_haiku: env_var = "LIBRARY_PATH"; break;
	case machine_system_windows: break;
	default: env_var = "LD_LIBRARY_PATH"; break;
	}

	if (!env_var) {
		return true;
	}

	obj env_str = make_str(wk, env_var);

	if (machine_definitions[tgt->machine]->sys == machine_system_haiku) {
		// Unlike LD_LIBRARY_PATH on other systems, Haiku's runtime_loader only
		// falls back to its built-in default library search path when
		// LIBRARY_PATH is completely unset. Once it is set to anything, those
		// defaults are dropped entirely. To avoid this problem, let's add the
		// default value to LIBRARY_PATH + the value we need.
		//
		// source: https://github.com/haiku/haiku/blob/a1eac5f00572c8b996e60d4cfd8248a07d5f1fae/src/system/runtime_loader/runtime_loader.cpp#L107-L109
		const char *default_paths[] = {
			"/boot/system/non-packaged/lib",
			"/boot/system/lib",
		};

		for (uint32_t i = 0; i < ARRAY_LEN(default_paths); ++i) {
			if (!environment_set(wk,
				    t->env,
				    environment_set_mode_prepend,
				    env_str,
				    make_str(wk, default_paths[i]),
				    0)) {
				return false;
			}
		}
	}

	TSTR(rel);
	relativize_build_file_path(wk, &rel, get_cstr(wk, tgt->build_dir));
	if (!environment_set(wk, t->env, environment_set_mode_prepend, env_str, tstr_into_str(wk, &rel), 0)) {
		return false;
	}

	return true;
}

struct add_test_depends_ctx {
	struct obj_test *t;
	bool from_custom_tgt;
};

static enum iteration_result
add_test_depends_iter(struct workspace *wk, void *_ctx, obj val)
{
	TSTR(rel);
	struct add_test_depends_ctx *ctx = _ctx;

	switch (get_obj_type(wk, val)) {
	case obj_string:
	case obj_external_program:
	case obj_python_installation: break;

	case obj_file:
		if (!ctx->from_custom_tgt) {
			break;
		}

		relativize_build_file_path(wk, &rel, get_file_path(wk, val));
		obj_array_push(wk, ctx->t->depends, tstr_into_str(wk, &rel));
		break;

	case obj_both_libs: {
		add_test_depends_iter(wk, ctx, get_obj_both_libs(wk, val)->dynamic_lib);
		add_test_depends_iter(wk, ctx, get_obj_both_libs(wk, val)->static_lib);
		break;
	}
	case obj_build_target: {
		struct obj_build_target *tgt = get_obj_build_target(wk, val);

		relativize_build_file_path(wk, &rel, get_cstr(wk, tgt->build_path));
		obj_array_push(wk, ctx->t->depends, tstr_into_str(wk, &rel));

		if (!add_test_dep_lib_path_to_env(wk, ctx->t, tgt)) {
			return ir_err;
		}
		break;
	}
	case obj_custom_target:
		ctx->from_custom_tgt = true;
		if (!obj_array_foreach(wk, get_obj_custom_target(wk, val)->output, ctx, add_test_depends_iter)) {
			return ir_err;
		}
		ctx->from_custom_tgt = false;
		break;
	default: UNREACHABLE;
	}

	return ir_cont;
}

static bool
add_test_common(struct workspace *wk, enum test_category cat)
{
	type_tag tc_allowed_an = tc_build_target | tc_external_program | tc_file | tc_python_installation
				 | tc_custom_target;
	struct args_norm an[] = { { obj_string }, { tc_allowed_an }, ARG_TYPE_NULL };
	enum kwargs {
		kw_args,
		kw_workdir,
		kw_depends,
		kw_should_fail,
		kw_expected_fail,
		kw_expected_exitcode,
		kw_env,
		kw_suite,
		kw_priority,
		kw_timeout,
		kw_protocol,
		kw_is_parallel,
		kw_verbose,
	};
	struct args_kw akw[] = {
		[kw_args] = { "args", tc_command_array, },
		[kw_workdir] = { "workdir", obj_string, },
		[kw_depends] = { "depends", tc_depends_kw, },
		[kw_should_fail] = { "should_fail", obj_bool, },
		[kw_expected_fail] = { "expected_fail", obj_bool, },
		[kw_expected_exitcode] = { "expected_exitcode", obj_number, },
		[kw_env] = { "env", complex_type_preset_get(wk, tc_cx_coercible_env) },
		[kw_suite] = { "suite", TYPE_TAG_LISTIFY | obj_string },
		[kw_priority] = { "priority", obj_number, },
		[kw_timeout] = { "timeout", obj_number, },
		[kw_protocol] = { "protocol", obj_string, },
		[kw_is_parallel] = { 0 },
		[kw_verbose] = { "verbose", obj_bool },
		0
	};

	if (cat == test_category_test) {
		akw[kw_is_parallel] = (struct args_kw){
			"is_parallel",
			obj_bool,
		};
	}

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum test_protocol protocol = test_protocol_exitcode;
	if (akw[kw_protocol].set) {
		const char *protocol_names[] = {
			[test_protocol_exitcode] = "exitcode",
			[test_protocol_tap] = "tap",
			[test_protocol_gtest] = "gtest",
			[test_protocol_rust] = "rust",
		};

		for (protocol = 0; (uint32_t)protocol < ARRAY_LEN(protocol_names); ++protocol) {
			if (str_eql(get_str(wk, akw[kw_protocol].val), &STRL(protocol_names[protocol]))) {
				break;
			}
		}

		if (protocol == ARRAY_LEN(protocol_names)) {
			vm_error_at(wk, akw[kw_protocol].node, "invalid protocol %o", akw[kw_protocol].val);
			return false;
		}

		if (protocol == test_protocol_gtest || protocol == test_protocol_rust) {
			vm_warning_at(wk,
				akw[kw_protocol].node,
				"unsupported protocol %o, falling back to 'exitcode'",
				akw[kw_protocol].val);
			protocol = test_protocol_exitcode;
		}
	}

	obj exe, exe_args = 0, _original_argv0;
	if (!coerce_executable(wk, an[1].node, an[1].val, &exe, &exe_args, &_original_argv0)) {
		return false;
	}

	obj args = exe_args;
	if (akw[kw_args].set) {
		if (!arr_to_args(wk,
			    arr_to_args_build_target | arr_to_args_custom_target | arr_to_args_external_program,
			    akw[kw_args].val,
			    &args)) {
			return false;
		}

		if (exe_args) {
			obj_array_extend_nodup(wk, exe_args, args);
			args = exe_args;
		}
	}

	obj test;
	test = make_obj(wk, obj_test);
	struct obj_test *t = get_obj_test(wk, test);

	if (!coerce_environment_from_kwarg(wk, &akw[kw_env], 0, &t->env)) {
		return false;
	}

	t->name = an[0].val;
	t->exe = exe;
	t->args = args;
	t->suites = akw[kw_suite].val;
	t->workdir = akw[kw_workdir].val;
	t->timeout = akw[kw_timeout].val;
	t->priority = akw[kw_priority].val;
	t->category = cat;
	t->protocol = protocol;
	t->verbose = akw[kw_verbose].set && get_obj_bool(wk, akw[kw_verbose].val);
	t->expected_exitcode = akw[kw_expected_exitcode].val;

	if (akw[kw_should_fail].set && akw[kw_expected_fail].set) {
		vm_error_at(wk, akw[kw_should_fail].node, "should_fail cannot be used if expected_fail is set");
		return false;
	} else if (akw[kw_should_fail].set) {
		t->should_fail = get_obj_bool(wk, akw[kw_should_fail].val);
	} else if (akw[kw_expected_fail].set) {
		t->should_fail = get_obj_bool(wk, akw[kw_expected_fail].val);
	}

	if (akw[kw_is_parallel].key) {
		t->is_parallel = akw[kw_is_parallel].set ? get_obj_bool(wk, akw[kw_is_parallel].val) : true;
	}

	struct add_test_depends_ctx deps_ctx = { .t = t };
	t->depends = make_obj(wk, obj_array);
	add_test_depends_iter(wk, &deps_ctx, an[1].val);
	if (akw[kw_depends].set) {
		obj_array_foreach(wk, akw[kw_depends].val, &deps_ctx, add_test_depends_iter);
	}
	if (akw[kw_args].set) {
		obj_array_foreach(wk, akw[kw_args].val, &deps_ctx, add_test_depends_iter);
	}

	obj_array_push(wk, current_project(wk)->tests, test);
	return true;
}

FUNC_IMPL(kernel, test, 0, func_impl_flag_impure)
{
	return add_test_common(wk, test_category_test);
}

FUNC_IMPL(kernel, benchmark, 0, func_impl_flag_impure)
{
	return add_test_common(wk, test_category_benchmark);
}

struct join_paths_ctx {
	struct tstr *buf;
};

static enum iteration_result
join_paths_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct join_paths_ctx *ctx = _ctx;

	if (!typecheck(wk, 0, val, obj_string)) {
		return ir_err;
	}

	path_push(wk, ctx->buf, get_cstr(wk, val));
	return ir_cont;
}

FUNC_IMPL(kernel, join_paths, tc_string)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | obj_string }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	TSTR(join_paths_buf);
	struct join_paths_ctx ctx = {
		.buf = &join_paths_buf,
	};

	if (!obj_array_foreach_flat(wk, an[0].val, &ctx, join_paths_iter)) {
		return false;
	}

	*res = tstr_into_str(wk, ctx.buf);
	return true;
}

FUNC_IMPL(kernel, environment, tc_environment, func_impl_flag_impure)
{
	struct args_norm an[]
		= { { complex_type_preset_get(wk, tc_cx_coercible_env_base), .optional = true }, ARG_TYPE_NULL };
	enum kwargs {
		kw_method,
		kw_separator,
	};
	struct args_kw akw[] = {
		[kw_method] = { "method", complex_type_enum_get(wk, enum environment_set_mode) },
		[kw_separator] = { "separator", tc_string },
		0,
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum environment_set_mode mode = environment_set_mode_set;
	if (akw[kw_method].set) {
		if (!vm_obj_to_enum(wk, akw[kw_method].node, enum environment_set_mode, akw[kw_method].val, &mode)) {
			return false;
		}
	}

	if (an[0].set) {
		if (!coerce_environment(wk, an[0].node, an[0].val, mode, 0, akw[kw_separator].val, res)) {
			return false;
		}
	} else {
		*res = make_obj_environment(wk, 0);
	}

	return true;
}

FUNC_IMPL(kernel, import, tc_module)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_required,
		kw_disabler,
	};
	struct args_kw akw[]
		= { [kw_required] = { "required", tc_required_kw }, [kw_disabler] = { "disabler", obj_bool }, 0 };

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (wk->vm.in_analyzer) {
		// If we are in the analyzer, don't create a disabler here so
		// that the custom not found module logic can be used
		akw[kw_disabler].set = false;
	}

	enum requirement_type requirement;
	if (!coerce_requirement(wk, &akw[kw_required], &requirement)) {
		return false;
	}

	bool found = false;

	if (requirement == requirement_skip) {
		*res = make_obj(wk, obj_module);
	} else {
		if (module_import(wk, get_cstr(wk, an[0].val), true, res)) {
			found = true;
		} else if (requirement == requirement_required) {
			vm_error_at(wk, an[0].node, "module not found");
			return false;
		}
	}

	struct obj_module *m = get_obj_module(wk, *res);
	if (!m->has_impl) {
		if (requirement != requirement_required || wk->vm.in_analyzer) {
			found = false;
		} else {
			LOG_W("importing unimplemented module '%s'", get_cstr(wk, an[0].val));
		}
	}

	if (!found && akw[kw_disabler].set && get_obj_bool(wk, akw[kw_disabler].val)) {
		*res = obj_disabler;
		return true;
	}

	return true;
}

FUNC_IMPL(kernel, unset_variable, 0)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	const char *varname = get_cstr(wk, an[0].val);
	obj _val;

	if (wk->vm.behavior.get_global(wk, varname, &_val)) {
		wk->vm.behavior.unassign_global(wk, varname);
	} else {
		vm_error_at(wk, an[0].node, "cannot unset undefined variable: %o", an[0].val);
		return false;
	}

	return true;
}

FUNC_IMPL(kernel, is_variable, tc_bool)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	obj dont_care;

	*res = make_obj_bool(wk, wk->vm.behavior.get_global(wk, get_cstr(wk, an[0].val), &dont_care));
	return true;
}

// The below functions are implemented in bytecode.  We still need func_impl
// stubs here for docs / lsp purposes.

FUNC_IMPL(kernel, is_disabler, tc_bool)
{
	struct args_norm an[] = { { tc_any }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	UNREACHABLE_RETURN;
}

FUNC_IMPL(kernel, disabler, tc_disabler)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	UNREACHABLE_RETURN;
}

FUNC_IMPL(kernel, set_variable, 0)
{
	struct args_norm an[] = { { obj_string }, { tc_any }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	UNREACHABLE_RETURN;
}

FUNC_IMPL(kernel, get_variable, tc_any)
{
	struct args_norm an[] = { { tc_any }, { tc_any, .optional = true }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	UNREACHABLE_RETURN;
}

FUNC_IMPL(kernel, subdir_done, 0, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	UNREACHABLE_RETURN;
}

static void
summary_push_kv(struct workspace *wk, obj dest, obj k, obj v, obj attr)
{
	obj wrapped_v = make_obj(wk, obj_array);
	obj_array_push(wk, wrapped_v, attr);
	obj_array_push(wk, wrapped_v, v);
	obj_dict_set(wk, dest, k, wrapped_v);
}

FUNC_IMPL(kernel, summary, 0, func_impl_flag_impure)
{
	type_tag value_base_type = tc_number | tc_bool | tc_string | tc_external_program | tc_dependency
				   | tc_feature_opt;
	type_tag value_type = make_complex_type(wk,
		complex_type_or,
		value_base_type,
		make_complex_type(wk, complex_type_nested, tc_array, value_base_type));
	type_tag dict_type = make_complex_type(wk, complex_type_nested, tc_dict, value_type);

	struct args_norm an[] = { { make_complex_type(wk, complex_type_or, tc_string, dict_type) },
		{ value_type, .optional = true },
		ARG_TYPE_NULL };
	enum kwargs {
		kw_section,
		kw_bool_yn,
		kw_list_sep,
	};
	struct args_kw akw[] = {
		[kw_section] = { "section", obj_string, },
		[kw_bool_yn] = { "bool_yn", obj_bool, },
		[kw_list_sep] = { "list_sep", obj_string, },
		0
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj attr = 0;
	if (akw[kw_list_sep].val) {
		if (!attr) {
			attr = make_obj(wk, obj_dict);
		}
		obj_dict_set(wk, attr, make_str(wk, "list_sep"), akw[kw_list_sep].val);
	}
	if (akw[kw_bool_yn].val) {
		if (!attr) {
			attr = make_obj(wk, obj_dict);
		}
		obj_dict_set(wk, attr, make_str(wk, "bool_yn"), akw[kw_bool_yn].val);
	}

	obj section = akw[kw_section].set ? akw[kw_section].val : make_str(wk, "");

	obj dest;
	if (!obj_dict_index(wk, current_project(wk)->summary, section, &dest)) {
		dest = make_obj(wk, obj_dict);
		obj_dict_set(wk, current_project(wk)->summary, section, dest);
	}

	if (an[1].set) {
		if (!typecheck(wk, an[0].node, an[0].val, tc_string)) {
			return false;
		}

		summary_push_kv(wk, dest, an[0].val, an[1].val, attr);
	} else {
		if (!typecheck(wk, an[0].node, an[0].val, dict_type)) {
			return false;
		}

		obj k, v;
		obj_dict_for(wk, an[0].val, k, v) {
			summary_push_kv(wk, dest, k, v, attr);
		}
	}

	return true;
}

static obj
make_alias_target(struct workspace *wk, obj name, obj deps)
{
	assert(get_obj_type(wk, name) == obj_string && "Alias target name must be a string.");
	assert(get_obj_type(wk, deps) == obj_array && "Alias target list must be an array.");

	obj id;
	id = make_obj(wk, obj_alias_target);
	struct obj_alias_target *alias_tgt = get_obj_alias_target(wk, id);

	alias_tgt->name = name;
	alias_tgt->depends = deps;

	return id;
}

struct alias_target_iter_ctx {
	obj deps;
};

static enum iteration_result
push_alias_target_deps_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct alias_target_iter_ctx *ctx = _ctx;
	enum obj_type t = get_obj_type(wk, val);
	switch (t) {
	case obj_both_libs: {
		push_alias_target_deps_iter(wk, ctx, get_obj_both_libs(wk, val)->dynamic_lib);
		push_alias_target_deps_iter(wk, ctx, get_obj_both_libs(wk, val)->static_lib);
		break;
	}
	case obj_alias_target:
	case obj_build_target:
	case obj_custom_target: obj_array_push(wk, ctx->deps, val); break;
	default: vm_error_at(wk, val, "expected target but got: %s", obj_type_to_s(t)); return ir_err;
	}

	return ir_cont;
}

FUNC_IMPL(kernel, alias_target, tc_alias_target, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string },
		{ TYPE_TAG_GLOB | tc_build_target | tc_custom_target | tc_alias_target | tc_both_libs },
		ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	L("adding alias target '%s'", get_cstr(wk, an[0].val));

	obj deps_id;
	deps_id = make_obj(wk, obj_array);

	struct alias_target_iter_ctx iter_ctx = {
		.deps = deps_id,
	};

	if (!obj_array_foreach_flat(wk, an[1].val, &iter_ctx, push_alias_target_deps_iter)) {
		return false;
	}

	*res = make_alias_target(wk, an[0].val, deps_id);
	obj_array_push(wk, current_project(wk)->targets, *res);

	return true;
}

FUNC_IMPL(kernel, range, tc_array)
{
	struct range_params params;
	struct args_norm an[]
		= { { obj_number }, { obj_number, .optional = true }, { obj_number, .optional = true }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, 0)) {
		return false;
	}

	int64_t n = get_obj_number(wk, an[0].val);
	if (!rangecheck(wk, an[0].node, 0, UINT32_MAX, n)) {
		return false;
	}
	params.start = n;

	if (an[1].set) {
		int64_t n = get_obj_number(wk, an[1].val);
		if (!rangecheck(wk, an[1].node, params.start, UINT32_MAX, n)) {
			return false;
		}

		params.stop = n;
	} else {
		params.stop = params.start;
		params.start = 0;
	}

	if (an[2].set) {
		int64_t n = get_obj_number(wk, an[2].val);
		if (!rangecheck(wk, an[2].node, 1, UINT32_MAX, n)) {
			return false;
		}
		params.step = n;
	} else {
		params.step = 1;
	}

	*res = make_obj(wk, obj_iterator);
	struct obj_iterator *iter = get_obj_iterator(wk, *res);
	iter->type = obj_iterator_type_range;
	iter->data.range = params;

	return true;
}

/*
 * muon extension funcitons
 */

FUNC_IMPL(kernel, p, tc_any, func_impl_flag_extension | func_impl_flag_allow_impure_args)
{
	struct args_norm an[] = { { tc_any | TYPE_TAG_ALLOW_NULL }, ARG_TYPE_NULL };
	enum kwargs {
		kw_inspect,
		kw_pretty,
	};
	struct args_kw akw[] = {
		[kw_inspect] = { "inspect", tc_bool },
		[kw_pretty] = { "pretty", tc_bool },
		0,
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (akw[kw_inspect].set && get_obj_bool(wk, akw[kw_inspect].val)) {
		obj_inspect(wk, an[0].val);
	} else {
		const char *fmt = akw[kw_pretty].set && get_obj_bool(wk, akw[kw_pretty].val) ? "%#o\n" : "%o\n";
		obj_lprintf(wk, log_info, fmt, an[0].val);
	}

	*res = an[0].val;
	return true;
}

FUNC_IMPL(kernel, is_null, tc_bool, true)
{
	struct args_norm an[] = { { TYPE_TAG_ALLOW_NULL | tc_any }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	if (get_obj_type(wk, an[0].val) == obj_null) {
		*res = obj_bool_true;
	} else {
		*res = obj_bool_false;
	}

	return true;
}

FUNC_IMPL(kernel, typeof, tc_string, true)
{
	struct args_norm an[] = { { TYPE_TAG_ALLOW_NULL | tc_any }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	*res = make_str(wk, obj_type_to_s(get_obj_type(wk, an[0].val)));

	return true;
}

// clang-format off
FUNC_REGISTER(kernel)
{
	if (lang_mode == language_external) {
		FUNC_REGISTER_INHERIT(kernel_build_target, 0);
		FUNC_REGISTER_INHERIT(kernel_configure_file, 0);
		FUNC_REGISTER_INHERIT(kernel_custom_target, 0);
		FUNC_REGISTER_INHERIT(kernel_dependency, 0);
		FUNC_REGISTER_INHERIT(kernel_install, 0);
		FUNC_REGISTER_INHERIT(kernel_options, 0);
		FUNC_REGISTER_INHERIT(kernel_subproject, 0);

		FUNC_IMPL_REGISTER(kernel, add_global_arguments);
		FUNC_IMPL_REGISTER(kernel, add_global_link_arguments);
		FUNC_IMPL_REGISTER(kernel, add_languages);
		FUNC_IMPL_REGISTER(kernel, add_project_arguments);
		FUNC_IMPL_REGISTER(kernel, add_project_dependencies);
		FUNC_IMPL_REGISTER(kernel, add_project_link_arguments);
		FUNC_IMPL_REGISTER(kernel, add_test_setup);
		FUNC_IMPL_REGISTER(kernel, alias_target);
		FUNC_IMPL_REGISTER(kernel, assert);
		FUNC_IMPL_REGISTER(kernel, benchmark);
		FUNC_IMPL_REGISTER(kernel, configuration_data);
		FUNC_IMPL_REGISTER(kernel, debug);
		FUNC_IMPL_REGISTER(kernel, disabler);
		FUNC_IMPL_REGISTER(kernel, environment);
		FUNC_IMPL_REGISTER(kernel, error);
		FUNC_IMPL_REGISTER(kernel, files);
		FUNC_IMPL_REGISTER(kernel, find_program);
		FUNC_IMPL_REGISTER(kernel, generator);
		FUNC_IMPL_REGISTER(kernel, get_variable);
		FUNC_IMPL_REGISTER(kernel, import);
		FUNC_IMPL_REGISTER(kernel, include_directories);
		FUNC_IMPL_REGISTER(kernel, is_disabler);
		FUNC_IMPL_REGISTER(kernel, is_variable);
		FUNC_IMPL_REGISTER(kernel, join_paths);
		FUNC_IMPL_REGISTER(kernel, message);
		FUNC_IMPL_REGISTER(kernel, project);
		FUNC_IMPL_REGISTER(kernel, range);
		FUNC_IMPL_REGISTER(kernel, run_command);
		FUNC_IMPL_REGISTER(kernel, run_target);
		FUNC_IMPL_REGISTER(kernel, set_variable);
		FUNC_IMPL_REGISTER(kernel, subdir);
		FUNC_IMPL_REGISTER(kernel, subdir_done);
		FUNC_IMPL_REGISTER(kernel, summary);
		FUNC_IMPL_REGISTER(kernel, test);
		FUNC_IMPL_REGISTER(kernel, unset_variable);
		FUNC_IMPL_REGISTER(kernel, warning);
		// non-standard muon extensions
		FUNC_IMPL_REGISTER(kernel, p);
	} else if (lang_mode == language_internal) {
		FUNC_REGISTER_INHERIT(kernel_configure_file, 0);

		FUNC_IMPL_REGISTER(kernel, assert);
		FUNC_IMPL_REGISTER(kernel, configuration_data);
		FUNC_IMPL_REGISTER(kernel, debug);
		FUNC_IMPL_REGISTER(kernel, disabler);
		FUNC_IMPL_REGISTER(kernel, environment);
		FUNC_IMPL_REGISTER(kernel, error);
		FUNC_IMPL_REGISTER(kernel, files);
		FUNC_IMPL_REGISTER(kernel, find_program);
		FUNC_IMPL_REGISTER(kernel, get_variable);
		FUNC_IMPL_REGISTER(kernel, import);
		FUNC_IMPL_REGISTER(kernel, is_disabler);
		FUNC_IMPL_REGISTER(kernel, is_variable);
		FUNC_IMPL_REGISTER(kernel, join_paths);
		FUNC_IMPL_REGISTER(kernel, message);
		FUNC_IMPL_REGISTER(kernel, range);
		FUNC_IMPL_REGISTER(kernel, run_command);
		FUNC_IMPL_REGISTER(kernel, set_variable);
		FUNC_IMPL_REGISTER(kernel, unset_variable);
		FUNC_IMPL_REGISTER(kernel, warning);

		FUNC_IMPL_REGISTER(kernel, p);
		FUNC_IMPL_REGISTER(kernel, print);
		FUNC_IMPL_REGISTER(kernel, is_null);
		FUNC_IMPL_REGISTER(kernel, typeof);
	} else if (lang_mode == language_opts) {
		FUNC_REGISTER_INHERIT(kernel_options, 0);

		FUNC_IMPL_REGISTER(kernel, p);
	}
}
