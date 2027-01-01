/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-FileCopyrightText: illiliti <illiliti@dimension.sh>
 * SPDX-FileCopyrightText: Owen Rafferty <owen@owenrafferty.com>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef MUON_COMPILERS_H
#define MUON_COMPILERS_H

#include <stdbool.h>
#include <stdint.h>

#include "datastructures/arr.h"
#include "lang/types.h"
#include "machines.h"

struct workspace;
struct obj_compiler;

struct compiler_language {
	uint32_t id;
};

#define FOREACH_COMPILER_OPTIMIZATION_LVL(_) \
	_(plain) \
	_(0) \
	_(1) \
	_(2) \
	_(3) \
	_(g) \
	_(s) \

#define TOOLCHAIN_ENUM(v) compiler_optimization_lvl_##v,
enum compiler_optimization_lvl {
	FOREACH_COMPILER_OPTIMIZATION_LVL(TOOLCHAIN_ENUM)
};
#undef TOOLCHAIN_ENUM

#define FOREACH_COMPILER_PGO_STAGE(_) \
	_(generate) \
	_(use) \

#define TOOLCHAIN_ENUM(v) compiler_pgo_stage_##v,
enum compiler_pgo_stage {
	FOREACH_COMPILER_PGO_STAGE(TOOLCHAIN_ENUM)
};
#undef TOOLCHAIN_ENUM

#define FOREACH_COMPILER_WARNING_LVL(_) \
	_(0) \
	_(1) \
	_(2) \
	_(3) \
	_(everything)

#define TOOLCHAIN_ENUM(v) compiler_warning_lvl_##v,
enum compiler_warning_lvl {
	FOREACH_COMPILER_WARNING_LVL(TOOLCHAIN_ENUM)
};
#undef TOOLCHAIN_ENUM

#define FOREACH_COMPILER_VISIBILITY_TYPE(_) \
	_(default) \
	_(hidden) \
	_(internal) \
	_(protected) \
	_(inlineshidden)

#define TOOLCHAIN_ENUM(v) compiler_visibility_type_##v,
enum compiler_visibility_type {
	FOREACH_COMPILER_VISIBILITY_TYPE(TOOLCHAIN_ENUM)
};
#undef TOOLCHAIN_ENUM

#define TOOLCHAIN_TRUE ((void *)1)
#define TOOLCHAIN_FALSE 0

#define TOOLCHAIN_PARAMS_BASE struct workspace *wk, obj comp
#define TOOLCHAIN_PARAM_NAMES_BASE wk, comp

#define SNIPPET_PARAMS_BASE struct workspace *wk, struct compiler_language l
#define SNIPPET_PARAM_NAMES_BASE wk, l

#define TOOLCHAIN_SIG_0 TOOLCHAIN_PARAMS_BASE
#define TOOLCHAIN_SIG_1i TOOLCHAIN_PARAMS_BASE, obj i1
#define TOOLCHAIN_SIG_1n TOOLCHAIN_PARAMS_BASE, obj n1
#define TOOLCHAIN_SIG_1s TOOLCHAIN_PARAMS_BASE, const char *s1
#define TOOLCHAIN_SIG_2s TOOLCHAIN_PARAMS_BASE, const char *s1, const char *s2
#define TOOLCHAIN_SIG_ns TOOLCHAIN_PARAMS_BASE, obj ns1
#define TOOLCHAIN_SIG_kw TOOLCHAIN_PARAMS_BASE, struct args_kw *akw
#define TOOLCHAIN_SIG_0rb TOOLCHAIN_PARAMS_BASE
#define TOOLCHAIN_SIG_1srb TOOLCHAIN_PARAMS_BASE, const char *s1
#define TOOLCHAIN_SIG_1s1b TOOLCHAIN_PARAMS_BASE, const char *s1, bool b1

