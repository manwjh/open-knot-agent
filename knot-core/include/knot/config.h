#ifndef KNOT_CONFIG_H
#define KNOT_CONFIG_H

/* The compile-time shape of the agent: every number a build fixes, in one place.
 *
 * A parameter of this system belongs to exactly one of five groups, and the
 * group decides who may change it and what changing it costs:
 *
 *   provisioned  written over the cable at runtime; lives in the settings table
 *   diagnostics  read off the board; never written
 *   shape        THIS FILE: changing one changes .bss or flash, so it is a
 *                rebuild and a memory decision before it is a tuning decision
 *   platform     a fact of the board (baud rate, SPI clock); lives with its driver
 *   contract     bytes two ends must agree on (frames, records); lives with the
 *                format that writes them
 *
 * Keeping the shape apart from the other four is the point of this file. A
 * constant here is a byte count first: the page cache is four kilobytes
 * whatever else is true, and the window index is a sixteenth of the prompt
 * ceiling, so raising that ceiling raises this file's cost before it raises what
 * the model can hold.
 *
 * Three constraints put every number here in the first place. About 64 KB of
 * usable DRAM and no PSRAM: nothing may grow with the prompt, the history or a
 * tool's answer, so all three stream. A turn may be interrupted at any instant:
 * flash arrives in checksummed records and a boot truncates at the first bad
 * one, so a cut costs the turn in flight and nothing else. And a board on a desk
 * has no shell: the cable is the whole interface for provisioning, diagnostics
 * and questions, which is why the link protocol is core rather than a debugging
 * aid.
 */

/* ---- 0. The environment: what the board says about itself ---- */

/* The fixed preface of every system message: the body, the paths on the volume,
 * how the journal behaves, when a tool is worth a round trip, and how a turn
 * ends. It is firmware text: it travels with the build, so every board carries it
 * on its volume, and it is identical between turns, so the endpoint caches it as
 * a prefix.
 *
 * The cap exists because these bytes are the frame of the prompt: they are charged
 * before the window is sized, so a longer preface shortens history. The frame, the
 * question, one round of tool results and the HTTP envelope are charged before the
 * window, and an assembly that cannot hold them is refused rather than sent - a
 * request over the setting is not a longer conversation, it is the setting not
 * being kept. Checked
 * against the literal it is compiled from, so a longer edit fails the build at
 * compile time.
 *
 * Four pages, not eight: the shipped block is 3.8 KB, and the floor below is
 * what pays for it. Every byte this cap inflates past the block's true size is a
 * byte the tool table cannot have at a fixed floor, which is what a wider table
 * ends up charging to the window instead. */
#define KNOT_ENV_MAX 4096u

/* ---- 1. The window: how much conversation one prompt may carry ---- */

/* The prompt's byte budget. Below the floor the frame does not fit and the
 * prompt would be cut mid-value; above the ceiling the request outgrows what the
 * model is asked to hold, and every byte past it buys nothing but time on the
 * cable. `0` in the config takes the measured default below.
 *
 * The floor is the frame at its widest: the environment block, the tool table,
 * the policy files, one full question and the memory's seed share (one eighth of
 * the budget) are all charged before the window is sized, so a floor below their
 * sum leaves a budget of zero and folds every turn as it is written. The static
 * assert below is what keeps the number and the frame from drifting apart again.
 *
 * The ceiling is bounded by RAM before it is bounded by the model's window: the
 * window index costs six bytes per turn, a turn costs at least
 * `KNOT_TURN_OVERHEAD`, so the index in `.bss` is one sixteenth of this number.
 * 128 KB buys 8,190 B of index; 512 KB would buy 32,766 B out of a board whose
 * whole free heap is 56 KB. */
#define KNOT_PROMPT_FLOOR    20480u
#define KNOT_PROMPT_CEILING  131072u

/* What a board that was told no budget holds. Not the ceiling, and not a number
 * picked for a longer conversation: tool use falls as the window grows, so a
 * board that answers from memory instead of reading its tools cannot claim to
 * read. The send is also the deepest the heap goes, and the default leaves the
 * floor above the board's reserve while a request is still in the transport's
 * hands.
 *
 * So the default is the floor: the window folds every few turns, and what folds
 * is a band on flash that `recall` still answers from. A person who wants
 * the longer conversation sets `agent.budget`. */
#define KNOT_PROMPT_DEFAULT  20480u

_Static_assert(KNOT_PROMPT_DEFAULT >= KNOT_PROMPT_FLOOR &&
                   KNOT_PROMPT_DEFAULT <= KNOT_PROMPT_CEILING,
               "the default budget has to sit inside the legal range");

