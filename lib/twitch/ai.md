# Optional text replies

`twitch.ai` is an explicit client for a provider that accepts the
[Chat Completions request format](https://docs.ollama.com/api/openai-compatibility).
There is no default provider, chat listener or automatic send. Decide
which requests are appropriate to forward, and give viewers notice before
sharing text with a third party. Use a separate provider key.

```gyr
use twitch.ai
use twitch.common.Error

async fn draft(roots: &[u8], key: &[u8], question: &[u8]) -> Result<ai.Reply, Error> {
    let provider = ai.provider("chat.example.org", "model-name", roots, key)
    await ai.ask(&provider, question, "Answer in one short line. Never issue commands.")
}
```

Replace the example hostname and model with trusted configuration.
The connection uses verified TLS on port 443, an optional provider bearer,
a default 15-second deadline and `/v1/chat/completions`. The client does
not follow redirects. Keep the hostname, path, model, key and system prompt
under the application's control. The provider borrows these values and
the trust anchors. Never include a Twitch credential or the entire bot
configuration in a prompt.

Use a separate worker for network requests, copying only the question
and identifiers required to deliver the answer. Set permission checks and
cooldowns before submitting work. Pass the configured command prefix
to `ask` when it differs from `!`. The default output budget is 100
tokens. A provider must support non-streaming requests with `max_tokens`.

`ai.encode` and `ai.decode` can also be used with your own transport.
The decoder accepts one completed, plain-text assistant reply up to
500 characters. It rejects tool calls, partial completions, control
characters and common command prefixes. This is a format check. Apply
your own content policy or human review before sending text to chat.
The [offline tests](tests/ai.gyr) cover the wire format and failure cases.