#define TOOLCHAIN_SIG_0rs SNIPPET_PARAMS_BASE, struct args_kw *akw
#define TOOLCHAIN_SIG_1srs SNIPPET_PARAMS_BASE, obj s1, struct args_kw *akw
#define TOOLCHAIN_SIG_2srs SNIPPET_PARAMS_BASE, obj s1, obj s2, struct args_kw *akw

#define TOOLCHAIN_ARGS_RETURN obj
#define TOOLCHAIN_PARAMS_0 TOOLCHAIN_ARGS_RETURN, 0, (TOOLCHAIN_SIG_0), (TOOLCHAIN_PARAM_NAMES_BASE)
#define TOOLCHAIN_PARAMS_1i TOOLCHAIN_ARGS_RETURN, 1i, (TOOLCHAIN_SIG_1i), (TOOLCHAIN_PARAM_NAMES_BASE, i1)
#define TOOLCHAIN_PARAMS_1n TOOLCHAIN_ARGS_RETURN, 1n, (TOOLCHAIN_SIG_1n), (TOOLCHAIN_PARAM_NAMES_BASE, n1)
#define TOOLCHAIN_PARAMS_1s TOOLCHAIN_ARGS_RETURN, 1s, (TOOLCHAIN_SIG_1s), (TOOLCHAIN_PARAM_NAMES_BASE, s1)
#define TOOLCHAIN_PARAMS_2s TOOLCHAIN_ARGS_RETURN, 2s, (TOOLCHAIN_SIG_2s), (TOOLCHAIN_PARAM_NAMES_BASE, s1, s2)
#define TOOLCHAIN_PARAMS_1s1b TOOLCHAIN_ARGS_RETURN, 1s1b, (TOOLCHAIN_SIG_1s1b), (TOOLCHAIN_PARAM_NAMES_BASE, s1, b1)
#define TOOLCHAIN_PARAMS_ns TOOLCHAIN_ARGS_RETURN, ns, (TOOLCHAIN_SIG_ns), (TOOLCHAIN_PARAM_NAMES_BASE, ns1)
#define TOOLCHAIN_PARAMS_kw TOOLCHAIN_ARGS_RETURN, kw, (TOOLCHAIN_SIG_kw), (TOOLCHAIN_PARAM_NAMES_BASE, akw)
#define TOOLCHAIN_PARAMS_0rb bool, 0rb, (TOOLCHAIN_SIG_0rb), (TOOLCHAIN_PARAM_NAMES_BASE)
#define TOOLCHAIN_PARAMS_1srb bool, 1srb, (TOOLCHAIN_SIG_1srb), (TOOLCHAIN_PARAM_NAMES_BASE, s1)

#define TOOLCHAIN_PARAMS_0rs TOOLCHAIN_ARGS_RETURN, 0rs, (TOOLCHAIN_SIG_0rs), (SNIPPET_PARAM_NAMES_BASE, akw)
#define TOOLCHAIN_PARAMS_1srs TOOLCHAIN_ARGS_RETURN, 1srs, (TOOLCHAIN_SIG_1srs), (SNIPPET_PARAM_NAMES_BASE, s1, akw)
#define TOOLCHAIN_PARAMS_2srs TOOLCHAIN_ARGS_RETURN, 2srs, (TOOLCHAIN_SIG_2srs), (SNIPPET_PARAM_NAMES_BASE, s1, s2, akw)