/* The framing one turn carries in the body: the role literals, the separators
 * and the date slot. The turn's own text is charged at the escaped width its
 * record carries, not at this number. 96 covers the widest frame the assembler
 * writes (the user/assistant pair and its comma), so a window chosen with this
 * charge is never wider than the budget it was chosen against. */
#define KNOT_TURN_OVERHEAD 96u

/* The date in front of a retrieved turn: `[2026-10-28] `, which is what tells a
 * model that the turn it is reading is older than the question it is answering.
 * The window's own turns carry none - they are the conversation that is still
 * happening, and a date on the line above would be a date on the present. */
#define KNOT_TURN_DATE 13u

/* The line in front of what the board remembers, when the clock knows when that
 * was written: `as of 2026-10-28: `. A seed is not a reading either, and an age
 * is the only thing that says so. */
#define KNOT_SEED_DATE 20u

/* One slot per turn the densest legal prompt could carry, so a window is always
 * cut by bytes and never by slots: no legal budget can hold more turns than the
 * ceiling divided by this overhead. Six bytes a slot. */
#define KNOT_WINDOW_TURNS (KNOT_PROMPT_CEILING / KNOT_TURN_OVERHEAD)

/* The prompt's share of the memory: how many bytes of seed nodes one prompt may
 * carry. It is a share rather than a count because the number of nodes that fit
 * is what changes with the budget, and the ratio is what keeps a longer memory
 * from eating the conversation it belongs to. The floor below it is one full
 * node plus its framing, so the smallest legal budget still carries a memory
 * rather than a note saying there is one. */
#define KNOT_SEED_SHARE  8u
#define KNOT_SEED_MIN    (KNOT_SUMMARY_MAX + 128u)

/* How many node headers the board keeps in RAM, newest first. A node's header is
 * what assembly needs to choose, charge and date it, and a volume read costs about
 * twenty-five milliseconds, so the chain is collected at boot and appended to as
 * it grows. Twenty-four is more nodes than one prompt can carry at the ceiling
 * and a few hundred bytes of `.bss`. */
#define KNOT_SEED_SLOTS  24u

/* A summary is one band's handover, and its width is that band's business: it is
 * what one turn of convergence may write into, in prose, before the rest of the
 * band has to be reached by lookup. The memory as a whole is the chain of those
 * nodes; this number is no longer its ceiling.
 *
 * The assert keeps the smallest legal prompt able to carry one node whole, which
 * is the property `KNOT_SEED_MIN` is built on. */
#define KNOT_SUMMARY_MAX 1024u

_Static_assert(KNOT_PROMPT_FLOOR / KNOT_SEED_SHARE >= KNOT_SUMMARY_MAX,
               "the smallest budget must be able to carry a node's text");
_Static_assert(KNOT_SEED_MIN > KNOT_SUMMARY_MAX,
               "one node must fit inside the smallest seed share");

/* Retrieval: turns a prompt may carry because the question named something in
 * them, and how many index entries one lookup may read. An entry is six bytes
 * and a turn contributes at most a dozen, so the reach in turns is the scan
 * divided by twelve.
 *
 * `scan` is not the ceiling that matters on this board. A lookup follows the
 * index chain one record per read, and a read costs its latency rather than its
 * bytes, so a ceiling in entries converts into a wait that grows with the
 * journal instead of staying put. Sixty thousand entries is a quarter of an
 * hour of a person looking at a board that has not started its request yet.
 *
 * So the walk is bounded by both, and the clock is the one that holds: `scan`
 * stays as the hard stop for a journal whose records are somehow tiny, and the
 * two budgets below are what a turn actually feels. They are a ceiling, not a
 * diet: a journal of sixty turns is about ten records in ordinary use - the
 * index is flushed every six turns and at the end of a session - and ten records
 * is a third of a second, well inside the budget. What the clock stops is a
 * journal that has grown to hundreds of records, where the walk is no longer
 * something a person waits behind.
 *
 * The asymmetry is deliberate. A lookup the prompt runs unasked happens on every
 * question that shares a word with the journal, so it gets the tighter budget. A
 * `recall` is the model saying "I know what this meant, look again" - it has
 * already spent a round trip to ask, and its answer is worth waiting for. */
#define KNOT_HITS_MAX        8u
#define KNOT_SCAN_MAX    60000u
#define KNOT_MEM_MS_AUTO   1200u
#define KNOT_MEM_MS_RECALL 2500u

/* Tool rounds in one turn: a loop guard, so a model that keeps asking keeps
 * getting answers without holding the board in one round indefinitely. */
#define KNOT_TOOL_ROUNDS   16u

