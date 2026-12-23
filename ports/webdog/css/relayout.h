/*
 * Copyright 2026 The OSSys authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * Laying a page out again after a change (OSSys), and what the layouts cost.
 *
 * WEBDOG_LAYOUT in the environment (read once) turns on the debugging aids:
 * "times" logs what each layout a script forced cost, part by part; "check"
 * follows every layout that kept anything of the last with one made from the
 * same boxes keeping nothing, and logs the first box whose place or size
 * differs ("check,more": every one); "nokeep" keeps nothing, to compare
 * times with. Off, they cost a flag test.
 */

#ifndef NETSURF_HTML_RELAYOUT_H
#define NETSURF_HTML_RELAYOUT_H

#include <stdbool.h>
#include <stddef.h>

struct html_content;
struct box;

/**
 * What the last layout was given and made of a box (in each box, as rl):
 * what it depended on, to tell whether anything under a box changed since;
 * and for an inline container, the width it was laid out at and what that
 * made, for it to be kept as it is when nothing under it changed.
 */
struct box_relayout {
	const void *style;	/**< its style */
	const void *object;	/**< its object, and the object's size */
	int objw, objh;
	const char *text;	/**< its text */
	size_t length;
	int min_width, max_width;
	unsigned children;	/**< the boxes in it (and its list marker) */
	unsigned epoch;		/**< when it was noted (0: never) */
	unsigned short flags;
	unsigned char type;
	unsigned char state;	/**< RELAYOUT_* below */
	unsigned kept;		/**< the layout that kept it (layout_gen) */
	const void *pstyle;	/**< an inline container: its parent's style */
	int in_width;		/**< the width it was given */
	int out_width, out_height;	/**< what it came to */
	unsigned made;		/**< where what is in it came to, hashed */
	bool steady;		/**< laid out twice running the same */
};
/** Nothing under the box changed since it was noted. */
#define RELAYOUT_CLEAN 1u
/** What is under it is laid out by more than its container (floats, positioned
 * boxes, form controls, frames): never kept. */
#define RELAYOUT_HAZARD 2u

/** Before a page is laid out (after the boxes' widths from their contents are
 * worked out): what can be kept is found. */
void html_relayout_begin(struct html_content *c, int width, int height);

/** Whether an inline container can be kept as it is, laid out at the width it
 * has now in the block formatting context cont: if so, it is given its size
 * from the last layout. */
bool html_relayout_keep(struct html_content *c, struct box *ic,
		const struct box *cont);

/** An inline container was laid out at width. */
void html_relayout_made(struct box *ic, int width);

/** After a page is laid out: what each box depended on is noted (and with
 * WEBDOG_LAYOUT=check, a layout that kept anything is made again from
 * scratch and compared). */
void html_relayout_end(struct html_content *c, int width, int height);

/** Nothing of the last layout is to be kept in the next. */
void html_relayout_forget(struct html_content *c);

/** The debugging aids turned on (RELAYOUT_TIMES, RELAYOUT_CHECK). */
extern unsigned html_relayout_debug;
#define RELAYOUT_TIMES 1u
#define RELAYOUT_CHECK 2u
#define RELAYOUT_MORE 4u	/**< (with check: every box that differs) */
#define RELAYOUT_NOKEEP 8u	/**< nothing kept (to compare times) */

/** What the time of a layout is spent on. */
enum relayout_part {
	RELAYOUT_PARTS,		/**< building parts of the box tree again */
	RELAYOUT_WHOLE,		/**< building the whole box tree again */
	RELAYOUT_SELECT,	/**< selecting styles (within the two above) */
	RELAYOUT_LAYOUT,	/**< laying the page out */
	RELAYOUT_TEXT,		/**< measuring text (within the above) */
	RELAYOUT_CQ,		/**< container queries after layout */
	RELAYOUT_NORMALISE,	/**< the whole tree normalised */
	RELAYOUT_DONE,		/**< the whole tree put in place */
	RELAYOUT_ANIM,		/**< transitions found (within the above) */
	RELAYOUT_FREE,		/**< the old tree let go (within the above) */
	RELAYOUT_IFRAMES,	/**< iframes carried over (within the above) */
	RELAYOUT_REFORMAT,	/**< laid out and told (within the above) */
	RELAYOUT_INPUT,		/**< text fields found again (within the above) */
	RELAYOUT_PROVISIONAL,	/**< a provisional tree laid out */
	RELAYOUT_KEPT,		/**< elements' styles kept (html/keep.c) */
	RELAYOUT_KEEP_DIFFER,	/**< with WEBDOG_STYLE=check, kept ones that
				 * differ from those selected anew */
	RELAYOUT_SVG,		/**< inline SVGs written out, their elements
				 * selected (html/svgstyle.c; within parts,
				 * whole or given in place) */
	RELAYOUT_SVG_REPLACE,	/**< their pictures asked for (the same) */
	RELAYOUT_SVG_KEPT,	/**< their pictures kept, not written again */
	RELAYOUT_N
};

/** A statement, timed as part of a layout when RELAYOUT_TIMES is on. */
#define RELAYOUT_TIMED(part, stmt) do { \
	if (html_relayout_debug & RELAYOUT_TIMES) { \
		double relayout_t0_ = html_relayout_clock(); \
		stmt; \
		html_relayout_spent(part, html_relayout_clock() - relayout_t0_); \
	} else { \
		stmt; \
	} \
} while (0)

/** Reads the environment, once. */
void html_relayout_debug_init(void);

/** Now, in milliseconds (fractions kept). */
double html_relayout_clock(void);

/** Time spent on a part, when RELAYOUT_TIMES is on. */
void html_relayout_spent(enum relayout_part part, double ms);

/** Why the whole tree is built again (a constant string), when it is. */
void html_relayout_why(const char *why);

/** The font functions a layout is to use: f, or timed ones over f. */
struct gui_layout_table;
const struct gui_layout_table *html_relayout_font_func(
		const struct gui_layout_table *f);

/** A change noted (logged with RELAYOUT_TIMES). */
struct dom_node;
struct dom_event;
void html_relayout_changed(struct html_content *c, struct dom_node *node,
		struct dom_event *evt, const char *how);

/** A layout a script forced begins and ends: what it cost is logged. */
void html_relayout_forced_begin(struct html_content *c);
void html_relayout_forced_end(struct html_content *c, double ms,
		const char *who);

#endif
