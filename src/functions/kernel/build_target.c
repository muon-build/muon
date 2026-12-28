/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-FileCopyrightText: illiliti <illiliti@dimension.sh>
 * SPDX-FileCopyrightText: illiliti <illiliti@thunix.net>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include "toolchains.h"
#include <string.h>

#include "args.h"
#include "backend/common_args.h"
#include "buf_size.h"
#include "coerce.h"
#include "functions/build_target.h"
#include "functions/file.h"
#include "functions/generator.h"
#include "functions/kernel/build_target.h"
#include "functions/kernel/dependency.h"
#include "install.h"
#include "lang/analyze.h"
#include "lang/object_iterators.h"
#include "lang/typecheck.h"
#include "log.h"
#include "machines.h"
#include "options.h"
#include "platform/assert.h"
#include "platform/filesystem.h"
#include "platform/path.h"

enum build_target_kwargs {
	bt_kw_sources,
	bt_kw_include_directories,
	bt_kw_implicit_include_directories,
	bt_kw_dependencies,
	bt_kw_install,
	bt_kw_install_dir,
	bt_kw_install_mode,
	bt_kw_install_tag,
	bt_kw_install_vala_gir,
	bt_kw_install_vala_header,
	bt_kw_install_vala_vapi,
	bt_kw_link_with,
	bt_kw_link_whole,
	bt_kw_version,
	bt_kw_build_by_default,
	bt_kw_extra_files,
	bt_kw_target_type,
	bt_kw_name_prefix,
	bt_kw_name_suffix,
	bt_kw_soversion,
	bt_kw_link_depends,
	bt_kw_objects,
	bt_kw_pic,
	bt_kw_pie,
	bt_kw_build_rpath,
	bt_kw_install_rpath,
	bt_kw_export_dynamic,
	bt_kw_vs_module_defs,
	bt_kw_gnu_symbol_visibility,
	bt_kw_native,
	bt_kw_darwin_versions, // TODO
	bt_kw_implib, // TODO
	bt_kw_gui_app, // TODO
	bt_kw_link_language, // TODO
	bt_kw_win_subsystem, // TODO
	bt_kw_override_options,
	bt_kw_link_args,
	bt_kw_link_early_args,
	bt_kw_build_subdir,
	bt_kw_android_exe_type, // TODO
	bt_kw_shortname, // TODO (https://en.wikipedia.org/wiki/8.3_filename)
	bt_kwargs_count,
};
enum bt_lang_kwarg {
	bt_lang_kwarg_args,
	bt_lang_kwarg_static_args,
	bt_lang_kwarg_shared_args,
	bt_lang_kwarg_pch,
	bt_lang_kwarg_count,
};

static enum iteration_result
determine_linker_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct obj_build_target *tgt = _ctx;

	struct compiler_language fl;

	if (!filename_to_compiler_language(wk, get_file_path_str(wk, val), &fl)) {
		LOG_W("unable to determine language for '%s'", get_file_path(wk, val));
		return ir_cont;
	}

	if (!coalesce_link_languages(wk, tgt->dep_internal.link_language, fl, &tgt->dep_internal.link_language)) {
		return ir_err;
	}

	return ir_cont;
}

static enum iteration_result
determine_linker_from_objects_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct obj_build_target *tgt = _ctx;

	struct compiler_language fl;

	/*
	 * Try to see if the file looks like
	 * path/to/object.primary_extension
	 * or
	 * path/to/object.secondary_extension.primary_extension
	 *
	 * The secondary extension is preferred but will fall back to primary if it
	 * is not present or not found
	 */

	struct str_cut cut;
	if (!str_rcut(get_file_path_str(wk, val), '.', &cut)) {
		// no extension
		return ir_cont;
	}

	struct str primary_ext = cut.after, secondary_ext = { 0 };

	if (str_rcut(&cut.before, '.', &cut)) {
		secondary_ext = cut.after;
	}

	if (extension_to_compiler_language(wk, &secondary_ext, &fl)) {
		// prefery secondary extension
	} else if (!extension_to_compiler_language(wk, &primary_ext, &fl)) {
		LOG_W("unable to determine language for '%s'", get_file_path(wk, val));
		return ir_cont;
	}

	if (!coalesce_link_languages(wk, tgt->dep_internal.link_language, fl, &tgt->dep_internal.link_language)) {
		return ir_err;
	}

	return ir_cont;
}

static bool
build_tgt_determine_linker(struct workspace *wk, struct obj_build_target *tgt)
{
	if (!obj_array_foreach(wk, tgt->src, tgt, determine_linker_iter)) {
		return ir_err;
	}

	if (!obj_array_foreach(wk, tgt->objects, tgt, determine_linker_from_objects_iter)) {
		return ir_err;
	}

	if (!tgt->dep_internal.link_language.id) {
		obj compiler = try_get_toolchain_for_language_family(wk, tgt->machine, language_family_c);
		if (compiler) {
			tgt->dep_internal.link_language = get_obj_compiler(wk, compiler)->lang;
		}
	}

	if (!tgt->dep_internal.link_language.id) {
		vm_error(wk, "unable to determine linker for target");
		return false;
	}

	return true;
}

struct process_build_tgt_sources_ctx {
	uint32_t err_node;
	obj tgt_id;
	obj res;
	obj prepend_include_directories;
	bool implicit_include_directories;
};

static bool
process_source_include(struct workspace *wk, struct process_build_tgt_sources_ctx *ctx, obj val)
{
	const char *src = get_file_path(wk, val);

	if (!path_is_subpath(wk, wk->build_root, src)) {
		return true;
	}

	TSTR(dir);
	TSTR(path);
	relativize_build_file_path(wk, &path, src);

	struct obj_build_target *tgt = get_obj_build_target(wk, ctx->tgt_id);
	obj_array_push(wk, tgt->dep_internal.order_deps, tstr_into_str(wk, &path));

	if (!tgt->dep_internal.raw.order_deps) {
		tgt->dep_internal.raw.order_deps = make_obj(wk, obj_array);
	}
	obj_array_push(wk, tgt->dep_internal.raw.order_deps, val);

	if (!ctx->implicit_include_directories) {
		return true;
	}

	path_dirname(wk, &dir, src);

	obj inc;
	inc = make_obj(wk, obj_include_directory);
	struct obj_include_directory *d = get_obj_include_directory(wk, inc);
	d->path = tstr_into_str(wk, &dir);
	obj_array_push(wk, ctx->prepend_include_directories, inc);

	// mkdir so that the include dir doesn't get pruned later on
	if (!fs_mkdir_p(wk, dir.buf)) {
		return false;
	}

	return true;
}

