/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "backend/output.h"
#include "buf_size.h"
#include "embedded.h"
#include "error.h"
#include "formats/ansi.h"
#include "functions/kernel/options.h"
#include "functions/modules/subprojects.h"
#include "lang/analyze.h"
#include "lang/object_iterators.h"
#include "lang/serial.h"
#include "lang/typecheck.h"
#include "log.h"
#include "options.h"
#include "platform/assert.h"
#include "platform/filesystem.h"
#include "platform/os.h"
#include "platform/path.h"
#include "toolchains.h"
#include "wrap.h"

enum initializing_builtin_options_state initializing_builtin_options_state =
	initializing_builtin_options_state_none;

const char *build_option_type_to_s[build_option_type_count] = {
	[op_string] = "string",
	[op_boolean] = "boolean",
	[op_combo] = "combo",
	[op_integer] = "integer",
	[op_array] = "array",
	[op_feature] = "feature",
	[op_shell_array] = "shell_array",
};

static const char *option_group_build = "build.";

static bool
parse_config_string(struct workspace *wk, const struct str *ss, struct option_override *oo, bool key_only)
{
	if (str_has_null(ss)) {
		LOG_E("option cannot contain NUL");
		return false;
	} else if (!key_only && !memchr(ss->s, '=', ss->len)) {
		LOG_E("option must contain =, got %s", ss->s);
		return false;
	}

	struct str subproject = { 0 }, key = { 0 }, val = { 0 }, cur = { 0 };

	cur.s = ss->s;
	bool reading_key = true, have_subproject = false;

	uint32_t i;
	for (i = 0; i < ss->len; ++i) {
		if (reading_key) {
			if (ss->s[i] == ':') {
				if (have_subproject) {
					LOG_E("multiple ':' in option '%s'", ss->s);
					return false;
				}

				have_subproject = true;
				subproject = cur;
				cur.s = &ss->s[i + 1];
				cur.len = 0;
				continue;
			} else if (ss->s[i] == '=') {
				key = cur;
				cur.s = &ss->s[i + 1];
				cur.len = 0;
				reading_key = false;
				continue;
			}
		}

		++cur.len;
	}

	if (!reading_key) {
		val = cur;
	} else {
		key = cur;
	}

	if (!key.len) {
		LOG_E("missing key in option '%s'", ss->s);
		return false;
	} else if (key_only && val.len) {
		LOG_E("unexpected '=' in option '%s'", ss->s);
		return false;
	}

	oo->name = make_strn(wk, key.s, key.len);
	if (!key_only) {
		oo->val = make_strn(wk, val.s, val.len);
	}
	if (have_subproject) {
		if (subproject.len) {
			oo->proj = make_strn(wk, subproject.s, subproject.len);
		} else {
			oo->master_project_only = true;
		}
	}

	return true;
}

static bool
subproj_name_matches(struct workspace *wk, const char *name, const char *test)
{
	if (test) {
		return name && strcmp(test, name) == 0;
	} else {
		return !name;
	}
}

static void
log_option_override(enum log_level lvl, struct workspace *wk, const struct option_override *oo)
{
	log_plain(lvl, "'");
	if (oo->proj) {
		log_plain(lvl, "%s:", get_cstr(wk, oo->proj));
	}

	obj_lprintf(wk, lvl, "%s=%#o", get_cstr(wk, oo->name), oo->val);
	log_plain(lvl, "'");
}

bool
check_invalid_subproject_option(struct workspace *wk)
{
	uint32_t i, j;
	struct option_override *oo;
	struct project *proj;
	bool found, ret = true;

	for (i = 0; i < wk->option_overrides.len; ++i) {
		oo = arr_get(&wk->option_overrides, i);
		if (!oo->proj || oo->source < option_value_source_commandline) {
			continue;
		}

		found = false;

		for (j = 1; j < wk->projects.len; ++j) {
			proj = arr_get(&wk->projects, j);
			if (proj->not_ok) {
				continue;
			}

			if (strcmp(get_cstr(wk, proj->subproject_name), get_cstr(wk, oo->proj)) == 0) {
				found = true;
				break;
			}
		}

		if (!found) {
			LLOG_E("invalid option: ");
			log_option_override(log_error, wk, oo);
			log_plain(log_error, " (no such subproject)\n");
			ret = false;
		}
	}

	return ret;
}

static bool
coerce_feature_opt(struct workspace *wk, uint32_t ip, const struct str *val, obj *res)
{
	enum feature_opt_state f;

	if (str_eql(val, &STR("auto"))) {
		f = feature_opt_auto;
	} else if (str_eql(val, &STR("enabled"))) {
		f = feature_opt_enabled;
	} else if (str_eql(val, &STR("disabled"))) {
		f = feature_opt_disabled;
	} else {
		vm_error_at(wk, ip, "unable to coerce '%s' into a feature", val->s);
		return false;
	}

	*res = make_obj(wk, obj_feature_opt);
	set_obj_feature_opt(wk, *res, f);
	return true;
}

struct check_deprecated_option_ctx {
	struct obj_option *opt;
	obj *val;
	obj sval;
};

bool opts_emit_deprecated_warning(struct obj_option *opt)
{
	return opt->source >= option_value_source_commandline;
}

static enum iteration_result
check_deprecated_option_iter(struct workspace *wk, void *_ctx, obj old, obj new)
{
	struct check_deprecated_option_ctx *ctx = _ctx;

	switch (ctx->opt->type) {
	case op_shell_array: {
		break;
	}
	case op_array: {
		uint32_t idx;
		if (obj_array_index_of(wk, *ctx->val, old, &idx)) {
			if (opts_emit_deprecated_warning(ctx->opt)) {
				vm_warning_at(wk, ctx->opt->ip, "option value %o is deprecated", old);
			}

			if (new) {
				obj_array_set(wk, *ctx->val, idx, new);
			}
		}
		break;
	}
	default:
		if (str_eql(get_str(wk, ctx->sval), get_str(wk, old))) {
			if (opts_emit_deprecated_warning(ctx->opt)) {
				vm_warning_at(wk, ctx->opt->ip, "option value %o is deprecated", old);
			}

			if (new) {
				*ctx->val = new;
			}
		}
	}

	return ir_cont;
}

static bool
option_overrides_equal(struct workspace *wk, const struct option_override *a, const struct option_override *b)
{
	return a->source == b->source && obj_equal(wk, a->proj, b->proj) && obj_equal(wk, a->name, b->name);
}

static void
push_option_override(struct workspace *wk, const struct option_override *oo_new)
{
	uint32_t i;
	struct option_override *oo;

	for (i = 0; i < wk->option_overrides.len; ++i) {
		oo = arr_get(&wk->option_overrides, i);

		if (option_overrides_equal(wk, oo, oo_new)) {
			*oo = *oo_new;
			return;
		}
	}

	arr_push(wk->a, &wk->option_overrides, oo_new);
}

