/*
 * SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "compat.h"

#include <stdarg.h>
#include <stdlib.h> // exit
#include <string.h>

#include "buf_size.h"
#include "datastructures/arr.h"
#include "error.h"
#include "formats/ansi.h"
#include "lang/workspace.h"
#include "log.h"
#include "platform/assert.h"
#include "platform/path.h"

void
error_diagnostic_store_init(struct workspace *wk)
{
	wk->diagnostic_store = ar_make(wk->a, struct error_diagnostic_store);
	arr_init(wk->a, &wk->diagnostic_store->messages, 32, struct error_diagnostic_message);
}

void
error_diagnostic_store_push(struct workspace *wk, uint32_t src_idx, struct source_location location, enum log_level lvl, const char *msg)
{
	uint32_t mlen = strlen(msg);
	char *m = ar_alloc(wk->a, mlen + 1, 1, 1);
	memcpy(m, msg, mlen);

	arr_push(wk->a, &wk->diagnostic_store->messages,
		&(struct error_diagnostic_message){
			.location = location,
			.lvl = lvl,
			.msg = m,
			.src_idx = src_idx,
		});
}

static int32_t
error_diagnostic_store_compare_except_lvl(const void *_a, const void *_b, void *ctx)
{
	const struct error_diagnostic_message *a = _a, *b = _b;
	int32_t v;

	if (a->src_idx != b->src_idx) {
		return (int32_t)a->src_idx - (int32_t)b->src_idx;
	} else if (a->location.off != b->location.off) {
		return (int32_t)a->location.off - (int32_t)b->location.off;
	} else if (a->location.len != b->location.len) {
		return (int32_t)a->location.len - (int32_t)b->location.len;
	} else if ((v = strcmp(a->msg, b->msg)) != 0) {
		return v;
	} else {
		return 0;
	}
}

static int32_t
error_diagnostic_store_compare(const void *_a, const void *_b, void *ctx)
{
	const struct error_diagnostic_message *a = _a, *b = _b;
	int32_t v;

	if ((v = error_diagnostic_store_compare_except_lvl(a, b, ctx)) != 0) {
		return v;
	} else if (a->lvl != b->lvl) {
		return a->lvl > b->lvl ? 1 : -1;
	} else {
		return 0;
	}
}

bool
error_diagnostic_store_replay(struct workspace *wk, enum error_diagnostic_store_replay_opts opts)
{
	struct error_diagnostic_store *diagnostic_store = wk->diagnostic_store;
	diagnostic_store->opts = opts;

	uint32_t i;
	struct error_diagnostic_message *msg;
	struct source *last_src = 0, *cur_src;

	if (!diagnostic_store->messages.len) {
		return false;
	}

	arr_sort(&diagnostic_store->messages, NULL, error_diagnostic_store_compare);

	{
		struct arr filtered;
		arr_init(wk->a, &filtered, 32, struct error_diagnostic_message);
		arr_push(wk->a, &filtered, arr_get(&diagnostic_store->messages, 0));
		struct error_diagnostic_message *prev_msg, tmp;
		for (i = 1; i < diagnostic_store->messages.len; ++i) {
			prev_msg = arr_get(&diagnostic_store->messages, i - 1);
			msg = arr_get(&diagnostic_store->messages, i);

			if (error_diagnostic_store_compare_except_lvl(prev_msg, msg, 0) == 0) {
				continue;
			}

			tmp = *msg;
			arr_push(wk->a, &filtered, &tmp);
		}

		diagnostic_store->messages = filtered;
	}

	if (opts & error_diagnostic_store_replay_prepare_only) {
		return false;
	}

	/* ---------------------------------------------------------------------- */

	wk->diagnostic_store = 0;

	bool ok = true;

	enum error_message_flag flags = 0;
	if (opts & error_diagnostic_store_replay_dont_include_sources) {
		flags |= error_message_flag_no_source;
	}

	struct source src = { 0 }, null_src = {
		.label = "",
	};
	for (i = 0; i < diagnostic_store->messages.len; ++i) {
		msg = arr_get(&diagnostic_store->messages, i);

		if (opts & error_diagnostic_store_replay_werror) {
			msg->lvl = log_error;
		}

		if ((opts & error_diagnostic_store_replay_errors_only) && msg->lvl != log_error) {
			continue;
		}

		if (msg->lvl == log_error) {
			ok = false;
		}

		cur_src = msg->src_idx == UINT32_MAX ? &null_src :
						       arr_get(&wk->vm.src, msg->src_idx);

		if (cur_src != last_src) {
			if (!(opts & error_diagnostic_store_replay_dont_include_sources)) {
				if (last_src) {
					log_plain(msg->lvl, "\n");
				}

				log_plain(msg->lvl, CLR(c_bold, c_red) "%s" CLR(0) "\n", cur_src->label);
			}

			last_src = cur_src;
			src = *cur_src;
		}

		error_message(wk, &src, msg->location, msg->lvl, flags, msg->msg);
	}

	return !ok;
}

