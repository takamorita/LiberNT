# Displays and input of several seats

One graphics adapter can show the desktop of several sessions, each on displays, keyboards and mice of its own. A seat is a number that ties them to a session. This page gives the rules for the seats of an adapter. `dxgkrnl` divides the displays, and each session's `win32k` sees only the displays of its seat and opens only the input devices of its seat.

## Settings

| Value (`REG_DWORD`) | Key | Meaning |
|---|---|---|
| `SeatId` | The settings of a source, `Control\Video\{...}\NNNN` | The seat the source belongs to. 0 or no value is the console. |
| `SeatTargetId` | The same key | The output the source always drives. Without it the source has no fixed output, and a hot plug can move it. |
| `SeatId` | The settings of an input device interface, `Control\DeviceClasses\{class}\##?#...\#\Device Parameters` | The seat a keyboard, a mouse, a HID device or a touch device belongs to. 0 or no value is the console. |
| `NextSessionSeatId` | `Control\GraphicsDrivers` | The seat of the next session that starts. 0 or no value gives that session no display of a seat. |

`DxgkDisplayLoadSeatTargets` reads the first two again each time the outputs are built, and `DxgkpSessionSeatId` reads the third when a session registers. A session keeps its seat until it ends.

Nothing in the system sets these values yet, and nothing serializes two sessions that start at the same time with `NextSessionSeatId`.

## Who uses a source

- The console uses the sources without a seat. A session off the console uses the sources of its own seat, as many as there are.
- One session at a time has a seat. A second one that starts for a seat in use gets none of its displays.
- A session of a seat starts without a monitor too. Its desktop is on the disconnected display until a display of the seat gets a monitor, and then moves there. A desktop that already is on a display of the seat stays on it when the monitor goes.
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

## Input

- The console opens the input devices without a seat. A session of a seat opens the devices of its own seat. Any other session opens none, like a remote session.
- A session takes its seat from the first display it registers with a `SeatId`, not from `NextSessionSeatId`. Input therefore follows the decision of `dxgkrnl`: a second session for a seat in use gets neither displays nor input.
- `UserIsSessionInputDevice` reads the `SeatId` of a device just before the session opens it. A change applies when the device is connected again or the next session starts. The input threads ask, not the Plug and Play callbacks, which run under the lock the registry key of an interface needs.
- The Raw Input device list shows the devices of the session's own seat. A session without a seat off the console sees them all.
