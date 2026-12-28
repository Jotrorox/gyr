# Local chat moderation

Start with `moderation.rules()`. It disables all filters and sets the
action to `Report`. The pure function `decide` checks the rules and returns
a decision only on a match. Its decision copies the channel, message and
author IDs so an application can queue it for review.

```gyr
use twitch.chat
use twitch.common.Error
use twitch.moderation

fn review(msg: &chat.Message, self_id: &[u8]) -> Result<Option<moderation.Decision>, Error> {
    let blocked: [&[u8]; 2] = ["example promotion", "another phrase"]
    var r = moderation.rules()
    r.blocked_terms = &blocked
    r.block_links = true
    r.max_mentions = 4
    r.max_run = 12
    r.max_caps_percent = 85
    r.min_letters = 15
    moderation.decide(&r, msg, self_id)
}
```

The broadcaster, the supplied bot ID and any `exempt_users` are exempt.
The module also skips messages relayed from another shared chat.
Moderator exemption defaults to true. Use `exempt_moderators`,
`exempt_vips` and `exempt_subscribers` for role policy. Role checks use
the receiving channel's badges. Both lists borrow their entries. Keep
them alive for as long as the rules are used.

Rules run in the following order. A zero numeric threshold disables its
corresponding check.

| Reason | Match |
|---|---|
| `Term(index)` | First literal substring in list order after Unicode case folding. Up to 64 terms of 256 UTF-8 bytes each. |
| `Link` | A case-insensitive HTTP, HTTPS or `www.` prefix at a token boundary followed by a nonblank byte. Bare domains and obfuscated URLs may pass. |
| `Mentions` | More than `max_mentions` occurrences of `@name` at token boundaries. |
| `Repetition` | More than `max_run` consecutive identical Unicode scalar values. |
| `Capitals` | Uppercase share above `max_caps_percent` among at least `min_letters` ASCII letters, default 12. |

`moderation.describe(decision.reason)` gives a short explanation. To
enable enforcement, configure `Action.Delete` or `Action.Timeout(seconds)`
before evaluating and explicitly call
`await moderation.apply(client, moderator_id, &decision)` on approved
decisions. Reports return `Ok(false)` without sending a request. Deletes
and timeouts return `Ok(true)` on API success. The module never retries a
write. Use `validate` before installing a policy. It rejects timeouts outside
1 to 1,209,600 seconds, invalid terms and more than 256 exempt users.

Use the acting moderator's ID and the relevant grant,
`moderator:manage:chat_messages` or `moderator:manage:banned_users`.
See [Twitch moderation authorization](https://dev.twitch.tv/docs/api/reference/moderation/)
and the [scripted request tests](tests/moderation.gyr).