/* How long one tool may answer RUNNING before the loop stops waiting for it.
 * A tool is supposed to bound itself - a station request gives up at twenty
 * seconds - and this is the floor under a tool that does not: a `poll` that
 * never finishes would otherwise hold the turn, and the wire, for ever. Past
 * this the call is marked in its own result and the loop moves on, so the model
 * reads "it did not finish" instead of the device going quiet. */
#define KNOT_TOOL_DEADLINE_MS 30000u

/* How long one turn may be in flight, in total. The deadline above bounds one
 * call, so a turn that keeps calling is bounded only by rounds times that
 * ceiling — eight rounds of thirty seconds is four minutes, and every request
 * that stalls adds a minute of its own. A turn that long is not a slow answer:
 * it is a board that cannot be reached, cannot be stopped at a tool boundary and
 * says nothing. Past this the turn ends at a state boundary with a reason, the
 * question is kept, and the loop is free again.
 *
 * A tool is never interrupted to enforce it: `EXECUTE` holds the sink of a call
 * that is mid-flight, so the loop waits for that boundary. The promise is
 * therefore this ceiling plus at most one tool step, and it is a promise about
 * the device rather than a hope about the peer.
 *
 * It stays above the wire's own thinking window (`llm.wait`) by a round's worth,
 * or that window would never be the thing that fires: a single slow request would
 * end at this ceiling instead, and the transport's own, better-named reason for
 * giving up would be replaced by this one. */
#define KNOT_TURN_DEADLINE_MS 300000u

/* How long the wire waits for a model's first byte, in seconds, before it gives
 * up on that attempt and says so. It is a setting rather than a shape because it
 * is a product's patience and not a property of the protocol: a reasoning gateway
 * has taken 210 s to produce its first token, and a board answering a person out
 * loud cannot be silent for four minutes.
 *
 * The ceiling is the turn's own deadline less one tool step, so a window at the
 * top of its range still leaves the turn something to end in. */
#define KNOT_LLM_WAIT_MIN_S     10u
#define KNOT_LLM_WAIT_DEFAULT_S 240u
#define KNOT_LLM_WAIT_MAX_S     ((KNOT_TURN_DEADLINE_MS - KNOT_TOOL_DEADLINE_MS) / 1000u)

_Static_assert(KNOT_LLM_WAIT_DEFAULT_S >= KNOT_LLM_WAIT_MIN_S &&
                   KNOT_LLM_WAIT_DEFAULT_S <= KNOT_LLM_WAIT_MAX_S,
               "the default wait has to sit inside the legal range");

/* How many times one question may be sent, and how long the board waits between.
 * Two attempts means the words are said at most three times: enough that a
 * dropped socket or a rate limit is invisible to the person, few enough that a
 * network which is really gone ends with a reason instead of a loop. Each wait
 * sits inside the turn's ceiling, which is not restarted by an attempt. */
#define KNOT_TURN_ATTEMPTS    2u
#define KNOT_RETRY_FIRST_MS   3000u
#define KNOT_RETRY_SECOND_MS  8000u

/* How often a turn with no words yet tells the panel it is still waiting. The
 * first note comes at this interval, so a fast answer never triggers one. */
#define KNOT_WAIT_NOTE_MS     15000u

/* ---- 1b. The camera: one frame and the question asked of it ---- */

/* One look is one JPEG on the volume, read back a slice at a time. The cap is
 * the size a VGA-quality frame can reach at the quality the board writes; a
 * capture larger than this is refused before a request is built around it,
 * because the bytes are base64-encoded and the request costs four thirds of
 * what it reads. It is a bound on one photo, not on RAM: the JPEG is streamed,
 * never held whole. */
#define KNOT_VISION_FRAME_MAX (128u * 1024u)

/* The question the model asks of the photo. It is one sentence in the language
 * the person spoke, with room for a few names; the answer is read by a model
 * that already has the conversation. */
#define KNOT_VISION_QUESTION_MAX 240u

/* The description that comes back. A tool answer is one page, and the page
 * already carries its own key and punctuation: this leaves room for both. The
 * text is cut on a character boundary, never mid-character. */
#define KNOT_VISION_TEXT_MAX 900u

/* How long one look waits for the vision endpoint's first byte. A look runs as
 * a tool inside a turn, and the turn's tool deadline is 30 s: the request's own
 * patience has to end before that, or the tool is marked late while its socket
 * still holds the wire. A model that cannot start a vision answer in 20 s is a
 * model to retry, not one to wait four minutes for. */
#define KNOT_VISION_WAIT_MS 20000u

/* A picture the page uploaded or pasted. The camera's own frame always lands on
 * the card under `photos/`, so the page's picture is kept apart and a paste does
 * not become the photograph a later look describes. */
#define KNOT_VISION_INBOX "vision/inbox.jpg"