static void
build_tgt_inc_required_compiler(struct workspace *wk, struct obj_build_target *tgt, struct compiler_language lang)
{
	obj n;
	if (obj_dict_get_language(wk, tgt->required_compilers, lang, &n)) {
		obj_dict_set_language(wk, tgt->required_compilers, lang, n + 1);
	} else {
		obj_dict_set_language(wk, tgt->required_compilers, lang, 1);
		const struct language *compiles_to
			= toolchain_language_get(wk, toolchain_language_get(wk, lang)->compiles_to);
		if (!compiles_to->is_linkable) {
			build_tgt_inc_required_compiler(wk, tgt, compiles_to->id);
		}
	}
}


static enum iteration_result
build_tgt_push_source_files_iter(struct workspace *wk, void *_ctx, obj val)
{
	struct process_build_tgt_sources_ctx *ctx = _ctx;
	struct obj_build_target *tgt = get_obj_build_target(wk, ctx->tgt_id);

	if (file_is_linkable(wk, val)) {
		obj_array_push(wk, tgt->dep_internal.link_with, val);
		return ir_cont;
	}

	struct compiler_language lang;
	if (!filename_to_compiler_language(wk, get_file_path_str(wk, val), &lang)
		|| toolchain_language_get(wk, lang)->is_header) {
		obj_array_push(wk, tgt->extra_files, val);

		// process every file that is either a header, or isn't
		// recognized, as a header
		if (!process_source_include(wk, ctx, val)) {
			return ir_err;
		}
		return ir_cont;
	} else if (toolchain_language_get(wk, lang)->is_linkable) {
		obj_array_push(wk, tgt->objects, val);
		return ir_cont;
	}

	build_tgt_inc_required_compiler(wk, tgt, lang);

	obj_array_push(wk, ctx->res, val);
	return ir_cont;
}

static enum iteration_result
process_build_tgt_sources_iter(struct workspace *wk, void *_ctx, obj val)
{
	obj res;
	struct process_build_tgt_sources_ctx *ctx = _ctx;

	switch (get_obj_type(wk, val)) {
	case obj_generated_list:
		if (!generated_list_process_for_target(wk, ctx->err_node, val, ctx->tgt_id, true, &res)) {
			return ir_err;
		}
		break;
	default: {
		if (!coerce_files(wk, ctx->err_node, val, &res)) {
			return ir_err;
		}
		break;
	}
	}

	obj_array_foreach(wk, res, ctx, build_tgt_push_source_files_iter);
	return ir_cont;
}

static bool
type_from_kw(struct workspace *wk, uint32_t node, obj t, enum tgt_type *res)
{
	const char *tgt_type = get_cstr(wk, t);
	struct {
		char *name;
		enum tgt_type type;
	} tgt_tbl[] = {
		{
			"executable",
			tgt_executable,
		},
		{
			"shared_library",
			tgt_dynamic_library,
		},
		{
			"shared_module",
			tgt_shared_module,
		},
		{
			"static_library",
			tgt_static_library,
		},
		{
			"both_libraries",
			tgt_dynamic_library | tgt_static_library,
		},
		{
			"library",
			get_option_default_library(wk),
		},
		{ 0 },
	};
	uint32_t i;

	for (i = 0; tgt_tbl[i].name; ++i) {
		if (strcmp(tgt_type, tgt_tbl[i].name) == 0) {
			*res = tgt_tbl[i].type;
			break;
		}
	}

	if (!tgt_tbl[i].name) {
		vm_error_at(wk, node, "unsupported target type '%s'", tgt_type);
		return false;
	}

	return true;
}

static void
setup_soname(struct workspace *wk, struct obj_build_target *tgt, const char *plain_name, obj sover, obj ver)
{
	char soversion[BUF_SIZE_1k] = { "." };
	bool have_soversion = false;

	if (sover) {
		have_soversion = true;
		strncpy(&soversion[1], get_cstr(wk, sover), BUF_SIZE_1k - 2);
	} else if (ver) {
		have_soversion = true;
		strncpy(&soversion[1], get_cstr(wk, ver), BUF_SIZE_1k - 2);
		char *p;
		if ((p = strchr(&soversion[1], '.'))) {
			*p = 0;
		}
	}

	tgt->soname = make_strf(wk, "%s%s", plain_name, have_soversion ? soversion : "");
}

static bool
setup_implib_and_defs(struct workspace *wk, struct obj_build_target *tgt, const char *plain_name, struct args_kw *akw)
{
	{
		obj comp = 0;
		obj_dict_get_language(wk, current_project(wk)->toolchains[tgt->machine], tgt->dep_internal.link_language, &comp);
		const char *suffix = 0;
		if (comp) {
			suffix = toolchain_compiler_flatten_one_optional(wk, toolchain_linker_implib_suffix(wk, comp));
		}
		if (!suffix) {
			switch (get_option_namingscheme(wk, current_project(wk), tgt->override_options)) {
			case opt_namingscheme_classic: suffix = "-implib.lib"; break;
			case opt_namingscheme_platform: suffix = ".dll.lib"; break;
			}
		}
		TSTR(implib);
		tstr_pushf(wk, &implib, "%s%s", plain_name, suffix);
		TSTR(path);
		path_join(wk, &path, get_cstr(wk, tgt->build_dir), implib.buf);
		tgt->implib = tstr_into_str(wk, &path);
	}

	if (akw[bt_kw_vs_module_defs].set)
	{
		if (!coerce_file(wk, akw[bt_kw_vs_module_defs].node, akw[bt_kw_vs_module_defs].val, &tgt->vs_module_defs)) {
			return false;
		}
	}

	return true;
}

static void
setup_dllname(struct workspace *wk, struct obj_build_target *tgt, const char *plain_name, obj dllver, obj ver)
{
	if (dllver) {
		tgt->soname = make_strf(wk, "%s-%s.dll", plain_name, get_cstr(wk, dllver));
	} else if (ver) {
		char buf[BUF_SIZE_1k];

		strncpy(buf, get_cstr(wk, ver), sizeof(buf) - 1);
		char *tmp = strchr(buf, '.');
		if (tmp) {
			*tmp = '\0';
			tgt->soname = make_strf(wk, "%s-%s.dll", plain_name, buf);
		}
	}

	if (!tgt->soname) {
		tgt->soname = make_strf(wk, "%s.dll", plain_name);
	}
}