static bool
check_deprecated_option(struct workspace *wk, struct obj_option *opt, obj sval, obj *val)
{
	struct check_deprecated_option_ctx ctx = {
		.val = val,
		.sval = sval,
		.opt = opt,
	};

	switch (get_obj_type(wk, opt->deprecated)) {
	case obj_bool:
		if (get_obj_bool(wk, opt->deprecated)) {
			if (opts_emit_deprecated_warning(opt)) {
				vm_warning_at(wk, opt->ip, "option %o is deprecated", ctx.opt->name);
			}
		}
		break;
	case obj_string: {
		struct project *cur_proj = current_project(wk);

		if (opts_emit_deprecated_warning(opt)) {
			vm_warning_at(wk, opt->ip, "option %o is deprecated to %o", opt->name, opt->deprecated);
		}

		obj newopt;
		if (get_option(wk, cur_proj, get_str(wk, opt->deprecated), &newopt)) {
			set_option(wk, newopt, sval, option_value_source_deprecated_rename, true);
		} else {
			struct option_override oo = {
				.proj = current_project(wk)->cfg.name,
				.name = opt->deprecated,
				.val = sval,
				.source = option_value_source_deprecated_rename,
			};

			push_option_override(wk, &oo);
		}
		break;
	}
	case obj_dict:
	case obj_array: obj_iterable_foreach(wk, opt->deprecated, &ctx, check_deprecated_option_iter); break;
	default: UNREACHABLE;
	}

	return true;
}

static bool
coerce_option_override(struct workspace *wk, struct obj_option *opt, obj sval, obj *res)
{
	const struct str *val = get_str(wk, sval);
	*res = 0;
	if (opt->type == op_array || opt->type == op_shell_array) {
		// coerce array early so that its elements may be checked for deprecation
		if (!val->len) {
			// make -Doption= equivalent to an empty list
			*res = make_obj(wk, obj_array);
		} else if (val->s[0] == '[') {
			if (!eval_str(wk, val->s, language_internal, eval_mode_repl, res)) {
				LOG_E("malformed array option value '%s'", val->s);
				return false;
			}
		} else {
			if (opt->type == op_shell_array) {
				*res = str_shell_split(wk, val, shell_type_for_host_machine());
			} else {
				*res = str_split(wk, val, &STR(","));
			}
		}
	}

	if (opt->deprecated) {
		if (!check_deprecated_option(wk, opt, sval, res)) {
			return false;
		}

		if (*res) {
			if (get_obj_type(wk, *res) == obj_string) {
				sval = *res;
				val = get_str(wk, *res);
			} else {
				return true;
			}
		}
	}

	switch (opt->type) {
	case op_combo:
	case op_string: *res = sval; break;
	case op_boolean: {
		bool b;
		if (str_eql(val, &STR("true"))) {
			b = true;
		} else if (str_eql(val, &STR("false"))) {
			b = false;
		} else {
			vm_error_at(wk, opt->ip, "unable to coerce '%s' into a boolean", val->s);
			return false;
		}

		*res = make_obj_bool(wk, b);
		break;
	}
	case op_integer: {
		int64_t num;
		char *endptr;
		num = strtoll(val->s, &endptr, 10);

		if (!val->len || *endptr) {
			vm_error(wk, "unable to coerce '%s' into a number", val->s);
			return false;
		}

		*res = make_obj(wk, obj_number);
		set_obj_number(wk, *res, num);
		break;
	}
	case op_shell_array:
	case op_array: {
		// do nothing, array values were already coerced above
		break;
	}
	case op_feature: return coerce_feature_opt(wk, opt->ip, val, res);
	default: UNREACHABLE;
	}

	return true;
}

static bool
typecheck_opt(struct workspace *wk, uint32_t node, obj val, enum build_option_type type, obj name, obj *res)
{
	enum obj_type expected_type;

	if (type == op_feature && get_obj_type(wk, val) == obj_string) {
		if (!coerce_feature_opt(wk, node, get_str(wk, val), res)) {
			return false;
		}

		val = *res;
	}

	switch (type) {
	case op_feature: expected_type = obj_feature_opt; break;
	case op_string: expected_type = obj_string; break;
	case op_boolean: expected_type = obj_bool; break;
	case op_combo: expected_type = obj_string; break;
	case op_integer: expected_type = obj_number; break;
	case op_array: expected_type = obj_array; break;
	case op_shell_array: expected_type = obj_array; break;
	default: UNREACHABLE_RETURN;
	}

	char msg[256];
	snprintf(msg, sizeof(msg), "expected type %%s for option %s, got %%s", get_cstr(wk, name));

	if (!typecheck_custom(wk, node, val, expected_type, msg)) {
		return false;
	}

	*res = val;
	return true;
}

struct prefix_dir_opts_ctx {
	const struct str *prefix;
};

static enum iteration_result
prefix_dir_opts_iter(struct workspace *wk, void *_ctx, obj _k, obj v)
{
	struct prefix_dir_opts_ctx *ctx = _ctx;

	struct obj_option *opt = get_obj_option(wk, v);

	if (opt->kind != build_option_kind_prefixed_dir) {
		return ir_cont;
	}

	const char *path = get_cstr(wk, opt->val);
	if (!path_is_absolute(path)) {
		return ir_cont;
	}

	TSTR(new_path);
	if (path_is_subpath(wk, ctx->prefix->s, path)) {
		path_relative_to(wk, &new_path, ctx->prefix->s, path);
	} else {
		path_join(wk, &new_path, ctx->prefix->s, path);
	}

	opt->val = tstr_into_str(wk, &new_path);
	return ir_cont;
}

bool
prefix_dir_opts(struct workspace *wk)
{
	obj prefix;
	get_option_value(wk, NULL, "prefix", &prefix);

	return obj_dict_foreach(wk,
		wk->global_opts,
		&(struct prefix_dir_opts_ctx){
			.prefix = get_str(wk, prefix),
		},
		prefix_dir_opts_iter);
}

static void
extend_array_option(struct workspace *wk, obj opt, obj new_val, enum option_value_source source)
{
	struct obj_option *o = get_obj_option(wk, opt);

	if (o->source > source) {
		return;
	}
	o->source = source;

	obj_array_extend_nodup(wk, o->val, new_val);
}

bool
set_option(struct workspace *wk, obj opt, obj new_val, enum option_value_source source, bool coerce)
{
	struct obj_option *o = get_obj_option(wk, opt);

	// Only set options that have not been set from a source with higher
	// precedence.

	if (o->source >= source) {
		return true;
	}

	if (false) {
		const char *sourcenames[] = {
			[option_value_source_unset] = "unset",
			[option_value_source_default] = "default",
			[option_value_source_environment] = "environment",
			[option_value_source_default_options] = "default_options",
			[option_value_source_subproject_default_options] = "subproject_default_options",
			[option_value_source_yield] = "yield",
			[option_value_source_commandline] = "commandline",
			[option_value_source_deprecated_rename] = "deprecated rename",
			[option_value_source_override_options] = "override_options",
		};
		obj_lprintf(wk,
			log_debug,
			"%s option %o to %o from %s, last set by %s\n",
			o->source > source ? "\033[31mnot setting\033[0m" : "\033[32msetting\033[0m",
			o->name,
			new_val,
			sourcenames[source],
			sourcenames[o->source]);
	}

	o->source = source;

	if (coerce) {
		obj coerced;
		if (!coerce_option_override(wk, o, new_val, &coerced)) {
			return false;
		}
		new_val = coerced;
	}

	if (!typecheck_opt(wk, o->ip, new_val, o->type, o->name, &new_val)) {
		return false;
	}

	switch (o->type) {
	case op_combo: {
		if (!obj_array_in(wk, o->choices, new_val)) {
			vm_error_at(wk, o->ip, "%o is not one of %o", new_val, o->choices);
			return false;
		}

		const struct str *s = get_str(wk, new_val);
		new_val = make_strn_enum(wk, s->s, s->len, o->choices);
		break;
	}
	case op_integer: {
		int64_t num = get_obj_number(wk, new_val);

		if ((o->max && num > get_obj_number(wk, o->max)) || (o->min && num < get_obj_number(wk, o->min))) {
			vm_error_at(wk,
				o->ip,
				"value %" PRId64 " is out of range (%" PRId64 "..%" PRId64 ")",
				get_obj_number(wk, new_val),
				(o->min ? get_obj_number(wk, o->min) : INT64_MIN),
				(o->max ? get_obj_number(wk, o->max) : INT64_MAX));
			return false;
		}
		break;
	}
	case op_array: {
		if (o->choices) {
			obj val;
			obj_array_for(wk, new_val, val) {
				if (!obj_array_in(wk, o->choices, val)) {
					vm_error_at(wk, o->ip, "array element %o is not one of %o", val, o->choices);
					return false;
				}
			}
		}
		break;
	}
	case op_shell_array:
	case op_string:
	case op_feature:
	case op_boolean: break;
	default: UNREACHABLE_RETURN;
	}

	o->val = new_val;
	return true;
}

