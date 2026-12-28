# Persistent bot state

Use `twitch.storage` to keep counters, settings and per-user text in a
dedicated database. The module uses the experimental, synchronous
[Gyr SQLite engine](../sqlite/README.md). Run storage calls on one thread.
For slow disks or busy bots, send work to a worker that owns its connection.

```gyr
use sqlite
use twitch.storage

fn record_win(db: &mut sqlite.Database, channel: &[u8], winner: &[u8]) -> Result<(), sqlite.Error> {
    let _ = storage.add(db, channel, "wins", user_id = winner)?
    storage.set_setting(db, channel, "last_winner", winner)
}

fn save(path: &[u8], channel: &[u8], winner: &[u8]) -> Result<(), sqlite.Error> {
    var db = storage.open(path)?
    let result = record_win(&mut db, channel, winner)
    let closed = storage.close(db)
    result?
    closed
}
```

Add `sqlite = { lib = "sqlite" }` under `[deps]` when naming SQLite types
directly. The [test project](storage_tests/tests/gyr.toml) shows equivalent
relative paths. Open a trusted filename or `:memory:`. File URI interpretation
is disabled. To use an existing connection, call `storage.init(&mut db)?`
once. It creates `twitch_state` if needed.

Use stable channel and user IDs up to 64 bytes. Names are case-sensitive
and span 1 to 256 bytes. All application data uses SQL parameters.

- `add(db, channel, name, delta = 1, user_id = "")` increments and returns
  a signed 64-bit counter in one SQL statement. Overflow returns
  `sqlite.Error.TooLarge` and preserves the old value. Read with
  `get_counter` or assign with `set_counter`. A missing counter reads as zero.
  Omitting the user ID addresses the channel's own counter.
- `set_setting(db, channel, name, value)` and `get_setting(db, channel, name)`
  store channel text. Use `set_user(db, channel, user, name, value)` and
  `get_user(db, channel, user, name)` for a user's fields. Reads return
  `Option<storage.Text>` inside the result. A present empty string and
  a missing field are distinct. Values own up to 4096 UTF-8 bytes.
- `remove(db, channel, name, user_id = "")` deletes a text field.
  `forget_user(db, channel, user)` erases the user's text and counters
  in this channel. A text field and a counter can share the same name.

Each operation stands alone. To commit several together, use
`sqlite.transaction`. See [storage tests](storage_tests/tests/storage.gyr)
for isolation, overflow and reopening a temporary database.