static bool
setup_shared_object_symlinks(struct workspace *wk,
	struct obj_build_target *tgt,
	const char *plain_name,
	obj *plain_name_install,
	obj *soname_install)
{
	TSTR(soname_symlink);
	TSTR(plain_name_symlink);

	if (!fs_mkdir_p(wk, get_cstr(wk, tgt->build_dir))) {
		return false;
	}

	if (!str_eql(get_str(wk, tgt->build_name), get_str(wk, tgt->soname))) {
		path_join(wk, &soname_symlink, get_cstr(wk, tgt->build_dir), get_cstr(wk, tgt->soname));

		if (!fs_make_symlink(get_cstr(wk, tgt->build_name), soname_symlink.buf, true)) {
			return false;
		}

		*soname_install = tstr_into_str(wk, &soname_symlink);
	}

	if (!str_eql(&STRL(plain_name), get_str(wk, tgt->soname))
		&& !str_eql(&STRL(plain_name), get_str(wk, tgt->build_name))) {
		path_join(wk, &plain_name_symlink, get_cstr(wk, tgt->build_dir), plain_name);

		if (!fs_make_symlink(get_cstr(wk, tgt->soname), plain_name_symlink.buf, true)) {
			return false;
		}

		*plain_name_install = tstr_into_str(wk, &plain_name_symlink);
	}

	return true;
}

static bool
determine_target_build_name(struct workspace *wk,
	struct obj_build_target *tgt,
	obj sover,
	obj ver,
	obj name_pre,
	obj name_suff,
	char plain_name[BUF_SIZE_2k])
{
	char ver_dll[BUF_SIZE_1k];
	const char *pref, *suff = 0, *ver_suff = 0;

	*ver_dll = '\0';

	switch (tgt->type) {
	case tgt_executable:
		pref = "";
		if (machine_definitions[tgt->machine]->is_windows) {
			suff = "exe";
		} else {
			suff = 0;
		}
		break;
	case tgt_static_library:
		if (machine_definitions[tgt->machine]->sys == machine_system_cygwin) {
			pref = "cyg";
		} else {
			pref = "lib";
		}

		switch (get_option_namingscheme(wk, current_project(wk), tgt->override_options)) {
		case opt_namingscheme_classic: suff = "a"; break;
		case opt_namingscheme_platform: {
			if (machine_definitions[tgt->machine]->is_windows) {
				suff = "lib";
			} else {
				suff = "a";
			}
			break;
		}
		}
		break;
	case tgt_shared_module:
	case tgt_dynamic_library:
		if (machine_definitions[tgt->machine]->sys == machine_system_cygwin) {
			pref = "cyg";
		} else if (machine_definitions[tgt->machine]->sys == machine_system_windows) {
			pref = "";
		} else {
			pref = "lib";
		}

		if (machine_definitions[tgt->machine]->is_windows) {
			suff = "dll";
			if (sover) {
				strncpy(ver_dll, get_cstr(wk, sover), sizeof(ver_dll) - 1);
			} else if (ver) {
				strncpy(ver_dll, get_cstr(wk, ver), sizeof(ver_dll) - 1);
				char *ver_tmp = strchr(ver_dll, '.');
				if (ver_tmp) {
					*ver_tmp = 0;
				} else {
					*ver_dll = 0;
				}
			}
		} else if (machine_definitions[tgt->machine]->sys == machine_system_darwin) {
			suff = "dylib";
		} else {
			suff = "so";
			if (ver) {
				ver_suff = get_cstr(wk, ver);
			} else if (sover) {
				ver_suff = get_cstr(wk, sover);
			}
		}
		break;
	default: assert(false && "unreachable"); return false;
	}

	if (name_pre) {
		pref = get_cstr(wk, name_pre);
	}

	if (name_suff) {
		suff = get_cstr(wk, name_suff);
	}

	if (machine_definitions[tgt->machine]->is_windows) {
		snprintf(plain_name, BUF_SIZE_2k, "%s%s", pref, get_cstr(wk, tgt->name));
		tgt->build_name = make_strf(wk,
			"%s%s%s%s%s",
			plain_name,
			*ver_dll ? "-" : "",
			*ver_dll ? ver_dll : "",
			suff ? "." : "",
			suff ? suff : "");
	} else {
		snprintf(plain_name,
			BUF_SIZE_2k,
			"%s%s%s%s",
			pref,
			get_cstr(wk, tgt->name),
			suff ? "." : "",
			suff ? suff : "");
		tgt->build_name = make_strf(wk, "%s%s%s", plain_name, ver_suff ? "." : "", ver_suff ? ver_suff : "");
	}

	return true;
}

static bool
typecheck_empty_array(struct workspace *wk, struct args_kw *kw)
{
	if (!kw->set || get_obj_type(wk, kw->val) != obj_array) {
		return true;
	}

	if (get_obj_array(wk, kw->val)->len == 0) {
		kw->val = 0;
		kw->set = false;
		return true;
	}

	type_tag t = kw->type & (obj_typechecking_type_tag | (~tc_array));

	vm_error_at(
		wk, kw->node, "expexted %s or an empty array for keyword %s", typechecking_type_to_s(wk, t), kw->key);
	return false;
}

static struct args_kw *
get_args_kw_lang(struct args_kw *akw, struct compiler_language lang)
{
	return &akw[bt_kwargs_count + (bt_lang_kwarg_count * (lang.id - 1))];
}

