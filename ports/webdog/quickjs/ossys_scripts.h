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
 * What html/script.c asks of the QuickJS-ng back end (ossys_native.c): module scripts and import
 * maps, and document.currentScript.
 */

#ifndef OSSYS_SCRIPTS_H
#define OSSYS_SCRIPTS_H

#include <stdbool.h>
#include <stddef.h>
/* Module scripts (html/script.c). A graph is the module and all it imports; ready is called (once,
 * later, never from within the call) when it has been fetched whole, or could not be. */
struct html_content;
struct dom_node;
struct jsthread;
enum { OSSYS_MODULE_WAITING, OSSYS_MODULE_READY, OSSYS_MODULE_FAILED };
/* Starts loading an external module (url) or an inline one (src): the graph's number, or 0. */
int ossys_module_script(struct html_content *c, const char *url, const char *src, size_t len,
			void (*ready)(struct html_content *c));
int ossys_module_state(struct html_content *c, int id);
/* Runs a complete graph; OSSYS_MODULE_FAILED if it could not be fetched (the element's error). */
int ossys_module_run(struct html_content *c, int id, struct jsthread *thread);
void ossys_module_forget(struct html_content *c, int id);
/* An import map (<script type="importmap">). */
void ossys_module_importmap(struct html_content *c, const char *json, size_t len);
/* Says which classic script is running (document.currentScript; NULL for none): the one before. */
struct dom_node *ossys_native_current_script(struct html_content *c, struct dom_node *node);
/* Custom elements (html/dom_event.c): a node was put into the tree (kind 0), is about to be taken out
 * of it (1), or an attribute of it changed (2, with the mutation event). */
struct dom_event;
void ossys_native_elements_changed(struct html_content *c, struct dom_node *node, int kind, struct dom_event *evt);
/* CSS transitions and animations (html/anim.c): an event of theirs at an element (transitionend,
 * animationstart, ...: the property's or the animation's name, and the seconds it had run). */
void ossys_native_anim_event(struct html_content *c, struct dom_node *node, const char *type,
			     const char *name, double elapsed);
/* The page's media changed (its (prefers-reduced-motion), html.c): matchMedia's lists hear it. */
void ossys_native_media_changed(struct html_content *c);
/* A label's labelled control activated (html/webstate.c): a text field focused, anything else clicked, as its
 * click() does (its click event, and input and change after a check box's or radio button's); false if the page has
 * no scripts to do it. */
bool ossys_native_activate(struct html_content *c, struct dom_node *node);
/* The user's activation of a page (a click, a key): a frame of another origin may then navigate the top window for a
 * while (n_navigate_window). */
void ossys_native_user_activation(struct html_content *c);
/* Whether the user has ever acted on a page (a click, a key), or on a page of its origin above it (html/media.c: media
 * with sound may then start without being asked for by the user just then). */
bool ossys_native_user_acted(struct html_content *c);
/* An event of a MediaSource's own (html/mse.c: sourceopen, sourceclose): its script object, known by its number, is
 * told, if the page has made one. */
void ossys_native_source_event(struct html_content *c, int id, const char *name);

#endif
