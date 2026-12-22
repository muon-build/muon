/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include <string.h>

#include "error.h"
#include "functions/kernel/options.h"
#include "lang/analyze.h"
#include "lang/typecheck.h"
#include "options.h"
#include "platform/assert.h"

static bool
build_option_type_from_s(struct workspace *wk, uint32_t node, uint32_t name, enum build_option_type *res)
{
	static const char *build_option_type_name[] = {
		[op_string] = "string",
		[op_boolean] = "boolean",
		[op_combo] = "combo",
		[op_integer] = "integer",
		[op_array] = "array",
		[op_feature] = "feature",
		[op_shell_array] = "shell_array",
	};

	enum build_option_type type;
	for (type = 0; type < build_option_type_count; ++type) {
		if (type == op_shell_array
			&& initializing_builtin_options_state == initializing_builtin_options_state_none) {
			continue;
		}

		if (strcmp(build_option_type_name[type], get_cstr(wk, name)) == 0) {
			*res = type;
			return true;
		}
	}

	vm_error_at(wk, node, "invalid option type '%s'", get_cstr(wk, name));
	return false;
}

static bool
validate_option_name(struct workspace *wk, uint32_t err_node, obj name)
{
	if (initializing_builtin_options_state != initializing_builtin_options_state_none) {
		return true;
	}

	uint32_t i;
	const struct str *s = get_str(wk, name);
	for (i = 0; i < s->len; ++i) {
		if (('a' <= s->s[i] && s->s[i] <= 'z') || ('A' <= s->s[i] && s->s[i] <= 'Z')
			|| ('0' <= s->s[i] && s->s[i] <= '9') || (s->s[i] == '-') || (s->s[i] == '_')) {
			continue;
		}

		vm_error_at(wk, err_node, "option name may not contain '%c'", s->s[i]);
		return false;
	}

	return true;
}

bool
func_option_common(struct workspace *wk, struct args_norm* an, struct func_option_common_result *res)
{
	*res = (struct func_option_common_result){ 0 };

	enum kwargs {
		kw_type,
		kw_value,
		kw_description,
		kw_choices,
		kw_max,
		kw_min,
		kw_yield,
		kw_deprecated,
		kwargs_count,
		kw_kind = kwargs_count,
		kw_per_machine,
		kw_inherit_env,
	};

	struct args_kw akw[] = { [kw_type] = { "type", obj_string },
		[kw_value] = { "value", tc_any },
		[kw_description] = { "description", obj_string },
		[kw_choices] = { "choices", obj_array },
		[kw_max] = { "max", obj_number },
		[kw_min] = { "min", obj_number },
		[kw_yield] = { "yield", obj_bool },
		[kw_deprecated] = { "deprecated", COMPLEX_TYPE_PRESET(tc_cx_options_deprecated_kw) },
		[kw_kind] = { 0 },
		[kw_per_machine] = { 0 },
		[kw_inherit_env] = { 0 },
		0 };

	if (initializing_builtin_options_state != initializing_builtin_options_state_none) {
		akw[kw_kind] = (struct args_kw){ "kind", tc_string };
		akw[kw_per_machine] = (struct args_kw){ "per_machine", tc_bool };
		akw[kw_inherit_env] = (struct args_kw){ "inherit_env", COMPLEX_TYPE_PRESET(tc_cx_list_of_str) };
	}

	if (!pop_args(wk, an, akw)) {
		return false;
	}

	if (!akw[kw_type].set) {
		vm_error(wk, "missing required keyword 'type'");
		return false;
	}

	enum build_option_type type;
	if (!build_option_type_from_s(wk, akw[kw_type].node, akw[kw_type].val, &type)) {
		return false;
	}

	enum keyword_req {
		kw_opt, // optional
		kw_req, // required
		kw_inv, // invalid
	};

	static const enum keyword_req keyword_validity[build_option_type_count][kwargs_count] = {
		/*               kw_type, kw_value, kw_description, kw_choices, kw_max, kw_min, kw_yield, kw_deprecated */
		[op_string]  = { kw_req,  kw_opt,   kw_opt,         kw_inv,     kw_inv, kw_inv, kw_opt,   kw_opt, },
		[op_boolean] = { kw_req,  kw_opt,   kw_opt,         kw_inv,     kw_inv, kw_inv, kw_opt,   kw_opt, },
		[op_combo]   = { kw_req,  kw_opt,   kw_opt,         kw_req,     kw_inv, kw_inv, kw_opt,   kw_opt, },
		[op_integer] = { kw_req,  kw_req,   kw_opt,         kw_inv,     kw_opt, kw_opt, kw_opt,   kw_opt, },
		[op_array]   = { kw_req,  kw_opt,   kw_opt,         kw_opt,     kw_inv, kw_inv, kw_opt,   kw_opt, },
		[op_feature] = { kw_req,  kw_opt,   kw_opt,         kw_inv,     kw_inv, kw_inv, kw_opt,   kw_opt, },
	};

	uint32_t i;
	for (i = 0; i < kwargs_count; ++i) {
		switch (keyword_validity[type][i]) {
		case kw_opt: break;
		case kw_inv:
			if (akw[i].set) {
				vm_error_at(wk, akw[i].node, "invalid keyword for option type");
				return false;
			}
			break;
		case kw_req:
			if (!akw[i].set) {
				vm_error(wk, "missing keyword '%s' for option type", akw[i].key);
				return false;
			}
			break;
		default: assert(false && "unreachable");
		}
	}

	obj val = 0;
	if (akw[kw_value].set) {
		val = akw[kw_value].val;
	} else {
		switch (type) {
		case op_string: val = make_str(wk, ""); break;
		case op_boolean: val = make_obj_bool(wk, true); break;
		case op_combo:
			if (!get_obj_array(wk, akw[kw_choices].val)->len) {
				vm_error_at(wk, akw[kw_choices].node, "combo option with no choices");
				return false;
			}

			val = obj_array_index(wk, akw[kw_choices].val, 0);
			break;
		case op_array:
		case op_shell_array:
			if (akw[kw_choices].set) {
				val = akw[kw_choices].val;
			} else {
				val = make_obj(wk, obj_array);
			}
			break;
		case op_feature:
			val = make_obj(wk, obj_feature_opt);
			set_obj_feature_opt(wk, val, feature_opt_auto);
			break;
		default: UNREACHABLE_RETURN;
		}
	}

	res->option = make_obj(wk, obj_option);
	struct obj_option *o = get_obj_option(wk, res->option);
	o->type = type;
	o->val = val;
	o->min = akw[kw_min].val;
	o->max = akw[kw_max].val;
	o->choices = akw[kw_choices].val;
	o->yield = akw[kw_yield].set && get_obj_bool(wk, akw[kw_yield].val);
	o->description = akw[kw_description].val;
	o->deprecated = akw[kw_deprecated].val;
	o->inherit_env = akw[kw_inherit_env].val;
	o->ip = wk->vm.ip - 1;

	if (akw[kw_kind].set) {
		if (str_eql(&STR("default"), get_str(wk, akw[kw_kind].val))) {
			o->kind = build_option_kind_default;
		} else if (str_eql(&STR("prefixed_dir"), get_str(wk, akw[kw_kind].val))) {
			o->kind = build_option_kind_prefixed_dir;
		} else {
			vm_error_at(wk, akw[kw_kind].node, "invalid kind: %o", akw[kw_kind].val);
			return false;
		}
	}

	if (get_obj_bool_with_default(wk, akw[kw_per_machine].val, false)) {
		res->flags |= create_option_flag_per_machine;
	}
	return true;
}

