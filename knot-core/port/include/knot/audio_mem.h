/* Buffers the audio path needs for the life of the board.
 *
 * The player's chunk and stream ring and the recorder's preroll, frame and
 * staging block are the largest static arrays the audio path owns. On a board
 * with PSRAM they belong there: internal RAM is what the TLS handshake and the
 * TLS handshake needs, and the audio buffers are touched a frame at a time, not in a
 * critical loop.
 *
 * `knot_audio_mem_alloc` returns a whole block or NULL; there is no partial
 * allocation, because a half-sized ring is a source of quiet truncation rather
 * than a smaller answer. `knot_audio_mem_release` is for the failure path of a
 * prepare, not for the steady state.
 *
 * `knot_audio_stream_samples` is how many samples that stream ring may hold.
 * A board without PSRAM returns `KNOT_PLAY_STREAM`, the size its arena was cut
 * for. A board whose buffers sit in PSRAM returns `KNOT_PLAY_STREAM_PSRAM`,
 * thirty seconds at 24 kHz. The speaker is already playing while that ring
 * is still being filled.
 */
#ifndef KNOT_AUDIO_MEM_H
#define KNOT_AUDIO_MEM_H

#include <stddef.h>

void *knot_audio_mem_alloc(size_t size);
void knot_audio_mem_release(void *p, size_t size);
size_t knot_audio_stream_samples(void);

#endif
