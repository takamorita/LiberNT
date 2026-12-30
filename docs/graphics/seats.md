# Displays of several seats

One graphics adapter can show the desktop of several sessions, each on displays of its own. A seat is a number that ties displays to a session. This page gives the rules for the seats of an adapter; `dxgkrnl` applies them, and each session's `win32k` sees only the displays of its seat.

## Settings

| Value (`REG_DWORD`) | Key | Meaning |
|---|---|---|
| `SeatId` | The settings of a source, `Control\Video\{...}\NNNN` | The seat the source belongs to. 0 or no value is the console. |
| `SeatTargetId` | The same key | The output the source always drives. Without it the source has no fixed output, and a hot plug can move it. |
| `NextSessionSeatId` | `Control\GraphicsDrivers` | The seat of the next session that starts. 0 or no value gives that session no display of a seat. |

`DxgkDisplayLoadSeatTargets` reads the first two again each time the outputs are built, and `DxgkpSessionSeatId` reads the third when a session registers. A session keeps its seat until it ends.

Nothing in the system sets these values yet, and nothing serializes two sessions that start at the same time with `NextSessionSeatId`. Keyboards and mice are not divided among the seats yet.

## Who uses a source

- The console uses the sources without a seat. A session off the console uses the sources of its own seat, as many as there are.
- One session at a time has a seat. A second one that starts for a seat in use gets none of its displays.
- Source 0 stays with the console on the adapter of the desktop, because the desktop display device stands for it.

## Outputs

- `DxgkpPinSeatPaths` keeps the output of a seat on its source, whatever the other monitors do. The other outputs take the sources that are left; without one, an output clones source 0.
- The paths of the console come before those of the seats. When the first path belongs to a seat, the console has no display.
- `CommittedWidth` and `CommittedHeight` are the size of the console's desktop, never of a seat. The console keeps that size while it has no display.
- `D3DDDI_ID_ALL` in a mode query or a mode set means the console's desktop. While the console has no display it has one mode, its size, and a mode set leaves the outputs alone. Code that takes the first path for the desktop asks `DxgkpFirstPathIsOfSeat` first.
- An output that stays connected keeps its mode when another one comes or goes, on display-only drivers too.

## Notifications

- A display change and a repaint go to the console and to every session that has a seat.
- `dxgkrnl` holds the picture of the console's first display alone. On a repaint a session with the compositor marks the whole frame as damaged, and one without it redraws its desktop from its own thread.