/* ---- 2. One turn: the buffers a turn is carried in ---- */

#define KNOT_Q_MAX      1024u
#define KNOT_A_MAX      4096u
#define KNOT_ID_MAX     24u
#define KNOT_NAME_MAX   24u
#define KNOT_ARGS_MAX   1024u
/* The same number as the model is told, as text because a tool schema prints it.
 * One byte of the buffer is the terminator, so the widest argument string is one
 * less; it sits next to the number so the two cannot drift apart. */
#define KNOT_ARGS_MAX_TEXT "1023"
/* A tool answer is one page of text, not a byte count: a file has to arrive
 * whole enough to be understood. The buffer carries one more byte than this, so
 * a page that fills the cap exactly is complete rather than truncated. */
#define KNOT_RESULT_MAX 1024u
#define KNOT_CALLS_MAX  4u

/* Every tool name the board offers, comma-joined: what a call to a name it does
 * not have is answered with, so the next round picks from that list instead of
 * guessing in the same shape as the mistake. */
#define KNOT_TOOL_LIST_MAX 128u

/* The name a sealed band is kept under on the volume. It travels inside the node
 * that summarises the band, so the prompt pays for it: long enough to carry the
 * hour a session ended, short enough that forty of them cost a paragraph. */
#define KNOT_SESSION_NAME_MAX 48u

/* ---- 3. The prompt: the buffers an assembly is built in ---- */

/* One entry per literal, file, turn run, hit or node quotation an assembly can
 * push. A node hit is one entry, not four: its opening, date, prose and closing
 * are phases of the same segment. The widest legal assembly is twenty-four
 * seed nodes (two entries each when dated), eight hits, the frame and the two
 * optional notes - seventy-seven entries - so eighty keeps the table that was
 * already sized for the frame. A push that still does not fit sets the
 * assembler's overflow flag, and the turn is refused rather than sent with a
 * string unclosed; it is not a capability that silently disappears. */
#define KNOT_SEG_MAX    80u
#define KNOT_LINE_MAX   1024u
#define KNOT_SSE_MAX    3072u
/* The rendered tool table's buffer: what `prompt/tools.md` can carry, not what
 * one request offers. A feature-rich board's table keeps growing past it, and
 * the file is then cut at a row boundary while the request still offers the
 * core and reads the rest through the `tool` row. */
#define KNOT_TOOLS_MAX  12288u

/* The most one request may offer. The prompt floor has to hold this, the widest
 * environment block and a turn; when the table outgrows it the core rows and a
 * `tool` row that lists the rest are offered instead, which is what lets the
 * table grow past one request without taking the conversation with it. */
#define KNOT_TOOLS_OFFER_MAX 10240u
/* One round of tool results in prompt bytes. A call can answer with a full page,
 * and the messages around those pages take room too; what does not fit here is
 * cut per call, never dropped whole. */
#define KNOT_EXCHANGE_MAX 5120u

/* The system message's three parts, cached separately on a board with external
 * RAM because they change for different reasons: the files settle, the node
 * chain grows on a fold, the clue list changes when a meeting or a translation
 * ends. One blob made every fold rebuild the files too. Each is asserted
 * against its own widest legal content where the prompt's caps are visible. */
#define KNOT_PREFIX_CACHE_MAX 24576u
#define KNOT_SEEDS_CACHE_MAX  20480u
#define KNOT_CLUES_CACHE_MAX   1024u

/* The floor has to hold the frame at its widest before it can hold a turn. The
 * environment block, the tool table, the policy files, one full question and the
 * memory's seed share are all charged before the window is sized, so a floor
 * below their sum leaves no budget at all: every turn folds as it is written and
 * the conversation never exists.
 *
 * The seed share is one eighth of the budget, so the other seven eighths hold the
 * rest; the assert is written against that share, not against the caps' sum.
 * env and tools are charged at their caps (a build refuses a longer env; a wider
 * table is cut by selection), while policy is soft — a file past its cap is
 * skipped, never truncated — so policy is charged at the width the stock board
 * ships, and a board that grows past it fails at runtime, where the reason is
 * still known. */
#define KNOT_PROMPT_FRAME_SHIPPED 16245u
_Static_assert(KNOT_PROMPT_FLOOR - KNOT_PROMPT_FLOOR / KNOT_SEED_SHARE >=
                   KNOT_PROMPT_FRAME_SHIPPED,
               "the smallest budget must hold the frame and the seed share");

/* ---- 4. Retrieval: the index a turn leaves behind ---- */