bool
create_option(struct workspace *wk, obj opts, obj opt, obj val, enum create_option_flag flags)
{
	if (!set_option(wk, opt, val, option_value_source_default, false)) {
		return false;
	}

	struct obj_option *o = get_obj_option(wk, opt);

	if (initializing_builtin_options_state != initializing_builtin_options_state_none) {
		o->builtin = true;

		if (initializing_builtin_options_state == initializing_builtin_options_state_project) {
			if (!o->yield) {
				vm_error(wk, "builtin project option %o must be set to yield", o->name);
				return false;
			}
		}
	}

	obj _;
	struct project *proj = NULL;
	if (wk->projects.len) {
		proj = current_project(wk);
	}

	const struct str *name;

restart:
	name = get_str(wk, o->name);
	if (str_has_null(name) || strchr(name->s, ':')) {
		vm_error(wk, "invalid option name %o", o->name);
		return false;
	} else if (get_option(wk, proj, name, &_)) {
		vm_error(wk, "duplicate option %o", o->name);
		return false;
	}

	obj_dict_set(wk, opts, o->name, opt);

	if (flags & create_option_flag_per_machine) {
		obj dup;
		if (!obj_clone(wk, wk, opt, &dup)) {
			return false;
		}
		o = get_obj_option(wk, dup);
		o->name = make_strf(wk, "%s%s", option_group_build, name->s);
		flags &= ~create_option_flag_per_machine;
		goto restart;
	}

	return true;
}

bool
get_option_overridable(struct workspace *wk, const struct project *proj, obj overrides, const struct str *name, obj *res)
{
	if (overrides && obj_dict_index_strn(wk, overrides, name->s, name->len, res)) {
		return true;
	} else if (proj && obj_dict_index_strn(wk, proj->opts, name->s, name->len, res)) {
		return true;
	} else if (obj_dict_index_strn(wk, wk->global_opts, name->s, name->len, res)) {
		return true;
	} else {
		*res = 0;
		return false;
	}
}

bool
get_option(struct workspace *wk, const struct project *proj, const struct str *name, obj *res)
{
	return get_option_overridable(wk, proj, 0, name, res);
}

void
get_option_value_overridable(struct workspace *wk, const struct project *proj, obj overrides, const char *name, obj *res)
{
	obj opt;
	if (!get_option_overridable(wk, proj, overrides, &STRL(name), &opt)) {
		LOG_E("attempted to get unknown option '%s'", name);
		UNREACHABLE;
	}

	struct obj_option *o = get_obj_option(wk, opt);
	*res = o->val;
}

void
get_option_value(struct workspace *wk, const struct project *proj, const char *name, obj *res)
{
	get_option_value_overridable(wk, proj, 0, name, res);
}

static bool
get_option_for_machine_overridable(struct workspace *wk, const struct project *proj, obj overrides, const struct str *name, enum machine_kind m, obj *res)
{
	if (m == machine_kind_host) {
host_fallback:
		return get_option_overridable(wk, proj, overrides, name, res);
	}

	TSTR(n);
	tstr_pushf(wk, &n, "%s%s", option_group_build, name->s);
	if (get_option_overridable(wk, proj, overrides, &TSTR_STR(&n), res)) {
		return true;
	}

	goto host_fallback;
}

bool
try_get_option_value_for_machine_overridable(struct workspace *wk, const struct project *proj, obj overrides, const char *name, enum machine_kind m, obj *res)
{
	obj opt;
	if (!get_option_for_machine_overridable(wk, proj, overrides, &STRL(name), m, &opt)) {
		return false;
	}

	struct obj_option *o = get_obj_option(wk, opt);
	if (m == machine_kind_build && o->source <= option_value_source_default) {
		return try_get_option_value_for_machine_overridable(wk, proj, overrides, name, machine_kind_host, res);
	}
	*res = o->val;
	return true;
}

void
get_option_value_for_machine_overridable(struct workspace *wk, const struct project *proj, obj overrides, const char *name, enum machine_kind m, obj *res)
{
	if (!try_get_option_value_for_machine_overridable(wk, proj, overrides, name, m, res)) {
		LOG_E("attempted to get unknown option '%s'", name);
		UNREACHABLE;
	}
}

static bool
set_binary_from_env(struct workspace *wk, obj opt, const char *envvar)
{
	const char *v;
	if (!(v = os_get_env(envvar)) || !*v) {
		return false;
	}

	obj cmd = str_shell_split(wk, &STRL(v), shell_type_for_host_machine());
	set_option(wk, opt, cmd, option_value_source_environment, false);
	return true;
}

static bool
set_str_binary_from_env(struct workspace *wk, const char *opt, const char *envvar)
{
	obj o;
	if (!get_option(wk, current_project(wk), &STRL(opt), &o)) {
		UNREACHABLE;
	}

	return set_binary_from_env(wk, o, envvar);
}

static bool
set_compile_opt_from_env(struct workspace *wk, obj opt, const char *envvar)
{
	const char *v;
	if (!(v = os_get_env(envvar))) {
		return false;
	}

	extend_array_option(
		wk, opt, str_shell_split(wk, &STRL(v), shell_type_for_host_machine()), option_value_source_environment);

	return true;
}

static void
make_compiler_option(struct workspace *wk, obj name)
{
	obj opt = make_obj(wk, obj_option);
	struct obj_option *o = get_obj_option(wk, opt);
	o->name = name;
	o->type = op_shell_array;
	o->ip = (uint32_t)-1; // ?
	o->builtin = true;
	o->yield = true;

	if (!create_option(wk, current_project(wk)->opts, opt, make_obj(wk, obj_array), 0)) {
		UNREACHABLE;
	}
}

struct option_env_var_mapping {
	const char *env_var;
	const char *machine_suffix;
};

static void
option_env_var_mapping_for_machine(const char *env_var,
	enum machine_kind machine,
	struct option_env_var_mapping *mapping)
{
	*mapping = (struct option_env_var_mapping){
		.env_var = env_var,
		.machine_suffix = machine == machine_kind_build ? "_FOR_BUILD" : 0,
	};
}

static bool
toolchain_component_option_info(struct workspace *wk, struct compiler_language l, enum toolchain_component c, enum machine_kind machine, struct option_env_var_mapping *mapping)
{
	const char* n = toolchain_language_get(wk, l)->env_option_names[c];
	if (!n) {
		return false;
	}

	option_env_var_mapping_for_machine(n, machine, mapping);

	return true;
}

static void
toolchain_component_option_name_from_info(struct workspace *wk,
	const struct option_env_var_mapping *mapping,
	struct tstr *dest)
{
	tstr_pushf(wk, dest, "env.%s%s", mapping->env_var, mapping->machine_suffix ? mapping->machine_suffix : "");
}

bool
toolchain_component_option_name(struct workspace *wk,
	struct compiler_language l,
	enum toolchain_component c,
	enum machine_kind machine,
	struct tstr *dest)
{
	struct option_env_var_mapping mapping;
	if (!toolchain_component_option_info(wk, l, c, machine, &mapping)) {
		return false;
	}