static bool
create_target(struct workspace *wk,
	obj name,
	obj sources,
	struct args_kw *akw,
	enum tgt_type type,
	bool ignore_sources,
	obj *res)
{
	char plain_name[BUF_SIZE_2k + 1] = { 0 };
	*res = make_obj(wk, obj_build_target);
	struct obj_build_target *tgt = get_obj_build_target(wk, *res);
	tgt->type = type;
	tgt->name = name;
	tgt->cwd = current_project(wk)->cwd;
	{
		if (akw[bt_kw_build_subdir].set) {
			TSTR(build_dir);
			path_push(wk, &build_dir, get_cstr(wk, current_project(wk)->build_dir));
			path_push(wk, &build_dir, get_cstr(wk, akw[bt_kw_build_subdir].val));
			tgt->build_dir = tstr_into_str(wk, &build_dir);
		} else {
			tgt->build_dir = current_project(wk)->build_dir;
		}
	}
	tgt->machine = coerce_machine_kind(wk, &akw[bt_kw_native]);
	tgt->callstack = vm_callstack(wk);
	tgt->args = make_obj(wk, obj_dict);
	tgt->src = make_obj(wk, obj_array);
	tgt->required_compilers = make_obj(wk, obj_dict);
	tgt->extra_files = make_obj(wk, obj_array);

	{ // dep internal setup
		enum build_dep_flag flags = 0;
		if (get_option_default_both_libraries(wk, current_project(wk), 0) == default_both_libraries_auto) {
			if (tgt->type & tgt_static_library) {
				flags |= build_dep_flag_both_libs_static;
				flags |= build_dep_flag_recursive;
			} else if (tgt->type & tgt_dynamic_library) {
				flags |= build_dep_flag_both_libs_shared;
				flags |= build_dep_flag_recursive;
			}
		}

		struct build_dep_raw raw = {
			.link_with = akw[bt_kw_link_with].val,
			.link_whole = akw[bt_kw_link_whole].val,
			.deps = akw[bt_kw_dependencies].val,
		};

		{
			const struct {
				struct args_kw *kw;
				obj *dest;
			} rpath_kwargs[] = {
				{ &akw[bt_kw_build_rpath], &raw.build_rpath },
				{ &akw[bt_kw_install_rpath], &raw.install_rpath },
			};

			for (uint32_t i = 0; i < ARRAY_LEN(rpath_kwargs); ++i) {
				if (rpath_kwargs[i].kw->set && get_str(wk, rpath_kwargs[i].kw->val)->len) {
					*rpath_kwargs[i].dest = make_obj(wk, obj_array);
					obj_array_push(wk, *rpath_kwargs[i].dest, rpath_kwargs[i].kw->val);
				}
			}
		}

		if (!dependency_create(wk, &raw, &tgt->dep_internal, flags)) {
			return false;
		}
	}

	if (!deps_check_machine_matches(wk,
		    tgt->name,
		    tgt->machine,
		    akw[bt_kw_link_with].val,
		    akw[bt_kw_link_whole].val,
		    akw[bt_kw_dependencies].val)) {
		return false;
	}

	if (akw[bt_kw_override_options].set) {
		if (!parse_and_set_override_options(wk,
			    akw[bt_kw_override_options].node,
			    akw[bt_kw_override_options].val,
			    &tgt->override_options)) {
			return false;
		}
	}

	obj sover = 0;
	if (akw[bt_kw_soversion].set) {
		if (!coerce_num_to_string(wk, akw[bt_kw_soversion].node, akw[bt_kw_soversion].val, &sover)) {
			return false;
		}
	}

	if (!determine_target_build_name(wk,
		    tgt,
		    sover,
		    akw[bt_kw_version].val,
		    akw[bt_kw_name_prefix].val,
		    akw[bt_kw_name_suffix].val,
		    plain_name)) {
		return false;
	}

	{ // build target flags
		{ // pic
			bool pic = false;
			if (akw[bt_kw_pic].set) {
				pic = get_obj_bool(wk, akw[bt_kw_pic].val);

				if (!pic && tgt->type & (tgt_dynamic_library | tgt_shared_module)) {
					vm_error_at(
						wk, akw[bt_kw_pic].node, "shared libraries must be compiled as pic");
					return false;
				}
			} else {
				bool staticpic = get_option_bool(wk, tgt->override_options, "b_staticpic", true);

				if (tgt->type & tgt_static_library) {
					pic = staticpic;
				} else if (tgt->type & (tgt_dynamic_library | tgt_shared_module)) {
					pic = true;
				}
			}

			if (pic) {
				tgt->flags |= build_tgt_flag_pic;
			}
		}

		{ // pie
			bool pie = false;

			if (akw[bt_kw_pie].set) {
				pie = get_obj_bool(wk, akw[bt_kw_pie].val);

				if (pie && (tgt->type & tgt_executable) != tgt_executable) {
					vm_error_at(wk, akw[bt_kw_pie].node, "pie cannot be set for non-executables");
					return false;
				}
			} else if ((tgt->type & tgt_executable) == tgt_executable) {
				pie = get_option_bool(wk, tgt->override_options, "b_pie", false);
			}

			if (pie) {
				tgt->flags |= build_tgt_flag_pie;
			}
		}

		if (!akw[bt_kw_build_by_default].set || get_obj_bool(wk, akw[bt_kw_build_by_default].val)) {
			tgt->flags |= build_tgt_flag_build_by_default;
		}

		struct args_kw *vis = &akw[bt_kw_gnu_symbol_visibility];
		if (vis->set && get_str(wk, vis->val)->len) {
			const struct str *str = get_str(wk, vis->val);
			if (str_eql(str, &STR("default"))) {
				tgt->visibility = compiler_visibility_type_default;
			} else if (str_eql(str, &STR("hidden"))) {
				tgt->visibility = compiler_visibility_type_hidden;
			} else if (str_eql(str, &STR("internal"))) {
				tgt->visibility = compiler_visibility_type_internal;
			} else if (str_eql(str, &STR("protected"))) {
				tgt->visibility = compiler_visibility_type_protected;
			} else if (str_eql(str, &STR("inlineshidden"))) {
				tgt->visibility = compiler_visibility_type_inlineshidden;
			} else {
				vm_error_at(wk, vis->node, "unknown visibility '%s'", get_cstr(wk, vis->val));
				return false;
			}

			tgt->flags |= build_tgt_flag_visibility;
		}
	}

	{ /* tgt_build_path */
		TSTR(path);
		path_join(wk, &path, get_cstr(wk, tgt->build_dir), get_cstr(wk, tgt->build_name));

		tgt->build_path = make_str(wk, path.buf);

		tstr_pushs(wk, &path, ".p");

		tgt->private_path = tstr_into_str(wk, &path);
	}

	bool implicit_include_directories = akw[bt_kw_implicit_include_directories].set ?
						    get_obj_bool(wk, akw[bt_kw_implicit_include_directories].val) :
						    true;
	obj prepend_include_directories = make_obj(wk, obj_array);

	{ // sources
		if (akw[bt_kw_objects].set) {
			if (!coerce_files(wk, akw[bt_kw_objects].node, akw[bt_kw_objects].val, &tgt->objects)) {
				return false;
			}

			obj deduped;
			obj_array_dedup(wk, tgt->objects, &deduped);
			tgt->objects = deduped;
		} else {
			tgt->objects = make_obj(wk, obj_array);
		}

		obj_array_extend(wk, tgt->objects, tgt->dep_internal.objects);
		obj_array_dedup_in_place(wk, &tgt->objects);

		if (!ignore_sources) {
			if (akw[bt_kw_sources].set) {
				obj_array_extend(wk, sources, akw[bt_kw_sources].val);
			}

			obj_array_extend(wk, sources, tgt->dep_internal.sources);

			struct process_build_tgt_sources_ctx ctx = {
				.res = tgt->src,
				.tgt_id = *res,
				.prepend_include_directories = prepend_include_directories,
				.implicit_include_directories = implicit_include_directories,
			};

			if (!obj_array_foreach_flat(wk, sources, &ctx, process_build_tgt_sources_iter)) {
				return false;
			}

			obj deduped;
			obj_array_dedup(wk, tgt->src, &deduped);
			tgt->src = deduped;
		}

		if (!get_obj_array(wk, tgt->src)->len && !get_obj_array(wk, tgt->objects)->len
			&& !akw[bt_kw_link_whole].set && tgt->type != tgt_static_library) {
			vm_error(wk, "target declared with no linkable sources");
			return false;
		}

		if (akw[bt_kw_extra_files].set) {
			obj_array_extend(wk, tgt->extra_files, akw[bt_kw_extra_files].val);
		}
	}

	{ // include directories
		obj include_directories = make_obj(wk, obj_array);

		if (implicit_include_directories) {
			obj_array_push(wk, include_directories, current_project(wk)->cwd);
		}

		if (akw[bt_kw_include_directories].set) {
			obj_array_extend(wk, include_directories, akw[bt_kw_include_directories].val);
		}

		obj_array_extend_nodup(wk, include_directories, prepend_include_directories);

		obj coerced;
		if (!coerce_include_dirs(wk, 0, include_directories, false, &coerced)) {
			return false;
		}

		obj_array_extend_nodup(wk, coerced, tgt->dep_internal.include_directories);
		tgt->dep_internal.include_directories = coerced;
	}

	{ // language args
		for (uint32_t i = 1; i < wk->language_registry.languages.len; ++i) {
			struct compiler_language l = { i };
			struct args_kw *akw_lang = get_args_kw_lang(akw, l);

			obj args = 0;
			if (!obj_dict_get_language(wk, tgt->args, l, &args)) {
				args = make_obj(wk, obj_array);
				obj_dict_set_language(wk, tgt->args, l, args);
			}

			if (akw_lang[bt_lang_kwarg_args].set) {
				obj_array_extend(wk, args, akw_lang[bt_lang_kwarg_args].val);
			}
			if (akw_lang[bt_lang_kwarg_static_args].set && type == tgt_static_library) {
				obj_array_extend(wk, args, akw_lang[bt_lang_kwarg_static_args].val);
			}
			if (akw_lang[bt_lang_kwarg_shared_args].set && type == tgt_dynamic_library) {
				obj_array_extend(wk, args, akw_lang[bt_lang_kwarg_shared_args].val);
			}

			{ // pch
				struct args_kw *pch_kw = &akw_lang[bt_lang_kwarg_pch];
				if (!typecheck_empty_array(wk, pch_kw)) {
					return false;
				}

				if (!pch_kw->set) {
					continue;
				}

				if (!toolchain_language_get(wk, l)->header_language.id) {
					vm_error_at(wk,
						pch_kw->node,
						"language %s does not support pch",
						compiler_language_to_s(wk, l));
					return false;
				}

				obj pch;

				if (get_obj_type(wk, pch_kw->val) == obj_build_target) {
					struct obj_build_target *pch_tgt = get_obj_build_target(wk, pch_kw->val);
					if ((pch_tgt->type & tgt_static_library) != tgt_static_library) {
						vm_error_at(wk,
							pch_kw->node,
							"this build target must be a static library to be used as a pch");
						return false;
					}

					obj pch_tgt_pch;
					if (!pch_tgt->pch
						|| !obj_dict_get_language(wk, pch_tgt->pch, l, &pch_tgt_pch)) {
						vm_error_at(wk,
							pch_kw->node,
							"this build target does not define a pch for %s",
							compiler_language_to_s(wk, l));
						return false;
					}

					if (get_obj_type(wk, pch_tgt_pch) == obj_build_target) {
						vm_error_at(wk,
							pch_kw->node,
							"cannot use a build target for pch which itself uses a build target for pch");
						return false;
					}

					pch = pch_kw->val;
				} else {
					if (!coerce_file(wk, pch_kw->node, pch_kw->val, &pch)) {
						return false;
					}
				}

				if (!tgt->pch) {
					tgt->pch = make_obj(wk, obj_dict);
				}
				obj_dict_set_language(wk, tgt->pch, l, pch);

				build_tgt_inc_required_compiler(wk, tgt, l);
			}
		}
	}

	if (!build_tgt_determine_linker(wk, tgt)) {
		return false;
	}

	if (akw[bt_kw_export_dynamic].set && get_obj_bool(wk, akw[bt_kw_export_dynamic].val)) {
		tgt->flags |= build_tgt_flag_export_dynamic;

		if (machine_definitions[tgt->machine]->is_windows) {
			if (!setup_implib_and_defs(wk, tgt, plain_name, akw)) {
				return false;
			}
		}
	}

	{
		// Check if this target references any languages that inherit their
		// compile args from another language.  If it does, we inc_required the
		// first language that is inherited from and already added to the
		// project.  This is so that a target consisting solely of languages
		// that inherit their args get those args defined.
		obj k, _v;
		obj_dict_for(wk, tgt->required_compilers, k, _v) {
			struct compiler_language lang = { k };
			const struct language *l = toolchain_language_get(wk, lang);
			if (l->inherit_compile_args) {
				obj inherit_name;
				obj_array_for(wk, l->inherit_compile_args, inherit_name) {
					struct compiler_language inherit;
					if (!s_to_compiler_language(wk, get_str(wk, inherit_name), &inherit)) {
						UNREACHABLE;
					}

					obj _v;
					if (obj_dict_get_language(
						    wk, current_project(wk)->toolchains[tgt->machine], inherit, &_v)) {
						build_tgt_inc_required_compiler(wk, tgt, inherit);
						break;
					}
				}
			}
		}
	}

	{ // Verify required compilers
		obj k, _v;
		obj_dict_for(wk, tgt->required_compilers, k, _v) {
			struct compiler_language lang = { k };
			if (!obj_dict_get_language(wk, current_project(wk)->toolchains[tgt->machine], lang, &_v)) {
				vm_error(wk, "no %s compiler defined for language %s",
					machine_kind_to_s(tgt->machine),
					compiler_language_to_s(wk, lang));
				return false;
			}
		}

		if (!obj_dict_get_language(wk, current_project(wk)->toolchains[tgt->machine], tgt->dep_internal.link_language, &_v)) {
			vm_error(wk, "no %s compiler defined for link language %s",
				machine_kind_to_s(tgt->machine),
				compiler_language_to_s(wk, tgt->dep_internal.link_language));
			return false;
		}
	}

	{ // Process rpath
		// It would be nice to put this in dependency_create, but it requires a compiler
		obj comp;
		if (!obj_dict_get_language(
			    wk, current_project(wk)->toolchains[tgt->machine], tgt->dep_internal.link_language, &comp)) {
			UNREACHABLE;
		}
		tgt->dep_internal.build_rpath = ca_linker_process_rpath_for_target(wk, comp, tgt);
	}

	obj soname_install = 0, plain_name_install = 0;

	// soname handling
	if (type & (tgt_dynamic_library | tgt_shared_module)) {
		if (machine_definitions[tgt->machine]->is_windows) {
			setup_dllname(wk, tgt, plain_name, sover, akw[bt_kw_version].val);
			if (!setup_implib_and_defs(wk, tgt, plain_name, akw)) {
				return false;
			}
		} else {
			setup_soname(wk, tgt, plain_name, sover, akw[bt_kw_version].val);

			if (type == tgt_dynamic_library) {
				if (!setup_shared_object_symlinks(
					    wk, tgt, plain_name, &plain_name_install, &soname_install)) {
					return false;
				}
			}
		}
	}

	// link depends
	if (akw[bt_kw_link_depends].set) {
		obj depends;
		if (!coerce_files(wk, akw[bt_kw_link_depends].node, akw[bt_kw_link_depends].val, &depends)) {
			return false;
		}

		tgt->link_depends = depends;
	}

	if (akw[bt_kw_install].set && get_obj_bool(wk, akw[bt_kw_install].val)) {
		tgt->flags |= build_tgt_flag_installed;

		obj install_dir = 0;
		if (akw[bt_kw_install_dir].set) {
			install_dir = akw[bt_kw_install_dir].val;
		} else {
			switch (type) {
			case tgt_executable: get_option_value(wk, current_project(wk), "bindir", &install_dir); break;
			case tgt_static_library:
				get_option_value(wk, current_project(wk), "libdir", &install_dir);
				break;
			case tgt_dynamic_library:
			case tgt_shared_module: {
				if (machine_definitions[tgt->machine]->is_windows) {
					get_option_value(wk, current_project(wk), "bindir", &install_dir);
				} else {
					get_option_value(wk, current_project(wk), "libdir", &install_dir);
				}
				break;
			}
			default: assert(false && "unreachable"); break;
			}
		}

		TSTR(install_src);
		path_join(wk, &install_src, get_cstr(wk, tgt->build_dir), get_cstr(wk, tgt->build_name));

		TSTR(install_dest);
		path_join(wk, &install_dest, get_cstr(wk, install_dir), get_cstr(wk, tgt->build_name));

		struct obj_install_target *install_tgt;
		if (!(install_tgt = push_install_target(wk,
			      tstr_into_str(wk, &install_src),
			      tstr_into_str(wk, &install_dest),
			      akw[bt_kw_install_mode].val))) {
			return false;
		}

		{
			if (get_obj_array(wk, tgt->dep_internal.install_rpath)->len) {
				install_tgt->add_rpaths = tgt->dep_internal.install_rpath;
			}

			if (get_obj_array(wk, tgt->dep_internal.build_rpath)->len) {
				install_tgt->strip_rpaths = tgt->dep_internal.build_rpath;
			}
		}

		if (soname_install) {
			push_install_target_install_dir(wk, soname_install, install_dir, akw[bt_kw_install_mode].val);
		}

		if (plain_name_install) {
			push_install_target_install_dir(
				wk, plain_name_install, install_dir, akw[bt_kw_install_mode].val);
		}

		if (tgt->implib) {
			obj implib_install = 0;
			if (akw[bt_kw_install_dir].set) {
				// install_dir has precedence over libdir for implib install.
				// See test.json in "117 shared module".
				implib_install = akw[bt_kw_install_dir].val;
			} else {
				get_option_value(wk, current_project(wk), "libdir", &implib_install);
			}
			push_install_target_install_dir(
				wk, tgt->implib, implib_install, akw[bt_kw_install_mode].val);
		}
	}

	tgt->dep = (struct build_dep){
		.link_language = tgt->dep_internal.link_language,
		.include_directories = tgt->dep_internal.include_directories,
		.order_deps = tgt->dep_internal.order_deps,
		.build_rpath = tgt->dep_internal.build_rpath,
		.install_rpath = tgt->dep_internal.install_rpath,
		.raw = tgt->dep_internal.raw,
	};

	if (tgt->type == tgt_static_library) {
		tgt->dep.link_whole = tgt->dep_internal.link_whole;
		tgt->dep.link_with = tgt->dep_internal.link_with;
		tgt->dep.link_with_not_found = tgt->dep_internal.link_with_not_found;
		tgt->dep.frameworks = tgt->dep_internal.frameworks;
		obj_array_dup(wk, tgt->dep_internal.link_args, &tgt->dep.link_args);
	}

	if (akw[bt_kw_link_args].set) {
		obj_array_extend(wk, tgt->dep_internal.link_args, akw[bt_kw_link_args].val);
	}

	if (akw[bt_kw_link_early_args].set) {
		obj_array_extend(wk, tgt->dep_internal.link_early_args, akw[bt_kw_link_early_args].val);
	}

	if (tgt->flags & build_tgt_generated_include) {
		const char *private_path = get_cstr(wk, tgt->private_path);

		// mkdir so that the include dir doesn't get pruned later on
		if (!fs_mkdir_p(wk, private_path)) {
			return false;
		}
	}

	L("adding build target %s", get_cstr(wk, tgt->build_name));
	obj_array_push(wk, current_project(wk)->targets, *res);
	return true;
}

