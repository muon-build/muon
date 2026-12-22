/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-FileCopyrightText: Eli Schwartz <eschwartz@archlinux.org>
 * SPDX-FileCopyrightText: illiliti <illiliti@dimension.sh>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include "args.h"
#include "backend/common_args.h"
#include "backend/output.h"
#include "buf_size.h"
#include "coerce.h"
#include "error.h"
#include "functions/external_program.h"
#include "functions/kernel.h"
#include "functions/kernel/dependency.h"
#include "functions/meson.h"
#include "lang/func_lookup.h"
#include "lang/object_iterators.h"
#include "lang/typecheck.h"
#include "lang/types.h"
#include "options.h"
#include "platform/assert.h"
#include "platform/path.h"
#include "toolchains.h"
#include "version.h"

FUNC_IMPL(meson, get_compiler, tc_compiler, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	struct compiler_language l;
	if (!s_to_compiler_language(wk, get_str(wk, an[0].val), &l)
		|| !obj_dict_get_language(
			wk, current_project(wk)->toolchains[coerce_machine_kind(wk, &akw[kw_native])], l, res)) {
		vm_error_at(wk, an[0].node, "no compiler found for '%s'", get_cstr(wk, an[0].val));
		return false;
	}

	return true;
}

FUNC_IMPL(meson, project_name, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->cfg.name;
	return true;
}

FUNC_IMPL(meson, project_license, tc_array, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->cfg.license;
	if (!*res) {
		*res = make_obj(wk, obj_array);
	}
	return true;
}

FUNC_IMPL(meson, project_license_files, tc_array, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->cfg.license_files;
	if (!*res) {
		*res = make_obj(wk, obj_array);
	}
	return true;
}

FUNC_IMPL(meson, project_version, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->cfg.version;
	return true;
}

FUNC_IMPL(meson, version, tc_string)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_str(wk, muon_version.meson_compat);
	return true;
}

FUNC_IMPL(meson, current_source_dir, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->cwd;
	return true;
}

FUNC_IMPL(meson, current_build_dir, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->build_dir;
	return true;
}

FUNC_IMPL(meson, export_module, 0, func_impl_flag_impure | func_impl_flag_extension)
{
	struct args_norm an[] = { { obj_string }, { obj_module }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	struct project *proj = current_project(wk);
	if (!proj->module_exports) {
		proj->module_exports = make_obj(wk, obj_dict);
	}
	obj_dict_set(wk, proj->module_exports, an[0].val, an[1].val);
	return true;
}

FUNC_IMPL(meson, project_source_root, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->source_root;
	return true;
}

FUNC_IMPL(meson, project_build_root, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = current_project(wk)->build_root;
	return true;
}

FUNC_IMPL(meson, global_source_root, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_str(wk, wk->source_root);
	return true;
}

FUNC_IMPL(meson, global_build_root, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_str(wk, wk->build_root);
	return true;
}

FUNC_IMPL(meson, build_options, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	obj options = ca_regenerate_build_command(wk, true);

	// remove the build directory from options
	obj_array_pop(wk, options);

	*res = join_args_shell(wk, options);
	return true;
}

FUNC_IMPL(meson, is_subproject, tc_bool, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_obj_bool(wk, wk->cur_project != 0);
	return true;
}

FUNC_IMPL(meson, backend, tc_string, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	switch (get_option_backend(wk)) {
	case backend_ninja: *res = make_str(wk, "ninja"); break;
	case backend_xcode: *res = make_str(wk, "xcode"); break;
	}

	return true;
}

static bool
is_cross_build(void)
{
	return !machine_definitions_eql(&build_machine, &host_machine);
}

FUNC_IMPL(meson, is_cross_build, tc_bool, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_obj_bool(wk, is_cross_build());
	return true;
}

FUNC_IMPL(meson, is_unity, tc_bool, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	*res = make_obj_bool(wk, false);
	return true;
}

FUNC_IMPL(meson, override_dependency, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, { obj_dependency }, ARG_TYPE_NULL };
	enum kwargs {
		kw_static,
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_static] = { "static", obj_bool },
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum machine_kind machine = coerce_machine_kind(wk, &akw[kw_native]);

	bool static_dep = false;
	if (akw[kw_static].set) {
		if (get_obj_bool(wk, akw[kw_static].val)) {
			static_dep = true;
		} else {
			static_dep = false;
		}
	} else {
		switch (get_option_default_library(wk)) {
		case tgt_static_library: static_dep = true; break;
		default: static_dep = false; break;
		}
	}

	obj *override_dicts = static_dep ? wk->dep_overrides_static : wk->dep_overrides_dynamic;

	obj d = make_obj(wk, obj_dependency);
	{
		// Clone this dependency and set its name to the name of the override
		struct obj_dependency *dep = get_obj_dependency(wk, d);
		*dep = *get_obj_dependency(wk, an[1].val);
		dep->name = an[0].val;
	}

	obj_dict_set(wk, override_dicts[machine], an[0].val, d);

	if (get_obj_dependency(wk, d)->machine == machine_kind_either && !akw[kw_native].set)
	{
		obj_dict_set(wk, override_dicts[machine_kind_build], an[0].val, d);
	}
	return true;
}

