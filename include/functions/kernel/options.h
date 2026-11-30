/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef MUON_FUNCTIONS_KERNEL_OPTIONS_H
#define MUON_FUNCTIONS_KERNEL_OPTIONS_H

#include "lang/func_lookup.h"

bool rewrite_option_value(struct workspace *wk, const struct obj_option *o, const struct str *name, obj *res);

FUNC_REGISTER(kernel_options);
#endif