	toolchain_component_option_name_from_info(wk, &mapping, dest);
	return true;
}

typedef bool (*set_env_option_with_fallback_fn)(struct workspace *wk, obj opt, const char *envvar);

void
set_env_option_with_fallback(struct workspace *wk,
	obj opt,
	const char *src,
	enum machine_kind m,
	set_env_option_with_fallback_fn fn)
{
	TSTR(env_var);
	struct option_env_var_mapping mapping;
	option_env_var_mapping_for_machine(src, m, &mapping);
	tstr_pushf(wk, &env_var, "%s%s", mapping.env_var, mapping.machine_suffix ? mapping.machine_suffix : "");

	if (!fn(wk, opt, env_var.buf)) {
		if (m == machine_kind_build) {
			// If this is a build machine opt but no _FOR_BUILD envvar was set,
			// propogate the plain envvar's value to the _FOR_BUILD option.
			//
			// This lets CC=clang apply to the host machine and build machine
			// as long as no CC_FOR_BUILD is set.
			fn(wk, opt, mapping.env_var);
		}
	}
}

static void
make_compiler_env_option(struct workspace *wk, struct compiler_language lang, enum toolchain_component comp, enum machine_kind m, bool is_first)
{
	struct option_env_var_mapping mapping;
	if (!toolchain_component_option_info(wk, lang, comp, m, &mapping)) {
		return;
	}

	TSTR(env_opt);
	toolchain_component_option_name_from_info(wk, &mapping, &env_opt);
	// HACK: we currently share AR for all languages, but they all need to specify it
	// TODO: we need to allow different languages to have different archivers
	if (comp == toolchain_component_archiver && strcmp(mapping.env_var, "AR") == 0) {
		obj opt;
		if (get_option(wk, current_project(wk), &TSTR_STR(&env_opt), &opt)) {
			// already defined, skip
			return;
		}
	}

	make_compiler_option(wk, tstr_into_str(wk, &env_opt));

	if (is_first) {
		obj opt;
		if (!get_option(wk, current_project(wk), &TSTR_STR(&env_opt), &opt)) {
			UNREACHABLE;
		}

		set_env_option_with_fallback(wk, opt, env_opt.buf, m, set_binary_from_env);
	}
}

static void
init_dynamic_compiler_options(struct workspace *wk, bool is_first)
{
	for (int32_t machine = machine_kind_host; machine >= machine_kind_build; --machine) {
		for (uint32_t i = 0; i < wk->language_registry.languages.len; ++i) {
			struct compiler_language l = { i };
			make_compiler_env_option(wk, l, toolchain_component_archiver, machine, is_first);
			make_compiler_env_option(wk, l, toolchain_component_compiler, machine, is_first);
			make_compiler_env_option(wk, l, toolchain_component_linker, machine, is_first);
		}

		obj opt_;
		obj_array_for(wk, wk->queued_options, opt_) {
			obj opt;
			if (!obj_clone(wk, wk, opt_, &opt)) {
				UNREACHABLE;
			}
			struct obj_option *o = get_obj_option(wk, opt);
			const char *option_prefix = machine == machine_kind_build ? option_group_build : "";
			o->name = make_strf(wk, "%s%s", option_prefix, get_str(wk, o->name)->s);
			func_option_bind(wk, o->ip, o->name, opt, 0);

			if (is_first) {
				if (o->inherit_env) {
					obj envvar;
					obj_array_for(wk, o->inherit_env, envvar) {
						set_env_option_with_fallback(wk,
							opt,
							get_str(wk, envvar)->s,
							machine,
							set_compile_opt_from_env);
					}
				}
			}
		}
	}

#if 0
	static struct {
		struct compiler_language l;
		const char *name;
	} langs[] = {
#define TOOLCHAIN_ENUM(lang) { compiler_language_##lang, #lang },
		FOREACH_COMPILER_EXPOSED_LANGUAGE(TOOLCHAIN_ENUM)
#undef TOOLCHAIN_ENUM
	};

	static const struct compile_opt_env_var {
		const char *compile_flags;
		const char *link_flags;
		const char *preprocess_flags;
	} compile_opt_env_var[compiler_language_count] = {
		[compiler_language_c] = { "CFLAGS", "LDFLAGS", "CPPFLAGS" },
		[compiler_language_cpp] = { "CXXFLAGS", "LDFLAGS", "CPPFLAGS" },
		[compiler_language_objc] = { "OBJCFLAGS", "LDFLAGS", "CPPFLAGS" },
		[compiler_language_objcpp] = { "OBJCXXFLAGS", "LDFLAGS", "CPPFLAGS" },
	};

	uint32_t i, machine;
	for (i = 0; i < ARRAY_LEN(langs); ++i) {
		for (machine = machine_kind_build; machine <= machine_kind_host; ++machine) {
			const char *option_prefix = machine == machine_kind_build ? option_group_build : "";
			const struct compile_opt_env_var *ev = &compile_opt_env_var[langs[i].l];

			struct {
				obj option;
				const char *env_var[2];
			} custom_env_options[] = {
				{ make_strf(wk, "%s%s_args", option_prefix, langs[i].name), { ev->compile_flags, ev->preprocess_flags } },
				{ make_strf(wk, "%s%s_link_args", option_prefix, langs[i].name), { ev->link_flags, ev->preprocess_flags } },
			};

			for (uint32_t o = 0; o < ARRAY_LEN(custom_env_options); ++o) {
				make_compiler_option(wk, custom_env_options[o].option);
				if (is_first) {
					const char *option = get_str(wk, custom_env_options[o].option)->s;

					for (uint32_t j = 0; j < ARRAY_LEN(custom_env_options[o].env_var)
							     && custom_env_options[o].env_var[j];
						++j) {
						set_env_option_with_fallback(wk,
							custom_env_options[o].env_var[j],
							option,
							machine,
							set_compile_opt_from_env);
					}
				}
			}

			make_compiler_env_option(wk, langs[i].l, toolchain_component_compiler, machine, is_first);
			make_compiler_env_option(wk, langs[i].l, toolchain_component_linker, machine, is_first);
		}
	}

	// There is a single env.AR option shared by all languages
	make_compiler_env_option(wk, compiler_language_c, toolchain_component_archiver, machine_kind_host, is_first);
	make_compiler_env_option(wk, compiler_language_c, toolchain_component_archiver, machine_kind_build, is_first);
#endif
}

static bool
init_builtin_options(struct workspace *wk, const char *script)
{
	struct source src;
	embedded_get(wk, script, &src);

	obj _;
	return eval(wk, &src, &(struct eval_opts){ build_language_meson, language_opts }, &_);
}

static bool
init_per_project_options(struct workspace *wk)
{
	stack_push(&wk->stack, initializing_builtin_options_state, initializing_builtin_options_state_project);

	bool ok = init_builtin_options(wk, "options/per_project.meson");
	if (ok) {
		init_dynamic_compiler_options(wk, wk->projects.len == 1);
	}

	stack_pop(&wk->stack, initializing_builtin_options_state);
	return ok;
}