static bool
check_no_previous_override_find_program(struct workspace *wk, enum machine_kind machine, obj name, uint32_t err_node)
{
	obj loc;
	if (obj_dict_index(wk, wk->find_program_override_locations[machine], name, &loc)) {
		vm_error_at(wk,
			err_node,
			"the program %o has already been overridden for the %s machine",
			name,
			machine_kind_to_s(machine));

		vm_diagnostic(wk, loc, log_note, 0, "previous override here");

		return false;
	}
	return true;
}

FUNC_IMPL(meson, override_find_program, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, { COMPLEX_TYPE_PRESET(tc_cx_override_find_program) }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	enum machine_kind machine = coerce_machine_kind(wk, &akw[kw_native]);

	if (!check_no_previous_override_find_program(wk, machine, an[0].val, an[0].node)) {
		return false;
	}
	if (!akw[kw_native].set) {
		if (!check_no_previous_override_find_program(wk, machine_kind_build, an[0].val, an[0].node)) {
			return false;
		}
	}

	obj override;
	enum obj_type t = get_obj_type(wk, an[1].val);
	if (t == obj_external_program || t == obj_python_installation) {
		override = an[1].val;
	} else {
		override = make_obj(wk, obj_external_program);
		struct obj_external_program *ep = get_obj_external_program(wk, override);
		ep->found = true;

		struct project *proj = current_project(wk);
		ep->ver = (proj && !proj->cfg.no_version) ? proj->cfg.version : make_str(wk, "unknown");

		obj cmd_array = 0;

		switch (t) {
		case obj_array: cmd_array = an[1].val; break;
		case obj_build_target:
		case obj_custom_target: ep->impl.build_target = an[1].val; break;
		case obj_file:
			cmd_array = make_obj(wk, obj_array);
			obj_array_push(wk, cmd_array, *get_obj_file(wk, an[1].val));
			break;
		default: UNREACHABLE;
		}

		if (cmd_array) {
			uint32_t len = get_obj_array(wk, cmd_array)->len;
			if (!len) {
				vm_error_at(wk, an[1].node, "command array must not be empty");
				return false;
			}

			obj argv0 = obj_array_get_head(wk, cmd_array);
			obj found_prog;
			struct find_program_ctx find_program_ctx = {
				.node = an[1].node,
				.res = &found_prog,
				.requirement = requirement_required,
				.machine = machine,
				.dont_check_overrides = true,
			};

			if (!find_program(wk, &find_program_ctx, argv0)) {
				return false;
			} else if (!find_program_ctx.found) {
				vm_error_at(wk, an[1].node, "%o not found", argv0);
				return false;
			}

			obj cmd_array_tail = obj_array_slice(wk, cmd_array, 1, len);
			struct obj_external_program *found_ep = get_obj_external_program(wk, found_prog);
			obj found_cmd_array = obj_external_program_cmd_array(wk, found_ep, 0);

			if (len == 1) {
				ep->impl.original_argv0 = found_ep->impl.original_argv0;
			}

			obj_array_dup(wk, found_cmd_array, &ep->impl.cmd_array);
			obj_array_extend(wk, ep->impl.cmd_array, cmd_array_tail);
		}
	}

	obj_dict_set(wk, wk->find_program_overrides[machine], an[0].val, override);
	obj_dict_set(wk, wk->find_program_override_locations[machine], an[0].val, an[0].node);
	if (!akw[kw_native].set) {
		obj_dict_set(wk, wk->find_program_overrides[machine_kind_build], an[0].val, override);
		obj_dict_set(wk, wk->find_program_override_locations[machine_kind_build], an[0].val, an[0].node);
	}
	return true;
}