#define FOREACH_COMPILER_ARG(_)                                    \
	_(always, compiler, TOOLCHAIN_PARAMS_0)                    \
	_(argument_syntax, compiler, TOOLCHAIN_PARAMS_0)           \
	_(asan_lundef_warning, compiler, TOOLCHAIN_PARAMS_0rb)     \
	_(check_ignored_option, compiler, TOOLCHAIN_PARAMS_1srb)   \
	_(color_output, compiler, TOOLCHAIN_PARAMS_1s)             \
	_(compile_only, compiler, TOOLCHAIN_PARAMS_0)              \
	_(coverage, compiler, TOOLCHAIN_PARAMS_0)                  \
	_(cpp_disable_rtti, compiler, TOOLCHAIN_PARAMS_0)          \
	_(cpp_exception_handling, compiler, TOOLCHAIN_PARAMS_1s)   \
	_(crt, compiler, TOOLCHAIN_PARAMS_1s1b)                    \
	_(debug, compiler, TOOLCHAIN_PARAMS_0)                     \
	_(debugfile, compiler, TOOLCHAIN_PARAMS_1s)                \
	_(define, compiler, TOOLCHAIN_PARAMS_1s)                   \
	_(deps, compiler, TOOLCHAIN_PARAMS_2s)                     \
	_(deps_type, compiler, TOOLCHAIN_PARAMS_0)                 \
	_(do_archiver_passthrough, compiler, TOOLCHAIN_PARAMS_0rb) \
	_(do_linker_passthrough, compiler, TOOLCHAIN_PARAMS_0rb)   \
	_(dumpmachine, compiler, TOOLCHAIN_PARAMS_0)               \
	_(emit_pch, compiler, TOOLCHAIN_PARAMS_0)                  \
	_(force_language, compiler, TOOLCHAIN_PARAMS_1s)           \
	_(include, compiler, TOOLCHAIN_PARAMS_1s)                  \
	_(include_dirafter, compiler, TOOLCHAIN_PARAMS_1s)         \
	_(include_pch, compiler, TOOLCHAIN_PARAMS_1s)              \
	_(include_system, compiler, TOOLCHAIN_PARAMS_1s)           \
	_(lib, compiler, TOOLCHAIN_PARAMS_1s)                      \
	_(linker_delimiter, compiler, TOOLCHAIN_PARAMS_0)          \
	_(linker_passthrough, compiler, TOOLCHAIN_PARAMS_ns)       \
	_(lto_compile, compiler, TOOLCHAIN_PARAMS_1n)              \
	_(lto_link, compiler, TOOLCHAIN_PARAMS_1n)                 \
	_(lto_supported, compiler, TOOLCHAIN_PARAMS_0rb)           \
	_(object_ext, compiler, TOOLCHAIN_PARAMS_0)                \
	_(optimization, compiler, TOOLCHAIN_PARAMS_1i)             \
	_(output, compiler, TOOLCHAIN_PARAMS_1s)                   \
	_(pch_ext, compiler, TOOLCHAIN_PARAMS_0)                   \
	_(per_source_output, compiler, TOOLCHAIN_PARAMS_0rb)       \
	_(permissive, compiler, TOOLCHAIN_PARAMS_0)                \
	_(pgo, compiler, TOOLCHAIN_PARAMS_1i)                      \
	_(pic, compiler, TOOLCHAIN_PARAMS_0)                       \
	_(pie, compiler, TOOLCHAIN_PARAMS_0)                       \
	_(preprocess_only, compiler, TOOLCHAIN_PARAMS_0)           \
	_(print_search_dirs, compiler, TOOLCHAIN_PARAMS_0)         \
	_(sanitize, compiler, TOOLCHAIN_PARAMS_ns)                 \
	_(set_std, compiler, TOOLCHAIN_PARAMS_1s)                  \
	_(std_unsupported, compiler, TOOLCHAIN_PARAMS_1srb)        \
	_(to_native, compiler, TOOLCHAIN_PARAMS_ns)                \
	_(version, compiler, TOOLCHAIN_PARAMS_0)                   \
	_(visibility, compiler, TOOLCHAIN_PARAMS_1i)               \
	_(warn_everything, compiler, TOOLCHAIN_PARAMS_0)           \
	_(warning_lvl, compiler, TOOLCHAIN_PARAMS_1i)              \
	_(werror, compiler, TOOLCHAIN_PARAMS_0)                    \
	_(winvalid_pch, compiler, TOOLCHAIN_PARAMS_0)

