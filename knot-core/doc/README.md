# doc

Module designs live beside their code. This page is the index: a page that is
not reachable from here is a page nobody reads.

| Module | Design |
| --- | --- |
| `src/agentmail/` | [README](../src/agentmail/README.md) |
| `src/asr/` | [README](../src/asr/README.md) |
| `src/meeting/` | [README](../src/meeting/README.md) |
| `src/memory/` | [README](../src/memory/README.md) |
| `src/vision/` | [README](../src/vision/README.md) |
| `src/tts/` | [README](../src/tts/README.md) |
| `src/voice/` | [README](../src/voice/README.md) |
| `seeds/` | [README](../seeds/README.md) |
| `tools/` | [README](../tools/README.md) |

The pages here own the facts that outlive one module:

| Document | Contents |
| --- | --- |
| [capabilities.md](capabilities.md) | every promise the board makes, and what would catch it breaking |
| [architecture.md](architecture.md) | how the core is put together: four layers, the app, the seam and the port |
| [app-language.md](app-language.md) | the three zones, the A/B gestures, the state language and the resource claims |
| [app-development.md](app-development.md) | how to add or inherit an app page: fields, resources, lifecycle and its tests |
| [port.md](port.md) | the twelve headers a platform implements |
| [storage.md](storage.md) | the two media, the journal's record format, the card's tree |
| [link.md](link.md) | the bytes that carry a session over the cable |
| [beat.md](beat.md) | the schedule, when a row is due, and the one tool it runs |
| [remind.md](remind.md) | one tool that turns a person's hour into a row of the schedule |
| [usb-mode.md](usb-mode.md) | one boot spent as a card reader |
| [glossary.md](glossary.md) | one word, one meaning |

`tests/python/docs_test.py` holds this page to its promise: every module page and
every page above is a link from here, every relative link in the tree lands, no
table is cut in half by a paragraph, and the port's interface table is the
headers in `port/include/knot/` plus the count the page and the README state.