static enum iteration_result
set_yielding_project_options_iter(struct workspace *wk, void *_ctx, obj _k, obj opt)
{
	struct project *parent_proj = _ctx;
	struct obj_option *o = get_obj_option(wk, opt), *po;
	if (!o->yield) {
		return ir_cont;
	}

	obj parent_opt;
	if (!get_option(wk, parent_proj, get_str(wk, o->name), &parent_opt)) {
		return ir_cont;
	}

	po = get_obj_option(wk, parent_opt);
	if (po->type != o->type) {
		vm_warning_at(wk,
			0,
			"option %o cannot yield to parent option due to a type mismatch (%s != %s)",
			o->name,
			build_option_type_to_s[po->type],
			build_option_type_to_s[o->type]);
		return ir_cont;
	}

	if (!set_option(wk, opt, po->val, option_value_source_yield, false)) {
		return ir_err;
	}
	return ir_cont;
}

static bool
determine_option_file(struct workspace *wk, const char *cwd, struct tstr *out)
{
	const char *option_file_names[] = {
		"meson.options",
		"meson_options.txt",
	};

	bool exists = false;
	uint32_t i;
	for (i = 0; i < ARRAY_LEN(option_file_names); ++i) {
		path_join(wk, out, cwd, option_file_names[i]);

		if (fs_file_exists(out->buf)) {
			exists = true;
			break;
		}
	}

	return exists;
}

void
best_fuzzy_match_in_dict(struct workspace *wk, obj dict, const struct str *input, int32_t *min_d, obj *min)
{
	obj k, v;
	obj_dict_for(wk, dict, k, v) {
		(void)v;
		int32_t d;
		if (!str_fuzzy_match(input, get_str(wk, k), &d)) {
			continue;
		}
		if (d < *min_d) {
			*min_d = d;
			*min = k;
		}
	}
}

bool
setup_project_options(struct workspace *wk, const char *cwd)
{
	if (!init_per_project_options(wk)) {
		return false;
	}

	if (!cwd) {
		return true;
	}

	TSTR(meson_opts);
	bool exists = determine_option_file(wk, cwd, &meson_opts);

	if (exists) {
		if (!wk->vm.behavior.eval_project_file(wk, meson_opts.buf, build_language_meson, language_opts, 0, 0)) {
			return false;
		}
	}

	bool is_master_project = wk->cur_project == 0;

	if (!is_master_project) {
		if (!obj_dict_foreach(wk,
			    current_project(wk)->opts,
			    arr_get(&wk->projects, 0),
			    set_yielding_project_options_iter)) {
			return false;
		}
	}

	bool ret = true;
	struct option_override *oo;

	uint32_t i;
	for (i = 0; i < wk->option_overrides.len; ++i) {
		oo = arr_get(&wk->option_overrides, i);

		if (!subproj_name_matches(
			    wk, get_cstr(wk, current_project(wk)->subproject_name), get_cstr(wk, oo->proj))) {
			continue;
		}

		const struct str *name = get_str(wk, oo->name);
		obj opt;
		if (obj_dict_index_strn(wk, current_project(wk)->opts, name->s, name->len, &opt)
			|| (is_master_project && obj_dict_index_strn(wk, wk->global_opts, name->s, name->len, &opt))) {
			if (!set_option(wk, opt, oo->val, oo->source, !oo->obj_value)) {
				ret = false;
			}
		} else {
			int32_t min_d = INT32_MAX;
			obj min_k = 0;
			best_fuzzy_match_in_dict(wk, wk->global_opts, name, &min_d, &min_k);
			best_fuzzy_match_in_dict(wk, current_project(wk)->opts, name, &min_d, &min_k);

			LLOG_E("invalid option: ");
			log_option_override(log_error, wk, oo);
			if (min_k) {
				log_plain(log_error, ", did you mean '%s'?", get_str(wk, min_k)->s);
			}
			log_plain(log_error, "\n");
			ret = false;
		}
	}

	return ret;
}

static void
set_str_opt_from_env(struct workspace *wk, const char *env_name, const char *opt_name, const char *split)
{
	obj opt;
	if (!get_option(wk, NULL, &STRL(opt_name), &opt)) {
		UNREACHABLE;
	}

	const char *env_val;
	if ((env_val = os_get_env(env_name)) && *env_val) {
		obj val;
		if (split) {
			val = str_split(wk, &STRL(env_val), &STRL(split));
		} else {
			val = make_str(wk, env_val);
		}

		set_option(wk, opt, val, option_value_source_environment, false);
	}
}

bool
init_global_options(struct workspace *wk)
{
	if (wk->init_flags & workspace_init_flag_global_options) {
		return true;
	}
	wk->init_flags |= workspace_init_flag_global_options;

	stack_push(&wk->stack, initializing_builtin_options_state, initializing_builtin_options_state_global);

	bool ok = init_builtin_options(wk, "options/global.meson");

	set_str_opt_from_env(wk, "PKG_CONFIG_PATH", "pkg_config_path", ENV_PATH_SEP_STR);

	set_str_binary_from_env(wk, "env.NINJA", "NINJA");
	set_str_binary_from_env(wk, "env.PKG_CONFIG", "PKG_CONFIG");

	stack_pop(&wk->stack, initializing_builtin_options_state);

	return ok;
}

bool
parse_and_set_cmdline_option(struct workspace *wk, char *lhs)
{
	struct option_override oo = { .source = option_value_source_commandline };
	if (!parse_config_string(wk, &STRL(lhs), &oo, false)) {
		return false;
	}

	push_option_override(wk, &oo);
	return true;
}

bool
parse_and_set_option(struct workspace *wk, const struct parse_and_set_option_params *params)
{
	struct option_override oo = { 0 };

	if (params->flags & parse_and_set_option_flag_override) {
		oo.source = option_value_source_override_options;
	} else if (params->source) {
		oo.source = params->source;
	} else {
		oo.source = option_value_source_default_options;
	}

	bool key_only = false;
	if (params->flags & parse_and_set_option_flag_have_value) {
		key_only = true;
		oo.val = params->value;
		oo.obj_value = true;
	}

	if (!parse_config_string(wk, get_str(wk, params->opt), &oo, key_only)) {
		vm_error_at(wk, params->node, "invalid option string");
		return false;
	}

	if (params->flags & parse_and_set_option_flag_override) {
		if (oo.proj) {
			vm_error_at(wk, params->node, "subproject options may not be set in override_options");
			return false;
		}
	} else {
		bool oo_for_subproject = true;
		if (!oo.proj) {
			oo_for_subproject = false;
			oo.proj = params->project_name;
		}

		if ((params->flags & parse_and_set_option_flag_for_subproject) || oo_for_subproject) {
			oo.source = option_value_source_subproject_default_options;
			push_option_override(wk, &oo);
			return true;
		}
	}

	enum machine_kind machine = params->have_machine ? params->machine : machine_kind_host;

	obj opt;
	if (!get_option_for_machine_overridable(
		    wk, current_project(wk), 0, get_str(wk, oo.name), machine, &opt)) {
		if (params->flags & parse_and_set_option_flag_push_option_override_if_not_found) {
			push_option_override(wk, &oo);
			return true;
		} else {
			vm_error_at(wk, params->node, "invalid option %o", oo.name);
		}
		return false;
	}

	if (params->flags & parse_and_set_option_flag_override) {
		obj newopt;
		newopt = make_obj(wk, obj_option);
		struct obj_option *o = get_obj_option(wk, newopt);
		*o = *get_obj_option(wk, opt);
		opt = newopt;
	}

	if (!set_option(wk, opt, oo.val, oo.source, !oo.obj_value)) {
		return false;
	}

	if (params->flags & parse_and_set_option_flag_override) {
		if (obj_dict_in(wk, params->opts, oo.name)) {
			vm_error_at(wk, params->node, "duplicate option %o in override_options", oo.name);
			return false;
		}

		obj_dict_set(wk, params->opts, oo.name, opt);
	}

	return true;
}