/* A text's index budget: at most this many hashes, over runs at most this many
 * bytes. The number is a price rather than a preference: six entries and the
 * frame around them are 995 B here, which a 512 B page reads as two. Two more
 * slots apiece would not fit that pair of pages, and the walk that sizes a window
 * would then pay a cache miss on every record of it.
 *
 * The budget is spent in claims, and a claim is a group of words that a person
 * asks about differently: the identifiers (a code is a name and is unambiguous)
 * and the ideograph pairs (the prose). What neither claim can hold is thinned by
 * an even stride anchored at the end of the text, so a long sentence loses
 * resolution everywhere instead of losing its middle, and the word it keeps for
 * certain is the one it ends on - in Chinese, the object. */
#define KNOT_TOKENS_MAX   26u
#define KNOT_TOK_LEN_MAX  15u

/* The most the identifiers may take: a third. A code is a name and there are few
 * of them, but a turn that is all numbers still has to leave the prose its
 * words, so the cap falls on whichever claim could otherwise take everything. */
#define KNOT_TOK_CLAIM    (KNOT_TOKENS_MAX / 3u)

/* A node's budget, which is a different price and so a different number. A turn
 * shares its record with five others, so its entry divides the pages six ways; a
 * node is alone in its record and is the only copy of the session it summarises,
 * so what bounds it is the page itself: five bytes of record header, seven of
 * the entry's, and six a word leave this many words inside one 512 B page. A
 * summary that fits is indexed whole, names in the middle and all. */
#define KNOT_TOK_NODE_MAX 80u

/* What a matched word is worth before its rarity divides it, in the units a
 * turn's score is summed in. One turn that holds a word no other turn in the
 * window holds is worth the whole of this; a word every turn holds is worth
 * almost nothing, which is the point. */
#define KNOT_MEM_WORTH   1024u

/* How common a word may be and still count as evidence: a hit is offered only
 * when one of its matched words appears in fewer than one in this many of the
 * turns walked. Rarity ranks; this admits, and it is what keeps a question from
 * being answered with the board's own earlier "I do not know" - the one record
 * that matches a follow-up best and holds nothing. */
#define KNOT_MEM_RARE     4u

/* ---- 5. Caches: what the volume is read through ---- */

/* The only place the layers meet. A page holds one 512 B record, and the window
 * a prompt at the factory budget walks spans about six kilobytes of records, so
 * four kilobytes covers the common pass and a second pass is a re-read.
 *
 * The cache is read-only and eviction is a re-read, never a wrong answer, which
 * is what makes this a trade rather than a risk: the window is walked twice - a
 * backward pass to size it and a forward pass to emit it - and a cache that
 * cannot hold both passes costs a few volume reads per turn. On this board a byte
 * of heap is worth more than a millisecond of a volume read, because the heap is
 * what a handshake fails on. */
#define KNOT_PAGE_BYTES 512u
#define KNOT_PAGE_MAX   8u

/* ---- 6. Skills: the roster scanned from internal flash ---- */

#define KNOT_SKILLS_MAX         12u
#define KNOT_SKILL_NAME_MAX     24u
#define KNOT_SKILL_DESC_MAX     96u
/* The whole file, frontmatter included: four pages of one tool result. */
#define KNOT_SKILL_BODY_MAX     4096u
/* Every file under one skill: a bound on scan cost, not on what a turn uses. */
#define KNOT_SKILL_BYTES_MAX    16384u
/* What the roster may cost the prompt. Derived rather than chosen: the header,
 * one line per entry, and one note per skip, each at the width its own field
 * allows. A buffer of this size renders the whole roster, so the cap can only
 * ever be reached by a roster the limits above already forbid. */
#define KNOT_SKILL_LINE_BYTES \
    (2u + KNOT_SKILL_NAME_MAX + 2u + KNOT_SKILL_DESC_MAX + 12u \
     + KNOT_SKILL_NAME_MAX + 10u)
#define KNOT_SKILL_SKIP_BYTES  (12u + KNOT_SKILL_NAME_MAX + 48u)
#define KNOT_SKILLS_PROMPT_MAX \
    (256u + KNOT_SKILLS_MAX * KNOT_SKILL_LINE_BYTES \
     + KNOT_SKILL_SKIP_MAX * KNOT_SKILL_SKIP_BYTES + 32u)
/* Skip notes carried in the prompt. Past this the count is kept, not the name. */
#define KNOT_SKILL_SKIP_MAX     4u

/* ---- 7. The microphone: one frame, one ring, one take ---- */

/* 16 kHz mono 16-bit is what a speech recogniser wants and what a PDM
 * microphone gives without resampling. One frame is the VAD's whole unit:
 * energy is judged per frame and the hysteresis is counted in frames, so the
 * times below convert to whole frames at one place. A mono frame is one sample,
 * so `KNOT_AUDIO_FRAME` is both counts, and everything that deals in bytes is
 * derived from it here rather than multiplied out at the call site. */