#define FOREACH_LINKER_ARG(_)                                  \
	_(allow_shlib_undefined, linker, TOOLCHAIN_PARAMS_0)   \
	_(always, linker, TOOLCHAIN_PARAMS_0)                  \
	_(as_needed, linker, TOOLCHAIN_PARAMS_0)               \
	_(check_ignored_option, linker, TOOLCHAIN_PARAMS_1srb) \
	_(coverage, linker, TOOLCHAIN_PARAMS_0)                \
	_(cpp_exception_handling, linker, TOOLCHAIN_PARAMS_1s) \
	_(cpp_disable_rtti, linker, TOOLCHAIN_PARAMS_0)        \
	_(debug, linker, TOOLCHAIN_PARAMS_0)                   \
	_(def, linker, TOOLCHAIN_PARAMS_1s)                    \
	_(end_group, linker, TOOLCHAIN_PARAMS_0)               \
	_(export_dynamic, linker, TOOLCHAIN_PARAMS_0)          \
	_(fatal_warnings, linker, TOOLCHAIN_PARAMS_0)          \
	_(fuse_ld, linker, TOOLCHAIN_PARAMS_0)                 \
	_(implib, linker, TOOLCHAIN_PARAMS_1s)                 \
	_(implib_suffix, linker, TOOLCHAIN_PARAMS_0)           \
	_(input_output, linker, TOOLCHAIN_PARAMS_2s)           \
	_(lib, linker, TOOLCHAIN_PARAMS_1s)                    \
	_(no_undefined, linker, TOOLCHAIN_PARAMS_0)            \
	_(pgo, linker, TOOLCHAIN_PARAMS_1i)                    \
	_(process_rpath, linker, TOOLCHAIN_PARAMS_kw)          \
	_(rpath, linker, TOOLCHAIN_PARAMS_ns)                  \
	_(sanitize, linker, TOOLCHAIN_PARAMS_ns)               \
	_(shared, linker, TOOLCHAIN_PARAMS_0)                  \
	_(shared_module, linker, TOOLCHAIN_PARAMS_0)           \
	_(soname, linker, TOOLCHAIN_PARAMS_1s)                 \
	_(start_group, linker, TOOLCHAIN_PARAMS_0)             \
	_(to_native, linker, TOOLCHAIN_PARAMS_ns)              \
	_(version, linker, TOOLCHAIN_PARAMS_0)                 \
	_(whole_archive, linker, TOOLCHAIN_PARAMS_1s)

#define FOREACH_STATIC_LINKER_ARG(_)                        \
	_(always, archiver, TOOLCHAIN_PARAMS_0)        \
	_(base, archiver, TOOLCHAIN_PARAMS_0)          \
	_(input_output, archiver, TOOLCHAIN_PARAMS_2s) \
	_(needs_wipe, archiver, TOOLCHAIN_PARAMS_0rb)  \
	_(version, archiver, TOOLCHAIN_PARAMS_0)

enum language_family {
	language_family_unknown,
	language_family_c,
};

struct language {
	struct compiler_language id;
	struct str name;
	struct compiler_language compiles_to;
	struct compiler_language link_language;
	struct compiler_language header_language;
	bool is_header;
	bool is_linkable;
	obj exts;
	obj out_ext;
	obj coalesce_link_language;
	obj on_added;
	obj inherit_compile_args;
	obj snippets;
	obj get_option_compile_args;
	obj get_option_link_args;
	enum language_family family;
	const char *env_option_names[toolchain_component_count];
};