bool
func_option_bind(struct workspace *wk, uint32_t node, obj name, obj option, enum create_option_flag flags)
{
	struct obj_option *o = get_obj_option(wk, option);
	o->name = name;

	obj opts;
	if (wk->projects.len) {
		if (!validate_option_name(wk, node, name)) {
			return false;
		}

		opts = current_project(wk)->opts;
	} else {
		opts = wk->global_opts;
	}

	if (!create_option(wk, opts, option, o->val, flags)) {
		return false;
	}

	return true;
}

FUNC_IMPL(kernel, option, 0, true)
{
	struct func_option_common_result r;
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };
	if (!func_option_common(wk, an, &r)) {
		return false;
	}

	return func_option_bind(wk, an[0].node, an[0].val, r.option, r.flags);
}

bool
rewrite_option_value(struct workspace *wk, const struct obj_option *o, const struct str *name, obj *res)
{
	if (str_eql(name, &STR("b_sanitize"))) {
		if (!get_obj_array(wk, o->val)->len) {
			*res = make_str(wk, "none");
		} else {
			obj sorted;
			obj_array_sort(wk, 0, o->val, obj_array_sort_by_str, &sorted);
			obj_array_join(wk, false, sorted, make_str(wk, ","), res);
		}
		return true;
	} else if (str_eql(name, &STR("optimization"))) {
		struct opt_buildtype_info info = get_option_buildtype_info(wk, current_project(wk), 0);
		*res = vm_enum_to_obj(wk, enum compiler_optimization_lvl, info.opt);
		return true;
	} else if (str_eql(name, &STR("debug"))) {
		struct opt_buildtype_info info = get_option_buildtype_info(wk, current_project(wk), 0);
		*res = make_obj_bool(wk, info.debug);
		return true;
	}

	return false;
}

FUNC_IMPL(kernel, get_option, tc_string | tc_number | tc_bool | tc_feature_opt | tc_array)
{
	struct args_norm an[] = { { obj_string }, ARG_TYPE_NULL };

	if (!pop_args(wk, an, NULL)) {
		return false;
	}

	const struct str *opt_name = get_str(wk, an[0].val);
	obj opt;
	if (!get_option(wk, current_project(wk), opt_name, &opt)) {
		if (wk->vm.in_analyzer && !current_project(wk)) {
			*res = make_typeinfo(wk, tc_string | tc_number | tc_bool | tc_feature_opt | tc_array);
			return true;
		}

		vm_error_at(wk, an[0].node, "undefined option");
		return false;
	}

	struct obj_option *o = get_obj_option(wk, opt);

	if (rewrite_option_value(wk, o, opt_name, res)) {
		return true;
	}

	if (wk->vm.in_analyzer) {
		type_tag t = 0;
		switch (o->type) {
		case op_string: t = tc_string; break;
		case op_boolean: t = tc_bool; break;
		case op_combo: t = COMPLEX_TYPE(o->choices, complex_type_enum); break;
		case op_integer: t = tc_number; break;
		case op_shell_array: t = tc_array; break;
		case op_array: t = tc_array; break;
		case op_feature: t = tc_feature_opt; break;
		default: UNREACHABLE;
		}

		*res = make_typeinfo(wk, t);
	} else {
		*res = o->val;
	}
	return true;
}

FUNC_REGISTER(kernel_options)
{
	if (lang_mode == language_external || lang_mode == language_internal) {
		FUNC_IMPL_REGISTER(kernel, get_option);
	} else if (lang_mode == language_opts) {
		FUNC_IMPL_REGISTER(kernel, option);
	}
}