MUON_NORETURN void
error_unrecoverable(const char *fmt, ...)
{
	va_list ap;

	LLOG_E("fatal: ");
	va_start(ap, fmt);
	log_printv(log_error, fmt, ap);
	log_plain(log_error, "\n");
	va_end(ap);

	abort();
}

void
get_detailed_source_location(const struct source *src,
	struct source_location loc,
	struct detailed_source_location *dloc,
	enum get_detailed_source_location_flag flags)
{
	*dloc = (struct detailed_source_location){
		.loc = loc,
		.line = 1,
		.col = 1,
	};

	if (!src || loc.off > src->len) {
		return;
	}

	uint32_t i, line = 1, end = loc.off + loc.len;
	for (i = 0; i < src->len; ++i) {
		if (i == loc.off) {
			dloc->col = (i - dloc->start_of_line) + 1;
		} else if (i == end) {
			dloc->end_col = i - dloc->start_of_line;
			return;
		}

		if (src->src[i] == '\n') {
			if (i + 1 == loc.off && loc.len == 0) {
				dloc->end_col = dloc->col = (i - dloc->start_of_line) + 1;
				dloc->line = line;
				return;
			}

			if (i > loc.off && !(flags & get_detailed_source_location_flag_multiline)) {
				dloc->loc.len = ((i - dloc->start_of_line) - dloc->col);
				return;
			}

			++line;

			if (i <= loc.off) {
				dloc->line = line;
			} else {
				dloc->end_line = line;
			}

			dloc->start_of_line = i + 1;
		}
	}
}

static uint32_t
source_line_prefixedv(struct workspace *wk, struct tstr *tstr, const struct source *src, uint32_t tgt_line, const char *prefix_fmt, va_list ap)
{
	uint64_t i, line = 1, start_of_line = 0;
	for (i = 0; i < src->len; ++i) {
		if (src->src[i] == '\n') {
			++line;
			start_of_line = i + 1;
		}

		if (line == tgt_line) {
			break;
		}
	}

	if (i >= src->len) {
		return 0;
	}

	uint32_t ret = 0;
	if (prefix_fmt) {
		char prefix_buf[64] = { 0 };
		vsnprintf(prefix_buf, sizeof(prefix_buf), prefix_fmt, ap);

		for (i = 0; prefix_buf[i]; ++i) {
			if (prefix_buf[i] == '\033') {
				while (prefix_buf[i] != 'm') {
					++i;
				}
				continue;
			}
			++ret;
		}

		tstr_pushs(wk, tstr, prefix_buf);
	}

	for (i = start_of_line; src->src[i] && src->src[i] != '\n'; ++i) {
		if (src->src[i] == '\t') {
			tstr_pushs(wk, tstr, "        ");
		} else {
			tstr_push(wk, tstr, src->src[i]);
		}
	}
	return ret;
}

uint32_t
source_line_prefixed(struct workspace *wk,
	struct tstr *buf,
	const struct source *src,
	uint32_t tgt_line,
	const char *prefix_fmt,
	...)
{
	va_list ap;
	va_start(ap, prefix_fmt);
	uint32_t len = source_line_prefixedv(wk, buf, src, tgt_line, prefix_fmt, ap);
	va_end(ap);
	return len;
}

MUON_ATTR_FORMAT(printf, 5, 6)
static uint32_t
print_source_line_prefixed(struct workspace *wk,
	enum log_level lvl,
	const struct source *src,
	uint32_t tgt_line,
	const char *prefix_fmt,
	...)
{
	TSTR(buf);
	va_list ap;
	va_start(ap, prefix_fmt);
	uint32_t len = source_line_prefixedv(wk, &buf, src, tgt_line, prefix_fmt, ap);
	va_end(ap);
	log_plain(lvl, "%s\n", buf.buf);
	return len;
}