struct process_script_commandline_ctx {
	uint32_t node;
	obj arr;
	bool allow_not_built;
	bool make_deps_default;
};

static bool
process_script_commandline(struct workspace *wk, struct process_script_commandline_ctx *ctx, obj val)
{
	enum obj_type t = get_obj_type(wk, val);

	switch (t) {
	case obj_string: {
		if (get_obj_array(wk, ctx->arr)->len) {
			obj_array_push(wk, ctx->arr, val);
		} else {
			obj found_prog;
			struct find_program_ctx find_program_ctx = {
				.node = ctx->node,
				.res = &found_prog,
				.requirement = requirement_required,
				.machine = machine_kind_build,
			};

			if (!find_program(wk, &find_program_ctx, val)) {
				return false;
			} else if (!find_program_ctx.found) {
				vm_error_at(wk, ctx->node, "%o not found", val);
				return false;
			}

			obj cmd_array = obj_external_program_cmd_array(wk, get_obj_external_program(wk, found_prog), 0);
			obj_array_extend(wk, ctx->arr, cmd_array);
		}
		break;
	}
	case obj_custom_target: {
		if (!ctx->allow_not_built) {
			goto type_error;
		}

		struct obj_custom_target *o = get_obj_custom_target(wk, val);
		if (ctx->make_deps_default) {
			o->flags |= custom_target_build_by_default;
		}

		obj val;
		obj_array_for(wk, o->output, val) {
			obj_array_push(wk, ctx->arr, *get_obj_file(wk, val));
		}
		break;
	}
	case obj_build_target: {
		if (!ctx->allow_not_built) {
			goto type_error;
		}

		struct obj_build_target *o = get_obj_build_target(wk, val);

		if (ctx->make_deps_default) {
			o->flags |= build_tgt_flag_build_by_default;
		}
	}
	//fallthrough
	case obj_external_program:
	case obj_python_installation:
	case obj_file: {
		obj str, args, _original_argv0;
		if (!coerce_executable(wk, ctx->node, val, &str, &args, &_original_argv0)) {
			return false;
		}

		obj_array_push(wk, ctx->arr, str);
		if (args) {
			obj_array_extend_nodup(wk, ctx->arr, args);
		}
		break;
	}
	default:
type_error:
		vm_error_at(wk, ctx->node, "invalid type for script commandline '%s'", obj_type_to_s(t));
		return false;
	}

	return true;
}

FUNC_IMPL(meson, add_install_script, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_exe }, ARG_TYPE_NULL };
	enum kwargs {
		kw_install_tag, // ignored
		kw_skip_if_destdir,
		kw_dry_run,
	};
	struct args_kw akw[] = {
		[kw_install_tag] = { "install_tag", obj_string },
		[kw_skip_if_destdir] = { "skip_if_destdir", obj_bool },
		[kw_dry_run] = { "dry_run", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	struct process_script_commandline_ctx ctx = {
		.node = an[0].node,
		.allow_not_built = true,
		.make_deps_default = true,
	};
	ctx.arr = make_obj(wk, obj_array);

	obj v;
	obj_array_flat_for_(wk, an[0].val, v, iter) {
		if (!process_script_commandline(wk, &ctx, v)) {
			obj_array_flat_iter_end(wk, &iter);
			return false;
		}
	}

	if (!akw[kw_skip_if_destdir].set) {
		akw[kw_skip_if_destdir].val = make_obj_bool(wk, false);
	}

	if (!akw[kw_dry_run].set) {
		akw[kw_dry_run].val = make_obj_bool(wk, false);
	}

	obj install_script;
	install_script = make_obj(wk, obj_array);
	obj_array_push(wk, install_script, akw[kw_skip_if_destdir].val);
	obj_array_push(wk, install_script, akw[kw_dry_run].val);
	obj_array_push(wk, install_script, ctx.arr);
	obj_array_push(wk, wk->install_scripts, install_script);
	return true;
}

FUNC_IMPL(meson, add_postconf_script, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_exe }, ARG_TYPE_NULL };
	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	struct process_script_commandline_ctx ctx = {
		.node = an[0].node,
	};
	ctx.arr = make_obj(wk, obj_array);

	obj v;
	obj_array_flat_for_(wk, an[0].val, v, iter) {
		if (!process_script_commandline(wk, &ctx, v)) {
			obj_array_flat_iter_end(wk, &iter);
			return false;
		}
	}

	obj_array_push(wk, wk->postconf_scripts, ctx.arr);
	return true;
}

