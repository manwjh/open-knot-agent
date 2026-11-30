#ifndef XKNOT_K10_WEB_H
#define XKNOT_K10_WEB_H

/* The chat page, served by the board itself.
 *
 * A phone on the same Wi-Fi opens `http://<the address on the panel>/` and gets
 * the page out of the board's flash. There is nothing to install on the host and
 * no program to run beside it: the browser speaks plain HTTP, the board answers,
 * and the conversation is still the frames of `doc/link.md` - this is a reader
 * of that stream, not a second protocol.
 *
 * `init` is called once after the core is up: it hands the core the buffer the
 * page's frames are kept in. `poll` is called from the loop, where the server is
 * started on a station address, stopped when the address is gone, and where a
 * question a person typed is handed to the core - the core's turn state has one
 * task, and that task is the loop. */

void k10_web_init(void);
void k10_web_poll(void);

#endif