void
source_line_underline(struct workspace *wk,
	struct tstr *tstr,
	const struct source *src,
	struct detailed_source_location *dloc,
	const struct source_line_underline_opts *opts
	)
{
	uint32_t i, line_pre_len = opts->line_pre_len;

	if (opts->multiline_end) {
		line_pre_len -= 2;
	}

	for (i = 0; i < line_pre_len; ++i) {
		tstr_pushs(wk, tstr, " ");
	}

	if (opts->multiline_end) {
		tstr_pushs(wk, tstr, CLR(c_blue) "|_" CLR(0));
	}

	uint32_t col;
	const char *tab, *space;
	if (opts->multiline_end) {
		col = dloc->end_col;
		tab = "________";
		space = "_";
	} else {
		col = dloc->col;
		tab = "        ";
		space = " ";
	}

	tstr_pushs(wk, tstr, CLR(c_blue));
	for (i = 0; i < col; ++i) {
		if (dloc->start_of_line + i < src->len && src->src[dloc->start_of_line + i] == '\t') {
			tstr_pushs(wk, tstr, tab);
		} else {
			tstr_pushs(wk, tstr, i == col - 1 ? "^" : space);
		}
	}

	if (!opts->multiline_end) {
		for (i = 1; i < dloc->loc.len; ++i) {
			tstr_pushs(wk, tstr, "_");
		}
	}
	tstr_pushs(wk, tstr, CLR(0));
}

static void
print_source_line_underline(struct workspace *wk,
	enum log_level lvl,
	const struct source *src,
	struct detailed_source_location *dloc,
	const struct source_line_underline_opts *opts)
{
	TSTR(buf);
	source_line_underline(wk, &buf, src, dloc, opts);
	log_plain(lvl, "%s\n", buf.buf);
}

obj
source_line_underline_segment(struct workspace *wk, obj str, uint32_t start, uint32_t end)
{
	const struct str *s = get_str(wk, str);
	struct source src = {
		.label = "string",
		.src = s->s,
		.len = s->len,
		.type = source_type_unknown,
	};

	struct source_location loc = {
		.off = start,
		.len = end - start,
	};

	struct detailed_source_location dloc;
	get_detailed_source_location(&src, loc, &dloc, 0);

	TSTR(buf);
	source_line_underline(wk, &buf, &src, &dloc, &(struct source_line_underline_opts){ 0 });
	return tstr_into_str(wk, &buf);
}

void
reopen_source(struct arena *a, const struct source *src, struct source *src_reopened)
{
	*src_reopened = *src;
	if (!src->len) {
		switch (src->type) {
		case source_type_unknown: return;
		case source_type_embedded: UNREACHABLE; break;
		case source_type_file:
			if (!fs_read_entire_file(a, src->label, src_reopened)) {
				return;
			}
			break;
		}
	}
}

void
list_line_range(struct workspace *wk, const struct source *src, struct source_location location, uint32_t context)
{
	enum log_level lvl = log_info;

	log_plain(lvl, "-> " CLR(c_green) "%s" CLR(0) "\n", src->label);

	struct source src_reopened;
	reopen_source(wk->a_scratch, src, &src_reopened);

	struct detailed_source_location dloc;
	get_detailed_source_location(&src_reopened, location, &dloc, 0);

	int32_t i;
	for (i = -(int32_t)context; i <= (int32_t)context; ++i) {
		uint32_t line_pre_len;

		line_pre_len = print_source_line_prefixed(
			wk, lvl, &src_reopened, dloc.line + i, "%s%3d | ", i == 0 ? ">" : " ", dloc.line + i);

		if (i == 0) {
			print_source_line_underline(
				wk, lvl, &src_reopened, &dloc, &(struct source_line_underline_opts){ line_pre_len });
		}
	}
}

struct error_diagnostic_message_record {
	struct source_location location;
	enum log_level lvl;
	const struct source *src;
	char msg[BUF_SIZE_1k];
	uint32_t count;
	enum error_message_flag flags;
	bool was_emitted;
};

static struct error_diagnostic_message_record error_message_previously_emitted = { 0 };

void
error_message_flush_coalesced_message(struct workspace *wk)
{
	if (!error_message_previously_emitted.src || error_message_previously_emitted.was_emitted) {
		return;
	}

	char buf[BUF_SIZE_1k + 32] = { 0 };
	const char *msg = error_message_previously_emitted.msg;

	if (error_message_previously_emitted.count > 1) {
		snprintf(buf, sizeof(buf), "%s (%d times)", msg, error_message_previously_emitted.count);
		msg = buf;
	}

	error_message(wk, error_message_previously_emitted.src,
		error_message_previously_emitted.location,
		error_message_previously_emitted.lvl,
		error_message_previously_emitted.flags,
		msg);

	error_message_previously_emitted = (struct error_diagnostic_message_record){0};
}