FUNC_IMPL(meson, add_dist_script, 0, func_impl_flag_impure)
{
	struct args_norm an[] = { { TYPE_TAG_GLOB | tc_exe }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	struct process_script_commandline_ctx ctx = {
		.node = an[0].node,
		.allow_not_built = true,
	};
	ctx.arr = make_obj(wk, obj_array);

	obj v;
	obj_array_flat_for_(wk, an[0].val, v, iter) {
		if (!process_script_commandline(wk, &ctx, v)) {
			obj_array_flat_iter_end(wk, &iter);
			return false;
		}
	}

	// TODO: uncomment when muon dist is implemented
	/* obj_array_push(wk, wk->dist_scripts, ctx.arr); */
	return true;
}

static bool
meson_get_property(struct workspace *wk, obj dict, obj key, obj fallback, obj *res)
{
	if (obj_dict_index(wk, dict, key, res)) {
		return true;
	}

	if (fallback) {
		*res = fallback;
		return true;
	}

	vm_error(wk, "unknown property %o", key);
	return false;
}

FUNC_IMPL(meson, get_cross_property, tc_any, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, { tc_any, .optional = true }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	return meson_get_property(wk, wk->machine_properties[machine_kind_host], an[0].val, an[1].val, res);
}

FUNC_IMPL(meson, has_external_property, tc_any, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj dict = wk->machine_properties[coerce_machine_kind(wk, &akw[kw_native])];
	obj _;
	*res = make_obj_bool(wk, obj_dict_index(wk, dict, an[0].val, &_));
	return true;
}

FUNC_IMPL(meson, get_external_property, tc_any, func_impl_flag_impure)
{
	struct args_norm an[] = { { obj_string }, { tc_any, .optional = true }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	return meson_get_property(
		wk, wk->machine_properties[coerce_machine_kind(wk, &akw[kw_native])], an[0].val, an[1].val, res);
}

FUNC_IMPL(meson, can_run_host_binaries, tc_bool, func_impl_flag_impure)
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	if (is_cross_build()) {
		obj exe_wrapper;
		get_option_value(wk, current_project(wk), "b_host_exe_wrapper", &exe_wrapper);
		if (get_obj_array(wk, exe_wrapper)->len) {
			*res = obj_bool_true;
		} else {
			*res = obj_bool_false;
		}
	} else {
		*res = obj_bool_true;
	}

	return true;
}

FUNC_IMPL(meson, add_devenv, 0, func_impl_flag_impure)
{
	struct args_norm an[] = {
		{ complex_type_preset_get(wk, tc_cx_coercible_env) },
		ARG_TYPE_NULL,
	};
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

	obj env;
	if (!coerce_environment(wk, an[0].node, an[0].val, mode, 0, akw[kw_separator].val, &env)) {
		return false;
	}

	if (!wk->devenv) {
		wk->devenv = make_obj(wk, obj_array);
	}
	obj_array_push(wk, wk->devenv, env);

	return true;
}

static obj
compiler_dict_to_str_dict(struct workspace *wk, obj d[machine_kind_count])
{
	obj res;
	res = make_obj(wk, obj_dict);

	for (enum machine_kind machine = 0; machine < machine_kind_count; ++machine) {
		obj r;
		r = make_obj(wk, obj_dict);

		obj k, v;
		obj_dict_for(wk, d[machine], k, v) {
			struct compiler_language l = { k };
			obj_dict_set(wk, r, make_str(wk, compiler_language_to_s(wk, l)), v);
		}

		obj_dict_set(wk, res, make_str(wk, machine_kind_to_s(machine)), r);
	}

	return res;
}

FUNC_IMPL(meson,
	project,
	tc_dict,
	func_impl_flag_impure,
	.desc = "return a dict containing read-only properties of the current project")
{
	if (!pop_args(wk, NULL, NULL)) {
		return false;
	}

	struct project *proj = current_project(wk);

	*res = make_obj(wk, obj_dict);

	if (!proj) {
		return true;
	}

	obj_dict_set(wk, *res, make_str(wk, "opts"), proj->opts);
	obj_dict_set(wk, *res, make_str(wk, "toolchains"), compiler_dict_to_str_dict(wk, proj->toolchains));
	obj_dict_set(wk, *res, make_str(wk, "args"), compiler_dict_to_str_dict(wk, proj->args));
	obj_dict_set(wk, *res, make_str(wk, "link_args"), compiler_dict_to_str_dict(wk, proj->link_args));
	return true;
}

FUNC_IMPL(meson,
	register_dependency_handler,
	0,
	func_impl_flag_impure,
	.desc = "register custom callbacks to run when a specific dependency lookup is invoked")
{
	struct args_norm an[] = {
		{ tc_string },
		ARG_TYPE_NULL,
	};
	enum kwargs {
		kw_pkgconfig,
		kw_builtin,
		kw_system,
		kw_config_tool,
		kw_order,
	};
	struct args_kw akw[] = {
		[kw_pkgconfig] = { "pkgconfig", tc_closure },
		[kw_builtin] = { "builtin", tc_closure },
		[kw_system] = { "system", tc_closure },
		[kw_config_tool] = { "config_tool", tc_closure },
		[kw_order] = { "order", TYPE_TAG_LISTIFY | tc_string },
		0,
	};
	const struct {
		enum kwargs kw;
		enum dependency_lookup_method method;
	} kwarg_to_method[] = {
		{ kw_pkgconfig, dependency_lookup_method_pkgconfig },
		{ kw_builtin, dependency_lookup_method_builtin },
		{ kw_system, dependency_lookup_method_system },
		{ kw_config_tool, dependency_lookup_method_config_tool },
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj handler_dict;
	handler_dict = make_obj(wk, obj_dict);

	bool set_any = false;

	if (akw[kw_order].set) {
		obj method;
		obj_array_for(wk, akw[kw_order].val, method) {
			enum dependency_lookup_method m;
			if (!dependency_lookup_method_from_s(get_str(wk, method), &m)) {
				vm_error_at(wk, akw[kw_order].node, "invalid dependency method %o", method);
				return false;
			}

			uint32_t i;
			enum kwargs kw = 0;
			for (i = 0; i < ARRAY_LEN(kwarg_to_method); ++i) {
				if (m == kwarg_to_method[i].method) {
					kw = kwarg_to_method[i].kw;
					break;
				}
			}

			obj v = akw[i].val;
			if (i == ARRAY_LEN(kwarg_to_method) || !akw[kw].set) {
				v = obj_bool_true;
			}

			obj_dict_seti(wk, handler_dict, m, v);
			set_any = true;
		}
	} else {
		uint32_t i;
		for (i = 0; i < ARRAY_LEN(kwarg_to_method); ++i) {
			enum kwargs kw = kwarg_to_method[i].kw;
			if (!akw[kw].set) {
				continue;
			}

			obj_dict_seti(wk, handler_dict, kwarg_to_method[i].method, akw[i].val);
			set_any = true;
		}
	}

	if (!set_any) {
		vm_error(wk, "No handlers defined.");
	}

	obj_dict_set(wk, wk->dependency_handlers, an[0].val, handler_dict);
	return true;
}

FUNC_IMPL(meson,
	argv0,
	tc_string,
	func_impl_flag_impure,
	.desc = "returns the argv[0] that was used to invoke muon itself")
{
	if (!pop_args(wk, 0, 0)) {
		return false;
	}

	*res = make_str(wk, wk->argv0);
	return true;
}

FUNC_IMPL(meson,
	private_dir,
	tc_string,
	func_impl_flag_impure,
	.desc = "returns the path to muon's private directory in the build folder")
{
	if (!pop_args(wk, 0, 0)) {
		return false;
	}

	*res = make_str(wk, output_path.private_dir);
	return true;
}

FUNC_IMPL(meson,
	has_compiler,
	tc_bool,
	func_impl_flag_impure,
	.desc = "returns whether or not a compiler for the given language has been configured")
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	struct compiler_language l;
	if (!s_to_compiler_language(wk, get_str(wk, an[0].val), &l)) {
		vm_error_at(wk, an[0].node, "unknown compiler language: '%s'", get_cstr(wk, an[0].val));
		return false;
	}

	obj _;
	*res = make_obj_bool(wk,
		obj_dict_get_language(wk, current_project(wk)->toolchains[coerce_machine_kind(wk, &akw[kw_native])], l, &_));

	return true;
}

FUNC_IMPL(meson,
	set_external_properties,
	0,
	func_impl_flag_impure,
	.desc = "set properties to be accessed by meson.get_cross_property() and meson.get_external_property()")
{
	struct args_norm an[] = { { tc_dict }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj *dest = &wk->machine_properties[coerce_machine_kind(wk, &akw[kw_native])];

	obj merged;
	obj_dict_merge(wk, *dest, an[0].val, &merged);
	*dest = merged;

	return true;
}

FUNC_IMPL(meson, set_option, 0, func_impl_flag_impure, .desc = "set the value of an option as if it were set on the commandline")
{
	struct args_norm an[]
		= { { obj_string }, { tc_feature_opt | tc_string | tc_bool | tc_number | tc_array }, ARG_TYPE_NULL };
	enum kwargs {
		kw_native,
	};
	struct args_kw akw[] = {
		[kw_native] = { "native", obj_bool },
		0,
	};

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (wk->projects.len) {
		vm_error(wk, "set_option may only be called prior to any project() call");
		return false;
	}

	enum machine_kind m = coerce_machine_kind(wk, &akw[kw_native]);

	struct parse_and_set_option_params params = {
		.node = wk->vm.ip - 1,
		.opt = an[0].val,
		.value = an[1].val,
		.flags = parse_and_set_option_flag_have_value
			 | parse_and_set_option_flag_push_option_override_if_not_found,
		.source = option_value_source_commandline,
		.machine = m,
		.have_machine = true,
	};

	return parse_and_set_option(wk, &params);
}

FUNC_REGISTER(meson)
{
	FUNC_IMPL_REGISTER(meson, add_devenv);
	FUNC_IMPL_REGISTER(meson, add_dist_script);
	FUNC_IMPL_REGISTER(meson, add_install_script);
	FUNC_IMPL_REGISTER(meson, add_postconf_script);
	FUNC_IMPL_REGISTER(meson, backend);
	FUNC_IMPL_REGISTER(meson, build_options);
	FUNC_IMPL_REGISTER(meson, can_run_host_binaries);
	FUNC_IMPL_REGISTER_ALIAS(meson, can_run_host_binaries, has_exe_wrapper);
	FUNC_IMPL_REGISTER(meson, current_build_dir);
	FUNC_IMPL_REGISTER(meson, current_source_dir);
	FUNC_IMPL_REGISTER(meson, export_module);
	FUNC_IMPL_REGISTER(meson, get_compiler);
	FUNC_IMPL_REGISTER(meson, get_cross_property);
	FUNC_IMPL_REGISTER(meson, get_external_property);
	FUNC_IMPL_REGISTER(meson, global_build_root);
	FUNC_IMPL_REGISTER_ALIAS(meson, global_build_root, build_root);
	FUNC_IMPL_REGISTER(meson, global_source_root);
	FUNC_IMPL_REGISTER_ALIAS(meson, global_source_root, source_root);
	FUNC_IMPL_REGISTER(meson, has_external_property);
	FUNC_IMPL_REGISTER(meson, is_cross_build);
	FUNC_IMPL_REGISTER(meson, is_subproject);
	FUNC_IMPL_REGISTER(meson, is_unity);
	FUNC_IMPL_REGISTER(meson, override_dependency);
	FUNC_IMPL_REGISTER(meson, override_find_program);
	FUNC_IMPL_REGISTER(meson, project_build_root);
	FUNC_IMPL_REGISTER(meson, project_license);
	FUNC_IMPL_REGISTER(meson, project_license_files);
	FUNC_IMPL_REGISTER(meson, project_name);
	FUNC_IMPL_REGISTER(meson, project_source_root);
	FUNC_IMPL_REGISTER(meson, project_version);
	FUNC_IMPL_REGISTER(meson, version);

	if (lang_mode == language_internal) {
		FUNC_IMPL_REGISTER(meson, project);
		FUNC_IMPL_REGISTER(meson, register_dependency_handler);
		FUNC_IMPL_REGISTER(meson, argv0);
		FUNC_IMPL_REGISTER(meson, private_dir);
		FUNC_IMPL_REGISTER(meson, has_compiler);
		FUNC_IMPL_REGISTER(meson, set_external_properties);
		FUNC_IMPL_REGISTER(meson, set_option);
	}
}
