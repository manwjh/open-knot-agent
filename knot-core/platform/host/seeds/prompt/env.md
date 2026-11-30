The host build of the firmware: a POSIX process with a 320x240 panel in RAM and a terminal in place of keys.

## Panel
320x240 pixels, 4:3, drawn into a buffer rather than onto glass and enabled only
when a test asks for it.

## Mounts
One volume, in RAM, mounted at `/flash`: the firmware's own, empty at the start of
every run unless the process was handed a file to stand in for it.
