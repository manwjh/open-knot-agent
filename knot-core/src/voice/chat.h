#ifndef KNOT_VOICE_CHAT_H
#define KNOT_VOICE_CHAT_H

#include <stdbool.h>

/* The chat key's state: a voice conversation, as opposed to a board that happens
 * to have a microphone.
 *
 * The microphone's switch and `asr.on` are policy: set on the cable, stored, and
 * meant to outlive a boot. A key press is the other kind of fact - a person
 * standing at the board says "talk to me", and a moment later "stop" - so this
 * module is that state and nothing else: one flag, set by the key, read by the
 * transcription, which joins the recognized sentences into one question.
 *
 * On is refused when the board cannot listen: no microphone, or no volume to
 * write the take to. A refused press leaves the flag where it was and the log
 * says why, because a key that does nothing is the one fault a person cannot
 * read off the panel.
 *
 * Off without a confirm cancels the round and closes the microphone. The A
 * key instead uses `knot_chat_confirm`: it closes capture, lets the current
 * recognition finish, and submits the joined text. The answer being spoken is
 * not stopped: a person who asked a question is owed it, and the chat key
 * governs the input.
 *
 * The state is not a setting. This board is in a conversation until it is told
 * otherwise or loses power; a reboot is not a reason to start talking to
 * somebody who may not be there. */

bool knot_chat_on(void);

/* Turn it on, or cancel it off. True when the board is in that state
 * afterwards - so a refused `on` reads false, and `off` always reads true. */
bool knot_chat_set(bool on);

/* Stop listening and confirm this round's joined words as the next question. */
bool knot_chat_confirm(void);

/* One press: off becomes on, on becomes a confirmation. The state afterwards. */
bool knot_chat_toggle(void);

#endif /* KNOT_VOICE_CHAT_H */
