#ifndef KNOT_HOST_H
#define KNOT_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/settings.h"

/* Capture mode keeps the bytes instead of writing them, for tests.
 * `make check` sets `KNOT_IO_QUIET=1` so wire frames never reach stdout; a suite
 * that asserts on frames turns capture on and reads `knot_host_io_captured`. */
void knot_host_io_capture(bool on);
const char *knot_host_io_captured(size_t *len);
void knot_host_io_clear(void);

/* Make the fake refuse every turn for this reason, as a board whose handshake
 * buffers could not be built does. NULL lets turns run again. Host only: the
 * board's answer to this question comes from the heap it did or did not have at
 * boot, and nothing on the board can be talked into having it. */
void knot_host_net_block(const char *why);

/* The body of the last POST, as far as the fake kept it, for a suite that is
 * checking the request framing rather than the answer. A later request replaces
 * it; `clear` makes "nothing was sent" distinguishable from "the same body was
 * sent again". */
const char *knot_host_net_body(size_t *len);
void knot_host_net_body_clear(void);

/* A channel of the caller's own, scripted: `lines` are handed back one per
 * `knot_net_read`, already CRLF-terminated by the suite, in the order the
 * protocol expects them. Everything the client writes is kept whole, because
 * the assertion is about what went on the wire - the order of the commands, the
 * base64 of a credential, and the dot a body line must not start with. The
 * array is the suite's and outlives the script; a later script replaces it. */
void knot_host_net_script(const char *const *lines, int count);

/* What the client wrote since the script was set. */
const char *knot_host_net_written(size_t *len);

/* Forget the loaded fixture so the next request reads `KNOT_FIXTURE` again. */
void knot_host_net_reload(void);
void knot_host_net_step(size_t bytes);
void knot_host_net_content_type(const char *type);

/* The host's /v1/tools/asr socket. It answers `session.created`, counts binary
 * PCM, and answers `finish_audio` with `done` and `finish`. */
void knot_host_ws_reply(const char *text);

/* One event the fake sends on its own. The queue holds a few, so a suite can
 * stack a delta and a completion and then pump. */
void knot_host_ws_event(const char *json);

/* One binary frame, header-free PCM, queued behind whatever is already waiting. */
void knot_host_ws_binary(const uint8_t *data, size_t len);
const char *knot_host_ws_url(void);
const char *knot_host_ws_sent(size_t *len);
size_t knot_host_ws_audio(void);
const char *knot_host_ws_format(void);
const uint8_t *knot_host_ws_audio_head(size_t *n);


unsigned knot_host_ws_opens(void);
unsigned knot_host_ws_commits(void);
void knot_host_ws_clear(void);

/* Whether the fake board has an address. On by default, because a suite that
 * says nothing is testing a turn rather than a network; a suite that turns it
 * off is testing the refusal a board with nowhere to send gives. */
void knot_host_net_linked(bool linked);

/* Where the host's file table is rooted. A path is a name in that table, not a
 * file on disk, so the prefix only keeps one suite's names apart from another's. */
void knot_host_set_root(const char *root);

/* The camera a board has and the host does not. Off by default, so the demo and
 * the banks that predate it see the table they were written against; a suite
 * that turns it on gets a fixed fake frame, which is enough to check the
 * request a look builds. `captures` counts the frames the fake accepted. */
void knot_host_camera_attach(bool on);
unsigned knot_host_camera_captures(void);

/* Back to a volume nobody has written a named file to: a factory-fresh
 * partition, as opposed to a reboot, which keeps what the last write left. */
void knot_host_files_erase(void);

/* A panel that exists only in RAM: off by default, because a board with no
 * screen is what the firmware must survive. */
void knot_host_display_attach(bool on);

/* The USB drive a board may have and the host does not. Off by default, so the
 * USB card stays on its "waiting" state; a suite turns the two facts on to draw
 * the connected and ejecting cards. `mounted` is the host having enumerated the
 * drive, `ejecting` the A/B press that asked to leave. */
void knot_host_usb_attach(bool mounted, bool ejecting);

/* The microphone and the speaker a board may have and the host does not: off by
 * default, for the reason the panel and the camera are - a build with neither
 * device is a build this firmware must survive, and the banks that predate these
 * backends are written against exactly that.
 *
 * A suite that arms the microphone fills it a frame at a time and pumps the
 * recorder itself; a feed that runs dry is a quiet room, not a failed port, so
 * `knot_mic_read` answers nothing rather than an error. A suite that arms the
 * speaker gets a device that accepts everything and counts what it took. */
void knot_host_mic_attach(bool on);
bool knot_host_mic_feed(const int16_t *pcm, size_t samples);
size_t knot_host_mic_left(void);
void knot_host_speaker_attach(bool on);
size_t knot_host_speaker_taken(void);

/* The first samples the speaker accepted since it was armed, up to 16. */
size_t knot_host_speaker_pcm(int16_t *out, size_t cap);

/* The card a board may have and the host does not: on by default, because the
 * host's file table is always there and most suites are not about a medium.
 * A suite that turns it off gets the answers a board with an empty slot gives. */
void knot_host_card_attach(bool on);

/* The host's clock: the machine's own, until a suite pins an hour it can read
 * back, or asks for the board before SNTP - a clock with no fix at all. */
void knot_host_clock_set(int64_t epoch);
void knot_host_clock_none(bool on);
void knot_host_clock_skip(uint32_t ms);
void knot_host_clock_advance(uint32_t ms);

/* A key-value medium in RAM, standing in for NVS. `used` and `holds` are there
 * for the assertions a suite makes about what did and did not reach the medium. */
const knot_kv_t *knot_host_kv(void);
void   knot_host_kv_reset(void);
bool   knot_host_kv_holds(const char *key);

#endif