void
error_message(struct workspace *wk,
	const struct source *src,
	struct source_location location,
	enum log_level lvl,
	enum error_message_flag flags,
	const char *msg)
{
	{
		enum error_message_flag flags_masked = flags & ~error_message_flag_coalesce;

		bool previous_matches = error_message_previously_emitted.lvl == lvl
					&& error_message_previously_emitted.location.off == location.off
					&& error_message_previously_emitted.location.len == location.len
					&& error_message_previously_emitted.flags == flags_masked
					&& error_message_previously_emitted.src == src
					&& strcmp(error_message_previously_emitted.msg, msg) == 0
					;

		if (previous_matches) {
			++error_message_previously_emitted.count;
		} else {
			if (flags & error_message_flag_coalesce) {
				error_message_flush_coalesced_message(wk);
			}

			error_message_previously_emitted = (struct error_diagnostic_message_record){
				.lvl = lvl,
				.location = location,
				.src = src,
				.count = 1,
				.flags = flags_masked,
			};
			snprintf(error_message_previously_emitted.msg,
				sizeof(error_message_previously_emitted.msg),
				"%s",
				msg);
		}

		if (flags & error_message_flag_coalesce) {
			return;
		}

		error_message_previously_emitted.was_emitted = true;
	}

	if (wk->diagnostic_store) {
		if (!src || (src->len == 0 && src->src == 0)) {
			// Skip messages generated for code regions with no
			// sources
			return;
		}

		uint32_t i;
		for (i = 0; i < wk->vm.src.len; ++i) {
			if (src == (struct source *)(arr_get(&wk->vm.src, i))) {
				break;
			}
		}
		assert(i < wk->vm.src.len);

		error_diagnostic_store_push(wk, i, location, lvl, msg);
		return;
	}

	struct source src_reopened = { 0 };
	struct detailed_source_location dloc = { 0 };
	if (src) {
		reopen_source(wk->a_scratch, src, &src_reopened);

		get_detailed_source_location(&src_reopened, location, &dloc, get_detailed_source_location_flag_multiline);

		TSTR(label);
		if (!src_reopened.label) {
			tstr_pushs(wk, &label, "");
		} else if (path_is_subpath(wk, path_cwd(), src_reopened.label)) {
			path_relative_to(wk, &label, path_cwd(), src_reopened.label);
		} else {
			tstr_pushs(wk, &label, src_reopened.label);
		}

		log_plain(lvl, "%s:%d:%d: ", label.buf, dloc.line, dloc.col);
	}

	if (lvl != log_info) {
		log_plain(lvl, "\033[%sm%s\033[0m ", log_level_clr[lvl], log_level_name[lvl]);
	}

	log_plain(lvl, "%s\n", msg);

	if ((flags & error_message_flag_no_source) || !src) {
		return;
	}

	uint32_t line_pre_len = 0;
	if (dloc.end_line) {
		const uint32_t context_to_keep_top = 5, context_to_keep_bottom = 3;
		const uint32_t max_lines_to_print = context_to_keep_top + context_to_keep_bottom + 5;
		uint32_t skip_start = 0, skip_end = 0;
		if (dloc.end_line - dloc.line >= max_lines_to_print) {
			skip_start = dloc.line + context_to_keep_top;
			skip_end = dloc.end_line - context_to_keep_bottom;
		}

		for (uint32_t i = dloc.line; i <= dloc.end_line; ++i) {
			if (skip_start <= i && i < skip_end) {
				if (i == skip_start) {
					log_plain(lvl, CLR(c_blue) "...   |" CLR(0) "\n");
				}
				continue;
			}
			line_pre_len = print_source_line_prefixed(wk,
				lvl,
				&src_reopened,
				i,
				CLR(c_blue) "%3d | %s " CLR(0),
				i,
				i == dloc.line ? "/" : "|");
		}
		print_source_line_underline(
			wk, lvl, &src_reopened, &dloc, &(struct source_line_underline_opts){ line_pre_len, true });
	} else {
		if (!(line_pre_len = print_source_line_prefixed(
			      wk, lvl, &src_reopened, dloc.line, CLR(c_blue) "%3d | " CLR(0), dloc.line))) {
			return;
		}

		print_source_line_underline(
			wk, lvl, &src_reopened, &dloc, &(struct source_line_underline_opts){ line_pre_len, false });
	}
}

void
error_messagev(struct workspace *wk, const struct source *src,
	struct source_location location,
	enum log_level lvl,
	const char *fmt,
	va_list args)
{
	static char buf[BUF_SIZE_4k];
	vsnprintf(buf, BUF_SIZE_4k, fmt, args);
	error_message(wk, src, location, lvl, 0, buf);
}

void
error_messagef(struct workspace *wk, const struct source *src, struct source_location location, enum log_level lvl, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	error_messagev(wk, src, location, lvl, fmt, ap);
	va_end(ap);
}
