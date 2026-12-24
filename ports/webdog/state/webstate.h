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
 * Element state in the style system (OSSys).
 *
 * The states an element is in that change under the user and scripts, kept
 * per document and told to libcss through the selection callbacks
 * (css/select.c): hover (the element under the pointer and its ancestors in
 * the flat tree, through shadow hosts and slots), active (while the select
 * button is held on it, and its ancestors), focus (the element with the
 * keyboard: a text field NetSurf gave the caret to, or a link, button or
 * element with tabindex given it by a click, Tab and Shift-Tab, or a
 * script's focus()), focus-within (its ancestors), focus-visible (focus
 * given by the keyboard or a script, or a text field's), target (the
 * element the address's fragment names), and a dialog shown modally and an
 * open popover. The form states (:checked, :disabled, :enabled,
 * :placeholder-shown, :indeterminate, :required, :optional, :read-only,
 * :read-write) are read from the DOM as they are asked for; they are told
 * here when they change in ways the DOM's mutation events do not say (a box
 * ticked, a field typed in, a property set by a script).
 *
 * A change of state is a change at an element as a change of its class is
 * (html/restyle.c), but only where it can matter: libcss says, for the
 * document's style sheets, which states its selectors test and what the
 * compounds that test them name (css_stylesheet_state_dependencies), so
 * that the pointer going into or out of an element no rule could apply to
 * does nothing at all; and a part whose new styles differ from the old only
 * in what is painted is given them in place and drawn again, not built and
 * laid out again.
 *
 * Also here: the user agent's rules for what state shows ([hidden],
 * details and summary, dialog, popover), details opened by a click on its
 * summary, popovers shown and hidden by their buttons (popovertarget) and
 * light dismiss, Escape closing a modal dialog or a popover.
 */

#ifndef NETSURF_HTML_WEBSTATE_H
#define NETSURF_HTML_WEBSTATE_H

#include <stdbool.h>
#include <stdint.h>
#include <libcss/libcss.h>

struct html_content;
struct dom_node;
struct box;

/* (Selection callbacks: css/select.c.) */
bool html_state_is_hover(struct dom_node *n);
bool html_state_is_active(struct dom_node *n);
bool html_state_is_focus(struct dom_node *n);
bool html_state_is_target(struct dom_node *n);
bool html_state_is_checked(struct dom_node *n);
bool html_state_is_enabled(struct dom_node *n);
bool html_state_is_disabled(struct dom_node *n);
/** The other states, by pseudo-class name (libcss's node_has_state). */
css_error html_state_node_has(void *pw, void *node, lwc_string *name,
		bool *match);

/** The user agent's rules for state (a sheet of the user agent's origin), or NULL. */
css_stylesheet *html_state_sheet(void);

/**
 * The pointer is over an element (NULL: none, it left the window): the
 * hover state follows. With press, the select button went down there
 * (active, focus, light dismiss); with release, it went up.
 */
void html_state_pointer(struct html_content *c, struct dom_node *at,
		bool press, bool release);

/** A click at an element whose default was not prevented: summary, popovertarget. */
void html_state_clicked(struct html_content *c, struct dom_node *at);

/** The keyboard moved between text fields (html_set_focus): to is NULL when none has it. */
void html_state_field_focus(struct html_content *c, struct dom_node *to);

/** Gives an element focus (NULL: none), as a script's focus() or blur(); visible as by the keyboard. */
void html_state_focus(struct html_content *c, struct dom_node *n, bool visible);

/** The element with focus, or NULL (not a reference). */
struct dom_node *html_state_focused(struct html_content *c);

/** The element the address's fragment names (or NULL) is the target. */
void html_state_target(struct html_content *c, struct dom_node *n);

/** A state read from the DOM changed at an element (CSS_STATE_CHECKED...).
 * (With CSS_STATE_VALID, the form and fieldsets it is in are told too.) */
void html_state_changed(struct html_content *c, struct dom_node *n, uint32_t states);

/** A dialog shown modally (or no longer), a popover opened (or closed): their states. */
void html_state_set_modal(struct html_content *c, struct dom_node *n, bool on);
void html_state_set_popover(struct html_content *c, struct dom_node *n, bool on);
/** A checkbox's indeterminate (a script's). */
void html_state_set_indeterminate(struct html_content *c, struct dom_node *n, bool on);
/**
 * The top layer (modal dialogs and open popovers, in the order they came
 * into it): its elements (not references) and whether each is a modal
 * dialog, at most most; how many.
 */
unsigned html_state_top_layer(const struct html_content *c,
		struct dom_node **out, bool *modal, unsigned most);
