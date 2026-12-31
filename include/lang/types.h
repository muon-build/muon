/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef MUON_LANG_TYPES_H
#define MUON_LANG_TYPES_H
#include <stdbool.h>
#include <stdint.h>

typedef uint32_t obj;
typedef uint64_t type_tag;

struct args_norm {
	type_tag type;
	const char *name;
	const char *desc;
	obj val;
	uint32_t node;
	bool set, optional;
};

struct args_kw {
	const char *key;
	type_tag type;
	const char *desc;
	obj val;
	uint32_t node;
	bool set;
	bool required;
	bool extension;
	bool allow_not_found;
};

struct typecheck_closure_sig {
	const struct args_norm *an;
	const struct args_kw *akw;
	type_tag return_type;
};

enum language_mode {
	language_external,
	language_internal,
	language_opts,
	language_mode_count,

	language_extended,
};

enum build_language {
	build_language_meson,
	build_language_cmake,
};

enum log_level {
	log_quiet,
	log_error,
	log_warn,
	log_note,
	log_info,
	log_debug,
	log_level_count,
};

enum toolchain_component {
	toolchain_component_compiler,
	toolchain_component_linker,
	toolchain_component_archiver,
};
#define toolchain_component_count 3 // Keep in sync with above

union obj_dict_big_dict_value {
	uint64_t u64;
	struct {
		obj key, val;
	} val;
};

enum error_message_flag {
	error_message_flag_no_source = 1 << 0,
	error_message_flag_coalesce = 1 << 1,
};

enum requirement_type {
	requirement_skip,
	requirement_required,
	requirement_auto,
};

enum str_flags {
	str_flag_big = 1 << 0,
	str_flag_mutable = 1 << 1,
};

struct str {
	const char *s;
	uint32_t len;
	enum str_flags flags;
};

struct target_triple {
	struct str arch, vendor, system, env;
};

enum create_option_flag {
	create_option_flag_per_machine = 1 << 0,
};

#endif
