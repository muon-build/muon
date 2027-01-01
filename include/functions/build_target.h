/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef MUON_FUNCTIONS_BUILD_TARGET_H
#define MUON_FUNCTIONS_BUILD_TARGET_H
#include "lang/func_lookup.h"

struct tgt_src_to_output_path_opts {
	bool relative;
	const char *force_ext;
};

bool tgt_src_to_output_path(struct workspace *wk,
	const struct obj_build_target *tgt,
	struct compiler_language lang,
	obj src_file,
	struct tgt_src_to_output_path_opts *opts,
	struct tstr *res);
bool tgt_src_to_pch_path(struct workspace *wk,
	const struct obj_build_target *tgt,
	struct compiler_language lang,
	obj src_file,
	struct tstr *res);

bool build_target_extract_all_objects(struct workspace *wk, uint32_t ip, obj self, obj *res, bool recursive);

FUNC_REGISTER(build_target);
#endif