static bool
parse_and_set_options(struct workspace *wk, struct parse_and_set_option_params *params, obj opts)
{
	enum obj_type t = get_obj_type(wk, opts);

	switch (t) {
	case obj_dict: {
		params->flags |= parse_and_set_option_flag_have_value;

		obj k, v;
		obj_dict_for(wk, opts, k, v) {
			params->opt = k;
			params->value = v;
			if (!parse_and_set_option(wk, params)) {
				return false;
			}
		}
		break;
	}
	case obj_string:
		params->opt = opts;
		if (!parse_and_set_option(wk, params)) {
			return false;
		}
		break;
	case obj_array: {
		obj v;
		obj_array_for(wk, opts, v) {
			params->opt = v;
			if (!parse_and_set_option(wk, params)) {
				return false;
			}
		}
		break;
	}
	default: UNREACHABLE;
	}

	return true;
}

bool
parse_and_set_default_options(struct workspace *wk, uint32_t err_node, obj opts, obj project_name, bool for_subproject)
{
	struct parse_and_set_option_params params = {
		.node = err_node,
		.project_name = project_name,
	};

	if (for_subproject) {
		params.flags |= parse_and_set_option_flag_for_subproject;
	}

	return parse_and_set_options(wk, &params, opts);
}

bool
parse_and_set_override_options(struct workspace *wk, uint32_t err_node, obj opts, obj *res)
{
	struct parse_and_set_option_params params = {
		.node = err_node,
		.flags = parse_and_set_option_flag_override,
	};

	params.opts = make_obj(wk, obj_dict);
	*res = params.opts;

	return parse_and_set_options(wk, &params, opts);
}

/* helper functions */

enum wrap_mode
get_option_wrap_mode(struct workspace *wk)
{
	obj opt;
	get_option_value(wk, current_project(wk), "wrap_mode", &opt);

	const char *s = get_cstr(wk, opt);

	const char *names[] = {
		[wrap_mode_nopromote] = "nopromote",
		[wrap_mode_nodownload] = "nodownload",
		[wrap_mode_nofallback] = "nofallback",
		[wrap_mode_forcefallback] = "forcefallback",
		NULL,
	};

	uint32_t i;
	for (i = 0; names[i]; ++i) {
		if (strcmp(names[i], s) == 0) {
			return i;
		}
	}

	UNREACHABLE_RETURN;
}

enum tgt_type
get_option_default_library(struct workspace *wk)
{
	obj opt;
	get_option_value(wk, current_project(wk), "default_library", &opt);

	if (str_eql(get_str(wk, opt), &STR("static"))) {
		return tgt_static_library;
	} else if (str_eql(get_str(wk, opt), &STR("shared"))) {
		return tgt_dynamic_library;
	} else if (str_eql(get_str(wk, opt), &STR("both"))) {
		return tgt_dynamic_library | tgt_static_library;
	} else {
		UNREACHABLE_RETURN;
	}
}

enum default_both_libraries
get_option_default_both_libraries(struct workspace *wk, const struct project *proj, obj overrides)
{
	obj opt;
	get_option_value_overridable(wk, proj, overrides, "default_both_libraries", &opt);
	const struct str *s = get_str(wk, opt);

	if (str_eql(s, &STR("auto"))) {
		return default_both_libraries_auto;
	} else if (str_eql(s, &STR("static"))) {
		return default_both_libraries_static;
	} else if (str_eql(s, &STR("shared"))) {
		return default_both_libraries_shared;
	}

	UNREACHABLE_RETURN;
}

bool
get_option_bool(struct workspace *wk, obj overrides, const char *name, bool fallback)
{
	obj opt;
	if (get_option_overridable(wk, current_project(wk), overrides, &STRL(name), &opt)) {
		return get_obj_bool(wk, get_obj_option(wk, opt)->val);
	} else {
		return fallback;
	}
}

enum backend
get_option_backend(struct workspace *wk)
{
	obj backend_opt;
	get_option_value(wk, 0, "backend", &backend_opt);
	const struct str *backend_str = get_str(wk, backend_opt);
	if (str_eql(backend_str, &STR("ninja"))) {
		return backend_ninja;
	} else if (str_eql(backend_str, &STR("xcode"))) {
		return backend_xcode;
	} else {
		UNREACHABLE_RETURN;
	}
}

enum opt_namingscheme
get_option_namingscheme(struct workspace *wk, const struct project *proj, obj overrides)
{
	obj opt;
	get_option_value_overridable(wk, proj, overrides, "namingscheme", &opt);
	const struct str *str = get_str(wk, opt);
	if (str_eql(str, &STR("classic"))) {
		return opt_namingscheme_classic;
	} else if (str_eql(str, &STR("platform"))) {
		return opt_namingscheme_platform;
	} else {
		UNREACHABLE_RETURN;
	}
}

struct opt_buildtype_info
get_option_buildtype_info(struct workspace *wk, const struct project *proj, obj overrides)
{
	struct opt_buildtype_info info = { 0 };

	if (vm_enum(wk, enum opt_buildtype)) {
		vm_enum_value_prefixed(wk, opt_buildtype, plain);
		vm_enum_value_prefixed(wk, opt_buildtype, debug);
		vm_enum_value_prefixed(wk, opt_buildtype, debugoptimized);
		vm_enum_value_prefixed(wk, opt_buildtype, release);
		vm_enum_value_prefixed(wk, opt_buildtype, minsize);
		vm_enum_value_prefixed(wk, opt_buildtype, custom);
	}

	obj buildtype_opt, optimization_opt, debug_opt;
	const struct obj_option *buildtype_o, *optimization_o, *debug_o;
	if (!get_option_overridable(wk, proj, overrides, &STR("buildtype"), &buildtype_opt)) {
		UNREACHABLE;
	} else if (!get_option_overridable(wk, proj, overrides, &STR("optimization"), &optimization_opt)) {
		UNREACHABLE;
	} else if (!get_option_overridable(wk, proj, overrides, &STR("debug"), &debug_opt)) {
		UNREACHABLE;
	}

	buildtype_o = get_obj_option(wk, buildtype_opt);
	optimization_o = get_obj_option(wk, optimization_opt);
	debug_o = get_obj_option(wk, debug_opt);

	if (!vm_obj_to_enum(wk, 0, enum opt_buildtype, buildtype_o->val, &info.buildtype)) {
		UNREACHABLE;
	}

	if (!vm_obj_to_enum(wk, 0, enum compiler_optimization_lvl, optimization_o->val, &info.opt)) {
		UNREACHABLE;
	}

	info.debug = get_obj_bool(wk, debug_o->val);

	static struct {
		enum compiler_optimization_lvl opt;
		bool debug;
	} buildtype_to_opt_and_debug[] = {
		[opt_buildtype_plain] = { compiler_optimization_lvl_plain, false },
		[opt_buildtype_debug] = { compiler_optimization_lvl_0, true },
		[opt_buildtype_debugoptimized] = { compiler_optimization_lvl_g, true },
		[opt_buildtype_release] = { compiler_optimization_lvl_3, false },
		[opt_buildtype_minsize] = { compiler_optimization_lvl_s, false },
	};

	if (buildtype_o->source > option_value_source_default
		&& info.buildtype < ARRAY_LEN(buildtype_to_opt_and_debug)) {

		if (optimization_o->source <= option_value_source_default) {
			info.opt = buildtype_to_opt_and_debug[info.buildtype].opt;
		}

		if (debug_o->source <= option_value_source_default) {
			info.debug = buildtype_to_opt_and_debug[info.buildtype].debug;
		}
	}

	return info;
}

/* options loading */