#define KNOT_AUDIO_RATE      16000u
#define KNOT_AUDIO_FRAME_MS  30u
#define KNOT_AUDIO_SAMPLE_BYTES 2u
#define KNOT_AUDIO_FRAME     ((KNOT_AUDIO_RATE / 1000u) * KNOT_AUDIO_FRAME_MS)
#define KNOT_AUDIO_BYTES     (KNOT_AUDIO_FRAME * KNOT_AUDIO_SAMPLE_BYTES)

/* The other rate this board speaks: the speech service's PCM, which the
 * speaker plays as it arrives. The microphones and the recogniser stay at
 * 16 kHz; only the answer is 24 kHz, and everything between the socket and the
 * speaker is measured against it. These are the four numbers it is measured
 * with: the rate, the slice the service sends, the cushion the player fills
 * before it starts, and the room the module behind it may keep queued. They
 * are named here because the ring has to be allowed to hold the cushion: a
 * ring smaller than the prime leaves a player that opened, announced itself
 * and never started, and no single file could see both halves of that rule.
 *
 * The budget is the jitter this board pays for: a second and a half of live
 * audio may wait for the speaker. Past it the player skips ahead rather than
 * playing stale samples late - the service says each slice once and never
 * waits, so keeping up matters more than completeness. Prime is the wait from
 * the first sample to the first sound, which is a different question and has
 * its own number. */
#define KNOT_SPEECH_RATE     24000u
#define KNOT_SPEECH_SLICE_MS 60u
#define KNOT_SPEECH_PRIME_MS 1000u
#define KNOT_SPEECH_BUFFER_MS 3000u
#define KNOT_SPEECH_SLICE_BYTES \
    (KNOT_SPEECH_RATE / 1000u * KNOT_SPEECH_SLICE_MS * KNOT_AUDIO_SAMPLE_BYTES)

/* Frames kept while the sensor is warm, so the take opened by a key includes
 * the room just before the recorder's first frame. Eight frames is 240 ms. */
#define KNOT_AUDIO_PREROLL   8u

/* The staging buffer a take crosses: one FAT sector, so a card write is one
 * transaction and the panel waits for a sector rather than for a whole file. */
#define KNOT_AUDIO_STAGE     4096u

/* A take this long is split, so every file on the card is one a reader can
 * open and one request can carry: four seconds is 128 KB at this rate. This is
 * the card's file boundary, not the live ASR stream's: a continuous take keeps
 * appending on its WebSocket across the split. */
#define KNOT_AUDIO_MAX_MS    (4u * 1000u)

/* The two thresholds and two times a person tunes. The band between the
 * thresholds is what stops a level hovering on one number from becoming one
 * file per breath. */
#define KNOT_VAD_THR0_DB     (-46)
#define KNOT_VAD_THR1_DB     (-38)
#define KNOT_VAD_T0_MS       1500u
#define KNOT_VAD_T1_MS       50u

/* The microphone's automatic gain, off by default. On, while speech is held the
 * gain climbs until the level sits `BOOST` above the tracked floor, and never
 * past `MAX` - past that the gain is amplifying the noise a quiet room already
 * has. The attack climbs and the release eases back to unity, in whole dB per
 * 30 ms frame, so the change is a ramp, not a step. The linear table covers
 * 0..24 dB, so `MAX` stays under it. */
#define KNOT_VAD_AGC_BOOST_DB    20
#define KNOT_VAD_AGC_MAX_DB      20
#define KNOT_VAD_AGC_ATTACK_DB   4
#define KNOT_VAD_AGC_RELEASE_DB  1

/* A calibration measures the room for this long and then places the two
 * thresholds above the floor: the release just above it, the attack further
 * out. Both must sit above the floor, or a level that has already opened
 * speech can never fall below the release and the gate latches. */
#define KNOT_VAD_CAL_MS          3000u
#define KNOT_VAD_CAL_ATTACK_DB   14
#define KNOT_VAD_CAL_RELEASE_DB  6

/* The measured floor is only trusted inside a band. A boot that calibrates on
 * its own, with nobody to keep the room quiet, must not trust a floor it
 * barely measured (too quiet -> an over-sensitive gate) or one a fan lifted
 * (too loud -> the voice can no longer reach it). These clamp the floor before
 * the two thresholds are placed, so thr1 stays inside roughly -48..-28 dBFS
 * and thr0 inside -56..-36. */
#define KNOT_VAD_CAL_FLOOR_MIN_DB (-62)
#define KNOT_VAD_CAL_FLOOR_MAX_DB (-42)

/* ---- 8. The voice tree: what it heard, and what it says ---- */

