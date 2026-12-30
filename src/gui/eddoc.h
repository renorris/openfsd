/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The file an editor of the sweatbox window has open: opening and saving it,
 * exporting it for TWRTrainer, the server's library and the session, the
 * question about changes that are not saved, and what a crash left. The same
 * for both editors (ui_sbxapt.c, ui_sbxair.c), which say through edd_ops how
 * their documents are read and written.
 *
 * Saving puts it in the server's library. Without a connection, or with "Save as
 * a file", it goes into a file on this computer, always in openfsd's format. A
 * document that came from an .apt or .air keeps no path: its first save as a file
 * asks for a new name beside it, so the original is never written over.
 */
#ifndef OPENFSD_GUI_EDDOC_H
#define OPENFSD_GUI_EDDOC_H

#include "gui/edkit.h"
#include "gui/edsave.h"
#include "gui/sbxwin.h"

typedef struct {
    const char *what;        /* "airport": in names of files and in the command that loads it, the same in every language */
    int kind;                /* V2_SBX_F_*: which of its texts eddoc.c says */
    const char *exts, *ext, *old_ext; /* ".airport.json .apt", ".airport.json", ".apt" */
    int (*write)(void *ud, buf *out);                        /* openfsd's format. 0, -1 */
    int (*old)(void *ud, buf *out, sbx_issues *lost);        /* TWRTrainer's */
    /* Another document. saved: it is on disk as it is. 0 with what was left out
     * or changed in reading it, or -1 with why. */
    int (*load)(void *ud, slice text, const char *path, int saved, sbx_issues *bad, char *why, size_t cap);
    void (*fresh)(void *ud);                                 /* an empty one */
    int (*dirty)(void *ud);
    unsigned long (*rev)(void *ud);
    void (*saved)(void *ud);
    int (*changes)(void *ud);                                /* steps since then, -1 not known */
    const char *(*label)(void *ud, int redo);                /* what undo or redo would do, NULL */
    void (*undo)(void *ud, int redo);
    void (*suggest)(void *ud, char *out, size_t cap);        /* a name for a file of it: "EIDW" */
    int (*send)(void *ud, buf *out);                         /* what the session gets, NULL: as `write` */
    int (*ours)(int id);                                     /* a field of the document (1), or of the window (0) */
    /* What a field is about, as a number that is the same after the document is read again. NULL: it is one. */
    unsigned long (*about_out)(void *ud, int id, unsigned long about);
    unsigned long (*about_in)(void *ud, int id, unsigned long kept); /* 0 it is gone */
    int (*tangled)(void *ud);                                /* 1: too large, as its lines meet in too many places. NULL */
} edd_ops;

enum { EDD_NOTHING = 0, EDD_NEW, EDD_LOAD, EDD_LEFT, EDD_OTHER };

typedef struct {
    sbw *w;
    edk *k;
    const edd_ops *o;
    void *ud;
    char path[FL_PATH];      /* its file on this computer, where saving puts it without a connection. "" none: then it asks */
    char name[FL_NAME];      /* what it is called, "" a new one */
    int open;                /* there is a document (else the tab shows how to begin) */
    eds save;
    /* what waits for the answer about unsaved changes */
    int then;                /* EDD_* */
    void (*other)(void *ud); /* EDD_OTHER */
    char *text;
    size_t ntext;
    char from[FL_PATH], from_name[FL_NAME];
    int asked_save;          /* the dialog open now is for the window's close */
    /* what saving over the file would lose */
    sbx_issues lost;         /* what of it was not read, or changed in reading */
    uint64_t disk;           /* the file as it was read or written last */
    int have_disk;
    int asking, sure;        /* ED_LOST, ED_OTHER: asked about, and answered with yes */
    int home;                /* it is kept in the server's library: opened from there, or saved there last */
    int saving;              /* ... and that is under way: what waits for it goes on after the answer */
    unsigned long up_rev;    /* what of it was sent */
    unsigned doc, up_doc;    /* counts the documents: an answer may come when another one is open */
    /* the server */
    char server[V2_SBX_FILENAME_MAX + 1]; /* its name there, "" as suggested */
    char there[V2_SBX_FILENAME_MAX + 1];  /* the file in the library that is this document, "" none */
    uint64_t there_changed;  /* ... as it is known, 0 not yet */
    size_t there_size, up_size;
    char (*lib)[V2_SBX_FILENAME_MAX + 1]; /* the names in the menu of the library */
    size_t nlib;
    uint32_t up, down, use, rm; /* commands on their way */
    int use_after;           /* the session gets it once it is there */
    char up_name[V2_SBX_FILENAME_MAX + 1], down_name[V2_SBX_FILENAME_MAX + 1];
    char *old_text;          /* an export waiting for its place */
    size_t old_n;
} edd;

void edd_init(edd *d, sbw *w, edk *k, const edd_ops *o, void *ud);
void edd_free(edd *d);       /* when the tab closes */

/* In every frame, between edk_begin and edk_end: transfers and the copy for a
 * crash (busy: not in the middle of a drag); then the shortcuts. */
void edd_poll(edd *d, int busy);
void edd_transfers(edd *d);  /* what is on its way to the server and back: also from sbw_tab.poll */
void edd_keys(edd *d);
double edd_next(const edd *d);
/* File, Undo, Redo and the name at the left of the bar, Save at its right. more:
 * the tab's own entries of the File menu, before the others (ids from 100);
 * edd_picked gives the one chosen, 0 none. Returns where the free part begins
 * and ends. */
struct nk_rect edd_bar(edd *d, struct nk_rect r, const edk_item *more, size_t nmore, float keep);
int edd_picked(edd *d);
/* The rows "On the server" of a panel. id: a field's. */
void edd_server(edd *d, int id);
/* apply() of that field. */
int edd_server_name(edd *d, const char *text, int commit, char *why, size_t cap);
/* A bar about what a crash left, at the top of r: the height it takes, 0 none. */
float edd_offer(edd *d, struct nk_rect r);

/* The window's side (sbw_tab). */
int edd_file(edd *d, const char *path, const char *name, slice text);
int edd_unsaved(edd *d, char *name, size_t cap);
int edd_named(const edd *d, char *name, size_t cap);
int edd_save(edd *d);        /* on the server when there is a connection, else in a file. 0 saved, -1 not, 1 a dialog is open, or the server has yet to answer */
int edd_save_to_close(edd *d); /* the same, but text that no file has, as it was refused, is not left behind: -1 */
int edd_waits(const edd *d); /* unsaved work of the last time is offered in the tab */

/* Do it when nothing would be lost by that: asks first if there are changes. */
void edd_then(edd *d, void (*fn)(void *ud));
void edd_new(edd *d);
/* The document came from somewhere else (X-Plane's data): it has no file yet. */
void edd_made(edd *d);
/* Save it in the server's library and load it into the session: the button for
 * that, in r. */
void edd_use_button(edd *d, struct nk_rect r, const char *label);
/* Files of the library as a menu. */
void edd_library(edd *d, struct nk_rect at);
int edd_has_library(const edd *d);

#endif
