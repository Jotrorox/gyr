# Night Relay

Three small desktop games built from the same input, timing, debug and
save code. Start the launcher from the repository root.

```sh
build-sh/gyr run examples/relay
```

Move with the arrow keys, D-pad or left stick. Space or the south
controller button is Action. Escape or the east button returns to the
launcher, then quits. Settings lets you change Action to A–Z, Space or
Return. Left and Right toggle route hints. The game saves these settings
and completion marks to `.night-relay.sav` under HOME or USERPROFILE,
falling back to the working directory.

- **Ascent** — jump with Action. Pick up all three stars and reach the
  pennant. The striped platform carries you. Hold Down to drop through
  a ledge. If you miss a star, drop back to collect it.
- **Swarm** — survive 45 seconds. The turret fires at the nearest drone
  within range. Action clears nearby drones when the ring lights up.
  Keep moving during the three-second recharge.
- **Vale** — follow the route to the keeper. Stand on the keeper and
  press Action, choose with Left or Right and confirm with Action.
  Collect both lens shards and return to the gate. Hints use A*.

F3 toggles the frame graph. Click a collider in Ascent or Swarm to see
its current position and velocity. Selection follows an array index,
which may change occupants when drones disappear. F6 pauses simulation,
F7 advances a paused game by one tick and F8 cycles the simulation rate.

## Verification

```sh
build-sh/gyr run examples/relay -- --headless
build-sh/gyr run examples/relay -- --bench
GYR=build-sh/gyr tools/game-release.sh examples/relay build-relay
```

The headless check uses fixed simulation inputs to traverse the platforms,
survive the swarm, lose a stationary run and complete the quest. It needs
no window or audio device. The benchmark renders the menu and game modes
offscreen, then reports median, 99th percentile and maximum frame time for
1,200 scripted Swarm frames at 1920 × 1080. It needs a GPU.
