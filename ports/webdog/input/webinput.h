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
 * The user's input as DOM events (OSSys).
 *
 * What the user does with the pointer and the keyboard reaches a page's
 * scripts as browsers deliver it: pointerdown, mousedown, pointerup, mouseup,
 * click, dblclick, contextmenu, pointermove, mousemove, and pointerover,
 * pointerout, pointerenter, pointerleave and their mouse forms as the pointer
 * goes from element to element, with where it is (clientX, pageX...), the
 * buttons and the modifier keys; keydown, keypress and keyup at the element
 * with the keyboard, with key, code, the modifiers, repeat and the old
 * keyCode, charCode and which; input as the user changes a text field, a
 * check box, a radio button or a menu, change when such a change is done
 * with (the field left, Return, the box ticked, the menu chosen), and focus,
 * blur, focusin and focusout as text fields take and lose the keyboard.
 *
 * The events go through libdom as plain events; what they carry is kept here
 * while each is dispatched, for the scripts' side to read
 * (html_input_current), which makes them MouseEvent, KeyboardEvent... A
 * click, a keydown or a keypress whose default a script prevented does not
 * do what it would have done (follow a link, submit a form, tick a box, type
 * a character).
 *
 * The front end says which key it is (its code, as the DOM names keys) and
 * which modifiers are held, and when keys are let go.
 */

#ifndef NETSURF_HTML_WEBINPUT_H
#define NETSURF_HTML_WEBINPUT_H

#include <stdbool.h>
#include <stdint.h>
#include "netsurf/mouse.h"

struct html_content;
struct browser_window;
struct dom_node;
struct form_control;
struct form;

/** Modifier keys, as html_input_front_key gives them. */
#define HTML_INPUT_SHIFT 1
#define HTML_INPUT_CTRL 2
#define HTML_INPUT_ALT 4
#define HTML_INPUT_META 8

/** What the event being dispatched carries. */
struct html_input_details {
	const char *type;	/**< the event's type */
	int kind;		/**< 1 mouse (and pointer), 2 key, 3 input, 4 focus */
	int client_x, client_y;	/**< where, in the window */
	int page_x, page_y;	/**< where, in the document */
	int button, buttons, detail;
	unsigned mods;		/**< HTML_INPUT_* */
	struct dom_node *related; /**< relatedTarget, or NULL */
	const char *key, *code;
	int location;
	bool repeat;
	uint32_t key_code, char_code;
	const char *input_type, *data;
	int delta_x, delta_y;	/**< a wheel's, in pixels */
};

/** The details of the innermost event being dispatched, or NULL. */
const struct html_input_details *html_input_current(void);

/**
 * The pointer moved, or a button went down or up (html_mouse_action, before
 * NetSurf acts on it): pointer and mouse events but click.
 *
 * \return false for a drag beginning from a button press whose default a
 *         script prevented: NetSurf then begins no drag of its own
 */
bool html_input_mouse(struct html_content *html, browser_mouse_state mouse,
		int x, int y);

/**
 * The pointer moved while NetSurf moves the page of bw with it (a drag that
 * began off any text; desktop/browser_window.c), where html_mouse_action is
 * not reached: scripts hear the moves all the same.
 */
void html_input_track(struct browser_window *bw, browser_mouse_state mouse,
		int x, int y);

/**
 * A click, at node (NetSurf's): click (and dblclick), or contextmenu for the
 * second button.
 *
 * \return false if a script prevented its default
 */
bool html_input_click(struct html_content *html, browser_mouse_state mouse,
		int x, int y, struct dom_node *node);

/**
 * The link the click just heard is to follow (its default not prevented):
 * the nearest one that holds the element the click went to, with the address
 * and target it has now, whatever its listeners changed of the page.
 *
 * \param url  the address, a reference, or NULL
 * \param target  its target attribute, malloc'd, or NULL
 * \param node  the link, a reference, or NULL
 * \return false if it is not known where the click went (no scripts, the
 *         keyboard's click, a frame's): what is under the pointer says then
 */
bool html_input_click_link(struct html_content *html, struct nsurl **url,
		char **target, struct dom_node **node);

/** A radio button is about to be checked by a click: the one its group has checked now is kept, to be put back
 * if the click's default is prevented. */
void html_input_radio_before(struct form_control *control);

/** A check box or radio button was ticked by a click (before the click event). */
void html_input_toggled(struct form_control *control);

/** The click event has been dispatched (prevented or not): the toggle's input and change, or its undoing. */
void html_input_click_done(struct html_content *html, bool prevented);

/**
 * A key press (html_keypress): keydown, and keypress for a character.
 *
 * \return false if a script prevented its default
 */
bool html_input_key_down(struct html_content *html, uint32_t key);

/** A key's default action is being done (true) or is done (false). */
void html_input_typing(bool doing, uint32_t key);

/** A text field's text was changed (by the user if html_input_typing says so). */
void html_input_text_changed(struct html_content *html, struct form_control *control);

/** A menu's choice was made, or a text field's change is done with (Return): input and change. */
void html_input_form_changed(struct html_content *html, struct form_control *control, bool input);

/** The keyboard moved between text fields (html_set_focus): change; the element with focus follows
 * (html/webstate.c), and blur, focusout, focus, focusin come from it. */
void html_input_focus(struct html_content *html, struct form_control *from, struct form_control *to);

/** Focus moved from one element to another (either may be NULL): blur, focusout, focus, focusin. */
void html_input_focus_moved(struct html_content *html, struct dom_node *from, struct dom_node *to);

/**
 * The user submits a form (a submit button clicked, Return in a field): unless the form has novalidate or the
 * button formnovalidate, an invalid event at each control in it that fails its constraints (html_state_validity),
 * focus to the first, and no submission if one does; then the submit event (a SubmitEvent, its submitter the button).
 *
 * 
eturn whether the form is to be submitted
 */
bool html_input_submit(struct html_content *html, struct form *form, struct form_control *submitter);

/** The user resets a form (a reset button clicked): its reset event, then, unless a script prevented it, each
 * control whose form owner it is put back as it was (html_state_form_reset). */
void html_input_reset(struct html_content *html, struct form *form);

/** Whether Shift is held, as the front end last said. */
bool html_input_shift(void);

/**
 * The front end: the wheel turned over the page at x, y (the root window's, in its pixels with its scroll), to
 * scroll it by dx, dy: a wheel event, at the element there, or over a frame at the element under it in the frame's
 * own document.
 *
 * \return false if a script prevented its default (the page is not scrolled then)
 */
bool html_input_wheel(struct browser_window *root, int x, int y, int dx, int dy);

/** The front end: a key went down or up (code as the DOM names it), and the modifiers held now. */
void html_input_front_key(struct browser_window *root, bool down, const char *code, unsigned mods);

/** The element with the keyboard in a document, or NULL (not a reference). */
struct dom_node *html_input_focused(struct html_content *html);

/** The box tree is being built again (html_rebuild): the text field with the keyboard, and where its caret is, are noted. */
void html_input_rebuild_start(struct html_content *html);

/** It was built (and laid out), or not: the field noted has the keyboard again, its caret where it was. */
void html_input_rebuild_done(struct html_content *html, bool success);

/** The document is going. */
void html_input_destroy(struct html_content *html);

#endif