bool
options_load_from_option_info(struct workspace *wk)
{
	obj arr;
	if (!serial_load_from_private_dir(wk, &arr, output_path.paths[output_path_option_info].path)) {
		return false;
	}

	uint32_t i = 0;
	obj v;
	obj_array_for(wk, arr, v) {
		if (i == 0) {
			wk->global_opts = v;
		} else {
			uint32_t proj_i = (i - 1) / 2;
			if (proj_i >= wk->projects.len) {
				make_project(wk, &proj_i, 0, "", "");
			}

			struct project *proj = arr_get(&wk->projects, proj_i);
			if ((i - 1) & 1) {
				proj->cfg.name = v;
			} else {
				proj->opts = v;
			}
		}

		++i;
	}

	return true;
}

/* options listing subcommand */

struct make_option_choices_ctx {
	obj selected;
	const char *val_clr, *sel_clr, *no_clr;
	uint32_t i, len;
	obj res;
};

static enum iteration_result
make_option_choices_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct make_option_choices_ctx *ctx = _ctx;

	const struct str *ss = get_str(wk, val);

	const char *clr = ctx->val_clr;
	if (ctx->selected && obj_array_in(wk, ctx->selected, val)) {
		clr = ctx->sel_clr;
	}

	str_app(wk, &ctx->res, clr);
	str_appn(wk, &ctx->res, ss->s, ss->len);
	str_app(wk, &ctx->res, ctx->no_clr);

	if (ctx->i < ctx->len - 1) {
		str_app(wk, &ctx->res, "|");
	}

	++ctx->i;
	return ir_cont;
}

struct list_options_ctx {
	bool show_builtin;
	const struct list_options_opts *list_opts;
	const char *subproject_name;
};

static bool
is_option_filtered(struct workspace *wk, struct obj_option *opt, bool show_builtin, bool only_modified)
{
	if (opt->builtin != show_builtin) {
		return true;
	} else if (only_modified
		   && (opt->source == option_value_source_default || opt->source == option_value_source_yield)) {
		return true;
	}

	return false;
}

static bool
list_option(struct workspace *wk, struct list_options_ctx *ctx, obj key, obj val)
{
	struct obj_option *opt = get_obj_option(wk, val);

	if (is_option_filtered(wk, opt, ctx->show_builtin, ctx->list_opts->only_modified)) {
		return false;
	}

	{
		obj new_val;
		if (rewrite_option_value(wk, opt, get_str(wk, key), &new_val)) {
			opt->val = new_val;
		}
	}

	/* const char *option_type_names[] = { */
	/* 	[op_string] = "string", */
	/* 	[op_boolean] = "boolean", */
	/* 	[op_combo] = "combo", */
	/* 	[op_integer] = "integer", */
	/* 	[op_array] = "array", */
	/* 	[op_feature] = "feature", */
	/* }; */

	const char *key_clr = "", *val_clr = "", *sel_clr = "", *no_clr = "";

	if (fs_is_a_tty(wk, stdout)) {
		key_clr = CLR(c_bold, c_blue);
		val_clr = CLR(c_bold, c_white);
		sel_clr = CLR(c_bold, c_green);
		no_clr = CLR(0);
	}

	{
		const char *subp = ctx->subproject_name;
		obj_lprintf(wk, log_info, "  -D %s%s%s%#o%s=", subp ? subp : "", subp ? ":" : "", key_clr, key, no_clr);
	}

	obj choices = 0;
	obj selected = 0;

	if (opt->type == op_combo) {
		choices = opt->choices;
		selected = make_obj(wk, obj_array);
		obj_array_push(wk, selected, opt->val);
	} else if (opt->type == op_array && opt->choices) {
		choices = opt->choices;
		selected = opt->val;
	} else {
		choices = make_obj(wk, obj_array);
		switch (opt->type) {
		case op_string: obj_array_push(wk, choices, make_str(wk, "string")); break;
		case op_boolean:
			obj_array_push(wk, choices, make_str(wk, "true"));
			obj_array_push(wk, choices, make_str(wk, "false"));
			selected = make_obj(wk, obj_array);
			obj_array_push(wk, selected, make_str(wk, get_obj_bool(wk, opt->val) ? "true" : "false"));
			break;
		case op_feature:
			obj_array_push(wk, choices, make_str(wk, "enabled"));
			obj_array_push(wk, choices, make_str(wk, "disabled"));
			obj_array_push(wk, choices, make_str(wk, "auto"));
			selected = make_obj(wk, obj_array);
			obj_array_push(wk,
				selected,
				make_str(wk,
					(char *[]){
						[feature_opt_enabled] = "enabled",
						[feature_opt_disabled] = "disabled",
						[feature_opt_auto] = "auto",
					}[get_obj_feature_opt(wk, opt->val)]));
			break;
		case op_combo:
		case op_array:
		case op_shell_array:
		case op_integer: break;
		default: UNREACHABLE;
		}
	}

	if (choices) {
		struct make_option_choices_ctx ctx = {
			.len = get_obj_array(wk, choices)->len,
			.val_clr = val_clr,
			.no_clr = no_clr,
			.sel_clr = sel_clr,
			.selected = selected,
			.res = make_str(wk, ""),
		};

		obj_array_foreach(wk, choices, &ctx, make_option_choices_iter);
		choices = ctx.res;
	}

	switch (opt->type) {
	case op_boolean:
	case op_combo:
	case op_feature: {
		obj_lprintf(wk, log_info, "<%s>", get_cstr(wk, choices));
		break;
	}
	case op_string: {
		if (opt->source == option_value_source_default) {
			const struct str *def = get_str(wk, opt->val);
			obj_lprintf(wk,
				log_info,
				"<%s>, default: %s%s%s",
				get_cstr(wk, choices),
				sel_clr,
				def->len ? def->s : "''",
				no_clr);
		} else {
			obj_lprintf(wk, log_info, "%s%o%s", sel_clr, opt->val, no_clr);
		}
		break;
	}
	case op_integer:
		if (opt->source == option_value_source_default) {
			log_plain(log_info, "<%sN%s>", val_clr, no_clr);
			if (opt->min || opt->max) {
				log_plain(log_info, " where ");
				if (opt->min) {
					obj_lprintf(wk, log_info, "%o <= ", opt->min);
				}
				log_plain(log_info, "%sN%s", val_clr, no_clr);
				if (opt->max) {
					obj_lprintf(wk, log_info, " <= %o", opt->max);
				}
			}
			obj_lprintf(wk, log_info, ", default: %s%o%s", sel_clr, opt->val, no_clr);
		} else {
			obj_lprintf(wk, log_info, "%s%o%s", sel_clr, opt->val, no_clr);
		}
		break;
	case op_shell_array:
	case op_array:
		if (opt->source == option_value_source_default) {
			if (opt->type == op_shell_array) {
				log_plain(log_info, "<shell array>");
			} else {
				log_plain(log_info, "<array>");
			}
			if (opt->choices) {
				obj_lprintf(wk, log_info, " where value in %s", get_cstr(wk, choices));
			}

			obj_lprintf(wk, log_info, ", default: %s%o%s", sel_clr, opt->val, no_clr);
		} else {
			obj_lprintf(wk, log_info, "%s%o%s", sel_clr, opt->val, no_clr);
		}
		break;
	default: UNREACHABLE;
	}

	const char *source_name = 0;
	switch (opt->source) {
	case option_value_source_unset:
	case option_value_source_default: break;
	case option_value_source_environment: source_name = "environment"; break;
	case option_value_source_yield: break;
	case option_value_source_default_options: source_name = "default_options"; break;
	case option_value_source_subproject_default_options: source_name = "subproject default_options"; break;
	case option_value_source_override_options: source_name = "override option"; break;
	case option_value_source_deprecated_rename: source_name = "deprecated rename"; break;
	case option_value_source_commandline: source_name = "commandline"; break;
	}

	if (source_name) {
		obj_lprintf(wk, log_info, "*");
	}

	if (opt->description) {
		obj_lprintf(wk, log_info, " - %#o", opt->description);
	}

	if (source_name && ctx->list_opts->list_all) {
		obj_lprintf(wk, log_info, "\n     using value from: %s", source_name);
	}

	log_plain(log_info, "\n");
	return true;
}