/* One directory holds both directions, because they are one feature and a
 * person looking for a recording should not have to know which half of the
 * board wrote it. `rec/` is the microphone's and only the microphone's;
 * `play/` is the person's, and the speaker reads from it. */
#define KNOT_VOICE_REC       "/voice/rec"
#define KNOT_VOICE_PLAY      "/voice/play"

/* What one card read carries into the speaker: 1,024 samples at 16 kHz (64 ms)
 * or at the speech service's 24 kHz (43 ms). A whole
 * FAT sector would buy a longer stride and cost 4 KB of buffer for it; a single
 * frame would put thirty card transactions in a second and hold the lock the
 * recorder's own DMA is racing. Two of these fit the speaker's ring, which is
 * what keeps the device fed while the card is being asked.
 */
#define KNOT_PLAY_CHUNK      2048u

/* Samples the live stream may hold on a board with no PSRAM: half a second at
 * 16 kHz. That board's static arena is sized from this. A network chunk lands
 * faster than the speaker plays it, and the writer keeps whatever does not fit
 * rather than dropping it. */
#define KNOT_PLAY_STREAM     8192u

/* Samples the live stream may hold where the audio buffers sit in PSRAM.
 * Four seconds: the jitter budget plus the burst that can arrive before the
 * player trims it, with room to spare. It was thirty, from when a whole answer
 * arrived as one HTTP body; the streamed path paces itself and the player now
 * passes over anything past its budget, so the rest of that ring was capacity
 * no sample could ever occupy. The platform's audio memory names which ring it
 * will give. */
#define KNOT_PLAY_STREAM_PSRAM (4u * KNOT_SPEECH_RATE)

/* ---- 8b. The voice: the answer read out loud ---- */


/* Bytes of text the cable may hand to one conversion. 2052 is 342 times 6,
 * so a run of 3-byte characters and a run of 2-byte characters both end on
 * this boundary. The buffer is one past this, so a value of this length is
 * taken and one byte more is refused. */
#define KNOT_TTS_TEXT_MAX    2052u

/* The words of one utterance. They are posted once, and this is the longest
 * text one conversion will speak. Same length as the cable, and the same
 * multiple of 6. Past this the tail is logged and dropped, on a character
 * boundary. */
#define KNOT_TTS_QUEUE_MAX   4092u

/* The optional copy of what was spoken: mono WAV at the rate that was played,
 * written beside playback when `voice.save` is on. The player does not read
 * it to speak. */
#define KNOT_TTS_FILE        "/voice/play/tts.wav"

/* How long one utterance may take from request to last byte. The service is a
 * model endpoint with the same first-byte problem the turn has, and this is the
 * ceiling under a peer that accepted the request and then went quiet: the
 * transport's own stall window is shorter, so it is normally the one that
 * fires. Kept below the turn's ceiling so a speech attempt can never make a
 * turn look slow. */
#define KNOT_TTS_DEADLINE_MS 180000u

/* ---- 8c. The voice: speech as a question ---- */

/* The speech service is /v1/tools/asr. Every session sends binary 16 kHz
 * mono PCM, from the microphone or a WAV read one chunk at a time. */
#define KNOT_ASR_TEXT_MAX    1024u   /* one question, the same cap as KNOT_Q_MAX */

/* The A key opens one input and explicitly confirms its joined sentences.
 * Other ears may use VAD silence (`KNOT_VAD_T0_MS`) as their confirmation
 * policy; there is no additional hold after that edge. */
/* One whole event: the JSON envelope plus the text. A 1024-byte text can
 * arrive escaped to several times its size, and the platform's own message
 * store is 8192, so the module does not cut a legal answer before the parser
 * can say its length. */
#define KNOT_ASR_BODY_MAX    8192u
#define KNOT_ASR_DEADLINE_MS 60000u

/* The uplink pool: the microphone's own timeline, fed by the capture task as
 * it is captured and read by the loop as the socket takes it. Ten seconds is
 * the transport's jitter budget; the WAV on the card is the durable copy, so a
 * pool that loses audio is a degraded live path, not a lost take. 334 frames
 * keeps the frame map exact (10.02 s at 16 kHz). */
#define KNOT_ASR_POOL_FRAMES   334u
#define KNOT_ASR_POOL_SAMPLES  (KNOT_ASR_POOL_FRAMES * KNOT_AUDIO_FRAME)

/* The words a live session has said and nobody has taken yet. A line of
 * minutes, not a transcript: a caller that takes them as they arrive never
 * reaches the bound, and one that does not is told the text was cut rather than
 * being handed a sentence with its middle gone. */
#define KNOT_ASR_LIVE_TEXT_MAX 512u

/* ---- 8d. A request with no identity ---- */