/** Whether an element is an open popover / a modal dialog / indeterminate. */
bool html_state_flag(struct dom_node *n, unsigned which);
#define HTML_STATE_POPOVER 1
#define HTML_STATE_MODAL 2
#define HTML_STATE_INDETERMINATE 4
#define HTML_STATE_CUSTOM_ERROR 8
#define HTML_STATE_USER_EDIT 16	/* its value last changed by the user's typing */

/**
 * A text control's value was changed: by the user's typing (user) or by a
 * script, which tooLong and tooShort go by (only a value the user typed
 * can fail them). Kept only for a control with maxlength or minlength.
 */
void html_state_value_edited(struct html_content *c, struct dom_node *n, bool user);

/**
 * A script set a control's value (its own, not the value attribute, which
 * the field followed by itself): its field shows it.
 */
void html_state_value_set(struct html_content *c, struct dom_node *n);

/**
 * An input's checkedness was set (by a script, a form's reset, the user, or
 * its checked attribute while it followed that): it (self) and a radio
 * button's group, which setting it may have changed, told: their gadgets
 * and :checked.
 */
void html_state_checked(struct html_content *c, struct dom_node *n, bool self);

/**
 * An option's selectedness (or a select's, by its value or selectedIndex)
 * was set: the select's gadget shows its options as they are, and each
 * option's :checked (and the select's :valid, :invalid) are told. n is the
 * option or the select.
 */
void html_state_options_changed(struct html_content *c, struct dom_node *n);

/**
 * A script set an option's selected (n the option) or a select's
 * selectedIndex or value (n the select): an option unselected asks for the
 * select's reset of its selectedness (a select showing one selects its
 * first option again); selectedIndex -1 or a value no option has leaves
 * none selected, and its box, built again, shows none. Then as
 * html_state_options_changed.
 */
void html_state_select_set(struct html_content *c, struct dom_node *n);

/** Whether a script left a select with no option selected (box_special.c). */
bool html_state_select_none_chosen(struct dom_node *sel);

/**
 * libdom's state listener (html.c): an input's checkedness or an option's
 * selectedness changed, by whatever means (its group's other radio buttons
 * unchecked, a select's other options unselected, a node put in): its gadget
 * and :checked follow.
 */
void html_state_dom_changed(void *pw, struct dom_node *n);

/** A select's options' selectedness put back as a form's reset does. */
void html_state_select_reset(struct html_content *c, struct dom_node *n);

/**
 * A form's reset (form.reset(), a reset button), its reset event heard and
 * not prevented: each control whose form owner it is put back as it was.
 */
void html_state_form_reset(struct html_content *c, struct dom_node *form);

/** A form control's custom validity message set (or cleared) by a script. */
void html_state_set_custom_error(struct html_content *c, struct dom_node *n, bool on);

/**
 * An element's validity, as the constraints of HTML's forms have it: the
 * HTML_VALID_ bits of what it fails (0: valid), or HTML_VALID_BARRED if it
 * is not checked at all (disabled, read-only, a hidden field, not a form
 * control...). A form or fieldset is invalid if a control in it is.
 */
unsigned html_state_validity(struct dom_node *n);
#define HTML_VALID_MISSING 1	/* required and empty */
#define HTML_VALID_TYPE 2	/* not an e-mail address, not a URL */
#define HTML_VALID_PATTERN 4	/* not matched by its pattern */
#define HTML_VALID_UNDER 8	/* under its min */
#define HTML_VALID_OVER 16	/* over its max */
#define HTML_VALID_CUSTOM 32	/* setCustomValidity */
#define HTML_VALID_LONG 64	/* longer than its maxlength, as the user typed it */
#define HTML_VALID_SHORT 128	/* shorter than its minlength, as the user typed it */
#define HTML_VALID_STEP 512	/* not on its step */
#define HTML_VALID_BARRED 0x100

/**
 * A key the page's scripts did not prevent: Tab and Shift-Tab move focus,
 * Return (and Space on a button) activates what has it, Escape closes a
 * modal dialog or a popover. True if it was used.
 */
bool html_state_key(struct html_content *c, uint32_t key, bool shift);

/** A dialog closes (open taken away, no longer modal; close). */
void html_state_dialog_close(struct html_content *c, struct dom_node *n);

/** Whether an element matches a state's pseudo-class, by its name (for scripts' matches()). */
bool html_state_matches(struct dom_node *n, const char *name);

/** Whether a click being made is the keyboard's (the pointer did not move). */
bool html_state_synthetic(void);

/** The document is going. */
void html_state_destroy(struct html_content *c);

#endif