static bool
both_libs_can_reuse_objects(struct workspace *wk, struct args_kw *akw)
{
	for (uint32_t i = 1; i < wk->language_registry.languages.len; ++i) {
		struct compiler_language l = { i };
		struct args_kw *akw_lang = get_args_kw_lang(akw, l);
		if (akw_lang[bt_lang_kwarg_static_args].set || akw_lang[bt_lang_kwarg_shared_args].set) {
			return false;
		}
	}

	return true;
}

static bool
tgt_common(struct workspace *wk, obj *res, enum tgt_type type, enum tgt_type argtype, bool tgt_type_from_kw)
{
	struct args_norm an[] = {
		{ TYPE_TAG_GLOB | tc_coercible_files | tc_generated_list,
			.desc = "The name for this build target, followed by an optional list of sources." },
		ARG_TYPE_NULL,
	};

	struct args_kw akw_base[] = {
		[bt_kw_sources] = { "sources", TYPE_TAG_LISTIFY | tc_coercible_files | tc_generated_list },
		[bt_kw_include_directories] = { "include_directories", TYPE_TAG_LISTIFY | tc_coercible_inc },
		[bt_kw_implicit_include_directories] = { "implicit_include_directories", obj_bool },
		[bt_kw_dependencies] = { "dependencies", TYPE_TAG_LISTIFY | tc_dependency },
		[bt_kw_install] = { "install", obj_bool },
		[bt_kw_install_dir] = { "install_dir", obj_string },
		[bt_kw_install_mode] = { "install_mode", tc_install_mode_kw },
		[bt_kw_install_tag] = { "install_tag", tc_string }, // TODO
		[bt_kw_install_vala_gir] = { "install_vala_gir", tc_string | tc_bool }, // TODO
		[bt_kw_install_vala_header] = { "install_vala_header", tc_string | tc_bool }, // TODO
		[bt_kw_install_vala_vapi] = { "install_vala_vapi", tc_string | tc_bool }, // TODO
		[bt_kw_link_with] = { "link_with", tc_link_with_kw },
		[bt_kw_link_whole] = { "link_whole", tc_link_with_kw },
		[bt_kw_version] = { "version", obj_string },
		[bt_kw_build_by_default] = { "build_by_default", obj_bool },
		[bt_kw_extra_files] = { "extra_files", TYPE_TAG_LISTIFY | tc_coercible_files },
		[bt_kw_target_type] = { "target_type", obj_string },
		[bt_kw_name_prefix] = { "name_prefix", tc_string | tc_array },
		[bt_kw_name_suffix] = { "name_suffix", tc_string | tc_array },
		[bt_kw_soversion] = { "soversion", tc_number | tc_string },
		[bt_kw_link_depends] = { "link_depends",
			TYPE_TAG_LISTIFY | tc_string | tc_file | tc_custom_target | tc_build_target | tc_build_target },
		[bt_kw_objects] = { "objects", TYPE_TAG_LISTIFY | tc_file | tc_string },
		[bt_kw_pic] = { "pic", obj_bool },
		[bt_kw_pie] = { "pie", obj_bool },
		[bt_kw_build_rpath] = { "build_rpath", obj_string },
		[bt_kw_install_rpath] = { "install_rpath", obj_string },
		[bt_kw_export_dynamic] = { "export_dynamic", obj_bool },
		[bt_kw_vs_module_defs] = { "vs_module_defs", tc_string | tc_file | tc_custom_target },
		[bt_kw_gnu_symbol_visibility] = { "gnu_symbol_visibility", obj_string },
		[bt_kw_native] = { "native", obj_bool },
		[bt_kw_darwin_versions] = { "darwin_versions", TYPE_TAG_LISTIFY | tc_string | tc_number },
		[bt_kw_implib] = { "implib", tc_bool | tc_string },
		[bt_kw_gui_app] = { "gui_app", obj_bool },
		[bt_kw_link_language] = { "link_language", obj_string },
		[bt_kw_win_subsystem] = { "win_subsystem", obj_string },
		[bt_kw_override_options] = { "override_options", COMPLEX_TYPE_PRESET(tc_cx_options_dict_or_list) },
		[bt_kw_link_args] = { "link_args", TYPE_TAG_LISTIFY | obj_string },
		[bt_kw_link_early_args] = { "link_early_args", TYPE_TAG_LISTIFY | obj_string },
		[bt_kw_build_subdir] = { "build_subdir", obj_string },
		[bt_kw_android_exe_type] = { "android_exe_type", obj_string },
		[bt_kw_shortname] = { "shortname", obj_string },
	};

	struct arr akw_arr;
	kwargs_arr_init(wk, &akw_arr);

	for (uint32_t i = 0; i < bt_kwargs_count; ++i) {
		kwargs_arr_push(wk, &akw_arr, &akw_base[i]);
	}

	for (uint32_t i = 1; i < wk->language_registry.languages.len; ++i) {
		const struct language *lang = arr_get(&wk->language_registry.languages, i);
		if (wk->vm.dumping_docs) {
			static struct language generic_lang = { .name = STR_static("<lang>") };
			lang = &generic_lang;
		}

		kwargs_arr_push(wk,
			&akw_arr,
			&(struct args_kw){ tstr_f(wk, "%s_args", lang->name.s), TYPE_TAG_LISTIFY | obj_string });
		kwargs_arr_push(wk,
			&akw_arr,
			&(struct args_kw){ tstr_f(wk, "%s_static_args", lang->name.s), TYPE_TAG_LISTIFY | obj_string });
		kwargs_arr_push(wk,
			&akw_arr,
			&(struct args_kw){ tstr_f(wk, "%s_shared_args", lang->name.s), TYPE_TAG_LISTIFY | obj_string });

		kwargs_arr_push(wk,
			&akw_arr,
			&(struct args_kw){
				tstr_f(wk, "%s_pch", lang->name.s), tc_string | tc_file | tc_build_target | tc_array });

		if (wk->vm.dumping_docs) {
			break;
		}
	}

	struct args_kw *akw = (struct args_kw *)akw_arr.e;
	if (!pop_args(wk, an, akw)) {
		return false;
	}

	obj name, sources;
	{
		uint32_t len = get_obj_array(wk, an[0].val)->len;
		if (len == 0) {
			vm_error_at(wk, an[0].node, "build target must have a name");
			return false;
		}

		name = obj_array_get_head(wk, an[0].val);
		if (!typecheck(wk, an[0].node, name, obj_string)) {
			return false;
		}

		sources = obj_array_slice(wk, an[0].val, 1, len);
	}

	if (tgt_type_from_kw) {
		if (!akw[bt_kw_target_type].set) {
			vm_error(wk, "missing required kwarg: %s", akw[bt_kw_target_type].key);
			return false;
		}

		if (wk->vm.in_analyzer) {
			if (get_obj_type(wk, akw[bt_kw_target_type].val) == obj_typeinfo) {
				*res = make_typeinfo(wk, tc_build_target | tc_both_libs);
				return true;
			}
		}

		if (!type_from_kw(wk, akw[bt_kw_target_type].node, akw[bt_kw_target_type].val, &type)) {
			return false;
		}
	} else {
		if (akw[bt_kw_target_type].set) {
			vm_error_at(wk, akw[bt_kw_target_type].node, "invalid kwarg");
			return false;
		}
	}

	static const enum tgt_type keyword_validity[bt_kwargs_count] = {
		[bt_kw_version] = tgt_dynamic_library,
		[bt_kw_soversion] = tgt_dynamic_library,
	};

	uint32_t i;
	for (i = 0; i < bt_kwargs_count; ++i) {
		if (keyword_validity[i] && akw[i].set && !(keyword_validity[i] & argtype)) {
			vm_error_at(wk, akw[i].node, "invalid kwarg");
			return false;
		}
	}

	if (!typecheck_empty_array(wk, &akw[bt_kw_name_suffix])) {
		return false;
	} else if (!typecheck_empty_array(wk, &akw[bt_kw_name_prefix])) {
		return false;
	}

	if (wk->vm.in_analyzer) {
		type_tag return_type = tc_build_target, both_libs = tgt_static_library | tgt_dynamic_library;
		if ((argtype & both_libs) == both_libs) {
			return_type = tc_both_libs;
		}
		*res = make_typeinfo(wk, return_type);
		return true;
	}

	if (type == (tgt_static_library | tgt_dynamic_library) && !akw[bt_kw_pic].set) {
		akw[bt_kw_pic].val = make_obj_bool(wk, true);
		akw[bt_kw_pic].set = true;
	}

	bool multi_target = false;
	obj tgt = 0;

	for (i = 0; i <= tgt_type_count; ++i) {
		enum tgt_type t = 1 << i;

		if (!(type & t)) {
			continue;
		}

		bool ignore_sources = false;

		if (tgt && !multi_target) {
			multi_target = true;
			*res = make_obj(wk, obj_array);
			obj_array_push(wk, *res, tgt);

			if (both_libs_can_reuse_objects(wk, akw)) {
				// If this target is a multi-target (both_libraries),
				// set the objects argument with objects from the
				// previous target

				obj objects;
				if (!build_target_extract_all_objects(wk, an[0].node, tgt, &objects, true)) {
					return false;
				}

				if (akw[bt_kw_objects].set) {
					obj_array_extend(wk, akw[bt_kw_objects].val, objects);
				} else {
					akw[bt_kw_objects].set = true;
					akw[bt_kw_objects].val = objects;
					akw[bt_kw_objects].node = an[0].node;
				}

				ignore_sources = true;
			}
		}

		if (!create_target(wk, name, sources, akw, t, ignore_sources, &tgt)) {
			return false;
		}

		if (multi_target) {
			obj_array_push(wk, *res, tgt);
		} else {
			*res = tgt;
		}
	}

	if (multi_target) {
		obj val;
		val = make_obj(wk, obj_both_libs);
		struct obj_both_libs *both = get_obj_both_libs(wk, val);
		both->static_lib = obj_array_index(wk, *res, 0);
		both->dynamic_lib = obj_array_index(wk, *res, 1);
		*res = val;

		assert(get_obj_build_target(wk, both->static_lib)->type == tgt_static_library);
		assert(get_obj_build_target(wk, both->dynamic_lib)->type == tgt_dynamic_library);
	}

	return true;
}