/* A transform is one request whose body the caller built: no skills, no memory,
 * no journal, no tool table. The request is a message list and the answer is a
 * few lines, so both are small on purpose - a board that folded an hour of
 * minutes into one prompt would need a heap it does not have, and the fold is
 * incremental for that reason as much as for the token budget. */
#define KNOT_TRANSFORM_REQ_MAX     1536u
#define KNOT_TRANSFORM_OUT_MAX      512u

/* The same ceiling the speech service gets: a peer that took the request and
 * then went quiet is the failure this catches, and the transport's own stall
 * window is normally the one that fires first. */
#define KNOT_TRANSFORM_DEADLINE_MS 60000u

_Static_assert(KNOT_AUDIO_RATE % 1000u == 0u,
               "the frame size derives from whole milliseconds of one second");
_Static_assert(KNOT_AUDIO_FRAME * 1000u / KNOT_AUDIO_RATE == KNOT_AUDIO_FRAME_MS,
               "a frame must be the length the VAD counts in");

/* ---- 9. The beat: what runs between turns ---- */

/* One row is one tool call the board makes on its own schedule: a refresh, a
 * sync, a station poll. The rows are read whole at boot from one file, so this
 * number is the whole of the schedule's RAM and a row added past it is refused
 * at boot rather than dropped in silence. Eight is what a board on a desk needs;
 * a build that wants more changes this line and pays for it in `.bss`. */
#define KNOT_BEAT_ENTRIES 8u

/* How often the board looks. One minute is the resolution a schedule written in
 * wall-clock minutes can be held to, and it is also the shortest period worth a
 * tool call: a row due in the same minute the last look covered has already been
 * decided. */
#define KNOT_BEAT_PERIOD_S 60u

/* The minute a row named in a wall clock is allowed to be late: one beat period
 * plus the jitter of a loop that spends its steps elsewhere. A point older than
 * this is recorded as missed instead of run, because a brief that reaches the
 * board an hour after its hour is noise rather than a late brief. */
#define KNOT_BEAT_GRACE_S 300u

/* The row's arguments, verbatim, as the model would have sent them. A schedule
 * row names a tool and one small object; the 1 KB a turn may spend on arguments
 * is for a model that was asked something, and eight of those in `.bss` would
 * cost more than the whole schedule. */
#define KNOT_BEAT_ARGS 96u

/* What one firing leaves behind: the start of the tool's answer, which is what
 * the log line carries. A turn keeps a page because the model reads it; nobody
 * reads a schedule's output but a person scrolling a log. */
#define KNOT_BEAT_WORDS 256u

/* The schedule file, inside the volume root. It is replaced whole by a person
 * and read whole at boot, which is what lets a half-written file be a file that
 * does not parse rather than a schedule that half runs. */
#define KNOT_BEAT_FILE "/beat/schedule.txt"

/* Where the last firing of each row is kept, in row order, so a schedule that
 * says "every 30m" is not restarted by a reboot. One file replaced whole, the
 * same way: the journal is not the place for a number that is not a turn. */
#define KNOT_BEAT_STATE "/beat/state.txt"

/* Where each firing leaves one line of itself: the epoch, a verb, the tool and
 * the result's first line. Appended, never replaced, so the order is the order
 * the beat did it and a row that ran while nobody watched still has an account
 * a person or the model can read back with `fs read beat/history.txt`. */
#define KNOT_BEAT_HISTORY "/beat/history.txt"

/* A schedule that does not fit this is refused at boot. It is the file's own
 * bound rather than a tuning number: sixteen bytes a row cover an epoch second
 * and a newline, and the rows above cover the rest. */
#define KNOT_BEAT_FILE_MAX (KNOT_BEAT_ENTRIES * 96u)

_Static_assert(KNOT_BEAT_ARGS < KNOT_ARGS_MAX,
               "a schedule row must not carry a turn's whole argument budget");

/* ---- 10. The frame bus: how many readers one conversation may serve ---- */

/* One slot per subscriber to the frame bus (`knot/bus.h`), which is the seam a
 * screen, a page and a log all read the conversation through. The two streams
 * have different counts because they are sized for different readers: the
 * semantic stream (whole values, before chunking) feeds the glass and a board's
 * own log, while the transport stream (encoded frames, as written) feeds a web
 * page's ring, a second protocol that mirrors the cable, and the diagnostics
 * behind a debug page - each of which may sit beside the others.
 *
 * A slot is one function pointer in `.bss`, so a larger table costs a handful
 * of bytes, not a buffer. A board that needs more readers changes the number
 * here and pays that same small price. */
#define KNOT_BUS_EVENT_SLOTS   4u
#define KNOT_BUS_STREAM_SLOTS  6u

#endif