#define FOREACH_LANGUAGE_SNIPPET(_)                                  \
	_(alignment, TOOLCHAIN_PARAMS_1srs) \
	_(attribute, TOOLCHAIN_PARAMS_1srs) \
	_(check_header, TOOLCHAIN_PARAMS_1srs) \
	_(get_define, TOOLCHAIN_PARAMS_1srs) \
	_(compute_int, TOOLCHAIN_PARAMS_1srs) \
	_(has_builtin_function, TOOLCHAIN_PARAMS_1srs) \
	_(has_function, TOOLCHAIN_PARAMS_1srs) \
	_(has_header_symbol, TOOLCHAIN_PARAMS_2srs) \
	_(has_member, TOOLCHAIN_PARAMS_2srs) \
	_(has_type, TOOLCHAIN_PARAMS_1srs) \
	_(minimal_exe, TOOLCHAIN_PARAMS_0rs) \
	_(sizeof, TOOLCHAIN_PARAMS_1srs) \

enum toolchain_arg {
#define TOOLCHAIN_ARG_MEMBER_(comp, _name) toolchain_handler_##comp##_name,
#define TOOLCHAIN_ARG_MEMBER(name, comp, type) TOOLCHAIN_ARG_MEMBER_(comp, _##name)
	FOREACH_COMPILER_ARG(TOOLCHAIN_ARG_MEMBER) FOREACH_LINKER_ARG(TOOLCHAIN_ARG_MEMBER)
		FOREACH_STATIC_LINKER_ARG(TOOLCHAIN_ARG_MEMBER)
#undef TOOLCHAIN_ARG_MEMBER
#undef TOOLCHAIN_ARG_MEMBER_
};

struct toolchain_id {
	const char *id;
	const char *public_id;
};

struct toolchain_registry_component {
	struct toolchain_id id;
	obj detect, overrides, exe, on_detect;
	struct {
		obj fn;
		uint32_t type;
	} sub_components[toolchain_component_count];
};

struct toolchain_registry {
	obj ids[toolchain_component_count];
	struct arr components[toolchain_component_count];
};

struct language_registry {
	struct arr languages;
};

struct compiler_check_cache_key {
	struct obj_compiler *comp;
	const char *argstr;
	const char *src;
	uint32_t argc;
};

struct compiler_check_cache_value {
	obj value;
	bool success;
};

obj compiler_check_cache_key(struct workspace *wk, const struct compiler_check_cache_key *key);
bool compiler_check_cache_get(struct workspace *wk, obj key, struct compiler_check_cache_value *val);
void compiler_check_cache_set(struct workspace *wk, obj key, const struct compiler_check_cache_value *val);

bool toolchain_component_type_from_s(struct workspace *wk, enum toolchain_component comp, const char *name, uint32_t *res);
const struct toolchain_id *toolchain_component_type_to_id(struct workspace *wk, enum toolchain_component comp, uint32_t val);
const char *toolchain_component_to_s(enum toolchain_component comp);
bool toolchain_component_from_s(struct workspace *wk, const char *name, uint32_t *res);

const char *compiler_language_to_s(struct workspace *wk, struct compiler_language l);
bool s_to_compiler_language(struct workspace *wk, const struct str *s, struct compiler_language *l);

bool filename_to_compiler_language(struct workspace *wk, const struct str *s, struct compiler_language *l);
bool extension_to_compiler_language(struct workspace *wk, const struct str *ext, struct compiler_language *l);
const char *compiler_language_extension(struct workspace *wk, struct compiler_language l);
bool coalesce_link_languages(struct workspace *wk,
	struct compiler_language cur,
	struct compiler_language new,
	struct compiler_language *res);

bool
toolchain_register_component(struct workspace *wk,
	enum toolchain_component component,
	const struct toolchain_registry_component *base);

enum toolchain_detect_flag {
	toolchain_detect_flag_silent = 1 << 0,
};
bool toolchain_detect(struct workspace *wk, obj *comp, enum machine_kind machine, struct compiler_language lang, enum toolchain_detect_flag flags);
void toolchains_init(struct workspace *wk);