FUNC_IMPL(kernel, executable, tc_build_target)
{
	return tgt_common(wk, res, tgt_executable, tgt_executable, false);
}

FUNC_IMPL(kernel, static_library, tc_build_target)
{
	return tgt_common(wk, res, tgt_static_library, tgt_static_library, false);
}

FUNC_IMPL(kernel, shared_library, tc_build_target)
{
	return tgt_common(wk, res, tgt_dynamic_library, tgt_dynamic_library, false);
}

FUNC_IMPL(kernel, both_libraries, tc_both_libs)
{
	return tgt_common(
		wk, res, tgt_static_library | tgt_dynamic_library, tgt_static_library | tgt_dynamic_library, false);
}

FUNC_IMPL(kernel, library, tc_build_target | tc_both_libs)
{
	return tgt_common(wk, res, get_option_default_library(wk), tgt_static_library | tgt_dynamic_library, false);
}

FUNC_IMPL(kernel, shared_module, tc_build_target)
{
	return tgt_common(wk, res, tgt_shared_module, tgt_shared_module, false);
}

FUNC_IMPL(kernel, build_target, tc_build_target | tc_both_libs)
{
	return tgt_common(wk, res, 0, tgt_executable | tgt_static_library | tgt_dynamic_library, true);
}

FUNC_REGISTER(kernel_build_target)
{
	FUNC_IMPL_REGISTER(kernel, both_libraries);
	FUNC_IMPL_REGISTER(kernel, build_target);
	FUNC_IMPL_REGISTER(kernel, executable);
	FUNC_IMPL_REGISTER(kernel, library);
	FUNC_IMPL_REGISTER(kernel, shared_library);
	FUNC_IMPL_REGISTER(kernel, shared_module);
	FUNC_IMPL_REGISTER(kernel, static_library);
}