struct list_options_pair {
	obj key;
	obj option;
};

static int32_t
list_options_pair_sort_func(const void *_a, const void *_b, void *_ctx)
{
	struct workspace *wk = _ctx;
	const struct list_options_pair *a = _a, *b = _b;

	struct obj_option *ao = get_obj_option(wk, a->option);
	struct obj_option *bo = get_obj_option(wk, b->option);

	if (ao->kind != bo->kind) {
		return (int32_t)bo->kind - (int32_t)ao->kind;
	}

	const struct str *a_key = get_str(wk, a->key), *b_key = get_str(wk, b->key);
	bool a_dot = str_contains(a_key, &STR(".")), b_dot = str_contains(b_key, &STR("."));
	if (a_dot != b_dot) {
		return (int32_t)a_dot - (int32_t)b_dot;
	}

	return str_cmp(a_key, b_key);
}

static void
list_options_dict(struct workspace *wk, struct list_options_ctx *ctx, obj dict)
{
	workspace_scratch_begin(wk);

	struct arr sorted = { 0 };
	arr_init(wk->a_scratch, &sorted, 64, struct list_options_pair);

	obj k, v;
	obj_dict_for(wk, dict, k, v) {
		arr_push(wk->a_scratch, &sorted, &(struct list_options_pair){ .key = k, .option = v });
	}

	arr_sort(&sorted, wk, list_options_pair_sort_func);

	for (uint32_t i = 0; i < sorted.len; ++i) {
		struct list_options_pair *pair = arr_get(&sorted, i);
		list_option(wk, ctx, pair->key, pair->option);
	}

	workspace_scratch_end(wk);
}

static enum iteration_result
load_options_for_subproject(struct workspace *wk, struct subprojects_common_ctx *ctx, const char *path)
{
	TSTR(cwd);

	struct wrap wrap = { 0 };
	if (!wrap_parse(wk, get_str(wk, current_project(wk)->subprojects_dir)->s, path, &wrap)) {
		return ir_err;
	}

	TSTR(meson_opts);
	bool exists = determine_option_file(wk, wrap.dest_dir.buf, &meson_opts);

	make_project(wk, &wk->cur_project, wrap.name.buf, wrap.dest_dir.buf, "");
	current_project(wk)->cfg.name = make_str(wk, wrap.name.buf);

	if (exists) {
		if (!wk->vm.behavior.eval_project_file(wk, meson_opts.buf, build_language_meson, language_opts, 0, 0)) {
			goto cont;
		}
	} else {
		current_project(wk)->opts = make_obj(wk, obj_dict);
	}

cont:
	wk->cur_project = 0;

	return ir_cont;
}

bool
list_options(struct workspace *wk, const struct list_options_opts *list_opts)
{
	bool ret = false;
	if (!(wk->init_flags & workspace_init_flag_runtime)) {
		workspace_init_runtime(wk);
	}

	bool load_from_build_dir = false;

	if (fs_file_exists("meson.build")) {
		load_from_build_dir = false;
	} else {
		TSTR(option_info);
		path_join(wk, &option_info, output_path.private_dir, output_path.paths[output_path_option_info].path);
		if (!fs_file_exists(option_info.buf)) {
			LOG_I("this command must be run from a build directory or the project root");
			goto ret;
		}

		load_from_build_dir = true;
	}

	if (!load_from_build_dir && list_opts->list_all) {
		if (!init_global_options(wk)) {
			UNREACHABLE;
		}
	}

	uint32_t idx;
	make_project(wk, &idx, "dummy", path_cwd(), "");

	if (!load_from_build_dir) {
		TSTR(meson_opts);
		bool exists = determine_option_file(wk, ".", &meson_opts);

		if (exists) {
			if (!wk->vm.behavior.eval_project_file(wk, meson_opts.buf, build_language_meson, language_opts, 0, 0)) {
				goto ret;
			}
		} else {
			current_project(wk)->opts = make_obj(wk, obj_dict);
		}

		{
			TSTR(subprojects_dir);
			TSTR(name);
			{
				workspace_perm_begin(wk);

				struct workspace az_wk = { 0 };
				workspace_init_bare(&az_wk, wk->a, wk->a_scratch);
				analyze_project_call(&az_wk);

				path_make_absolute(wk,
					&subprojects_dir,
					get_cstr(&az_wk, current_project(&az_wk)->subprojects_dir));

				obj az_name = current_project(&az_wk)->cfg.name;
				if (az_name) {
					const struct str *n = get_str(&az_wk, az_name);
					tstr_pushn(wk, &name, n->s, n->len);
				}

				workspace_perm_end(wk);
			}
			if (name.len) {
				current_project(wk)->cfg.name = tstr_into_str(wk, &name);
			}
			current_project(wk)->subprojects_dir = tstr_into_str(wk, &subprojects_dir);

			subprojects_foreach(wk, 0, 0, load_options_for_subproject);
		}

		if (list_opts->list_all) {
			if (!init_per_project_options(wk)) {
				goto ret;
			}
		}
	} else {
		if (!options_load_from_option_info(wk)) {
			goto ret;
		}
	}

	struct list_options_ctx ctx = { .list_opts = list_opts };

	bool had_project_options = false;

	uint32_t i;
	for (i = 0; i < wk->projects.len; ++i) {
		struct project *proj = arr_get(&wk->projects, i);

		uint32_t builtin_count = 0, non_builtin_count = 0;

		obj k, v;
		obj_dict_for(wk, proj->opts, k, v) {
			(void)k;
			struct obj_option *opt = get_obj_option(wk, v);

			if (opt->builtin) {
				if (is_option_filtered(wk, opt, true, list_opts->only_modified)) {
					continue;
				}

				if (list_opts->list_all) {
					++builtin_count;
				}
			} else {
				if (is_option_filtered(wk, opt, false, list_opts->only_modified)) {
					continue;
				}

				++non_builtin_count;
			}
		}

		if (non_builtin_count || builtin_count) {
			had_project_options = true;

			const char *name = get_cstr(wk, proj->cfg.name);
			ctx.subproject_name = i == 0 ? 0 : name;

			if (non_builtin_count || builtin_count) {
				log_plain(log_info, "%s options:\n", name);
			}

			if (non_builtin_count) {
				list_options_dict(wk, &ctx, proj->opts);

				if (!builtin_count) {
					log_plain(log_info, "\n");
				}
			}

			if (builtin_count) {
				ctx.show_builtin = true;
				log_plain(log_info, "  builtin options:\n");
				list_options_dict(wk, &ctx, proj->opts);
				ctx.show_builtin = false;

				log_plain(log_info, "\n");
			}

			ctx.subproject_name = 0;
		}
	}

	if (!had_project_options && !list_opts->list_all) {
		log_plain(log_info, "no project options defined\n");
	}

	if (list_opts->list_all) {
		ctx.show_builtin = true;
		log_plain(log_info, "builtin global options:\n");
		list_options_dict(wk, &ctx, wk->global_opts);
	}

	ret = true;
ret:
	return ret;
}
