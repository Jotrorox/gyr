# Abyss Run

Use `/dive` to pilot a submarine through six depths. Each player gets a private board. Choose a route to descend 100 m. A clear route earns pearls. A collision costs one of your two hull points and earns nothing. A second hit sinks the sub and loses the entire haul, even at 600 m.

| Button | Effect |
|---|---|
| Reef | Earn 10 pearls per depth level with a 25% chance of a hit. |
| Trench | Earn 25 pearls per depth level with a 50% chance of a hit. |
| Sonar | Reveal both routes for the next descent. Use once per run. |
| Surface | Bank the current haul after at least one descent. |
| Dive again | Start a new run after surfacing or sinking. |

For example, the trench at 300 m offers 75 pearls. Both routes can be blocked. If the hull is damaged and sonar shows two hazards, surfacing saves your haul. Surviving 600 m banks the haul automatically with a 100 pearl bonus. The highest possible score is 625.

## Run locally

Build from the repository root. The tests and command preview work offline.

```sh
build/gyr test --locked examples/discord_dive/tests
build/gyr build --release --locked examples/discord_dive -o build/discord_dive
build/discord_dive --dry-run
```

Follow the [Gateway setup](../../lib/discord/README.md#try-a-bot) and set `DISCORD_TOKEN`, `DISCORD_APPLICATION_ID` and `GUILD_ID`. Run the following to register only `/dive` in the selected server, then connect.

```sh
build/discord_dive --register-guild "$GUILD_ID"
build/discord_dive
```

The handler also responds to an existing `/ping` and its **Ping again** button. Stop other handlers for these commands on the same application before running it. The CLI's bulk sync flags remove commands omitted from this example.

## State and limits

Each user has one run per server. Reopening `/dive` resumes an active run with new buttons. Every button includes the interaction ID of the last turn. The server checks the player, server and turn before committing a move, so a double-click cannot advance the game twice. If a response fails after a move, reopen `/dive` to recover an active board.

The [game rules](src/dive/dive.gyr) take a fresh set of random bytes for each run. Sonar reads the same outcomes that the next descent will use. The [card renderer](src/dive/card.gyr) keeps unrevealed outcomes off the wire.

The process keeps up to 128 player records in memory. A run expires after 15 minutes of inactivity. Completed or expired records can be reused when the table fills. Personal bests disappear on eviction or restart. There is no shared leaderboard or multiplayer mode.