bool toolchain_overrides_validate(struct workspace *wk, uint32_t ip, obj handlers, enum toolchain_component component);
struct tstr;
bool language_snippets_validate(struct workspace *wk, uint32_t ip, obj handlers);
void toolchain_overrides_doc(struct workspace *wk, enum toolchain_component c, struct tstr *buf);
void language_snippets_doc(struct workspace *wk, struct tstr *buf);

struct toolchain_dump_opts {
	const char *s1, *s2;
	bool b1;
	uint32_t i1;
	int64_t n1;
	obj ns1;
};
void toolchain_dump(struct workspace *wk, obj comp, struct toolchain_dump_opts *opts);

#define TOOLCHAIN_ARG_MEMBER_(name, _name, component, return_type, _type, params, names) \
	return_type toolchain_##component##_name params;
#define TOOLCHAIN_ARG_MEMBER(name, comp, type) TOOLCHAIN_ARG_MEMBER_(name, _##name, comp, type)

FOREACH_COMPILER_ARG(TOOLCHAIN_ARG_MEMBER)
FOREACH_LINKER_ARG(TOOLCHAIN_ARG_MEMBER)
FOREACH_STATIC_LINKER_ARG(TOOLCHAIN_ARG_MEMBER)

#undef TOOLCHAIN_ARG_MEMBER
#undef TOOLCHAIN_ARG_MEMBER_

#define TOOLCHAIN_ARG_MEMBER_(name, return_type, _type, params, names) \
	return_type language_snippet_##name params;
#define TOOLCHAIN_ARG_MEMBER(name, type) TOOLCHAIN_ARG_MEMBER_(name, type)

FOREACH_LANGUAGE_SNIPPET(TOOLCHAIN_ARG_MEMBER)

#undef TOOLCHAIN_ARG_MEMBER
#undef TOOLCHAIN_ARG_MEMBER_

const char *compiler_log_prefix(struct workspace *wk, struct compiler_language lang, enum machine_kind machine);

const char *toolchain_compiler_flatten_one(struct workspace *wk, obj comp_id, obj args);
const char *toolchain_compiler_flatten_one_optional(struct workspace *wk, obj args);

const struct language *toolchain_language_get(struct workspace *wk, struct compiler_language l);

// use a language id as a key for an obj_dict
// note: these dicts don't print very nicely
bool obj_dict_get_language(struct workspace *wk, obj dict, const struct compiler_language l, obj *res);
void obj_dict_set_language(struct workspace *wk, obj dict, const struct compiler_language l, obj v);

obj try_get_toolchain_for_language_family(struct workspace *wk, enum machine_kind machine, enum language_family family);

obj
lookup_toolchain_handler_override(struct workspace *wk,
	obj compiler,
	enum toolchain_component component,
	uint32_t handler_index);

enum toolchain_handler_arity {
	toolchain_handler_arity_0,
	toolchain_handler_arity_0rs,
	toolchain_handler_arity_1i,
	toolchain_handler_arity_1n,
	toolchain_handler_arity_1s,
	toolchain_handler_arity_1srs,
	toolchain_handler_arity_2s,
	toolchain_handler_arity_2srs,
	toolchain_handler_arity_1s1b,
	toolchain_handler_arity_ns,
	toolchain_handler_arity_kw,
	toolchain_handler_arity_0rb,
	toolchain_handler_arity_1srb,
};

struct toolchain_handler_info {
	const char *name;
	enum toolchain_handler_arity arity;
	const char *desc;
	const char *enum_arg;
	struct args_norm an[4];
	struct args_kw akw[2];
	struct typecheck_closure_sig sig;
	uint32_t index;
};

struct toolchain_handler_info *
toolchain_handler_info_get(enum toolchain_component component, const char *n);

struct toolchain_handler_info *
toolchain_handler_info_array_get(enum toolchain_component component, uint32_t *out_len);

bool
toolchain_language_compiled_ext(struct workspace *wk,
	enum machine_kind machine,
	struct compiler_language lang,
	const char **ext);
#endif
