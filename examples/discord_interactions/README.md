# Discord commands over HTTP

`/ping` replies with a private Pong. `/preview` opens a modal, then shows the sender how their Markdown renders. The app suppresses mentions and never logs the submitted text. It replies directly to signed HTTP requests, so it can run without a bot token or a Gateway connection.

## Try it locally

Run these commands from the repository root. The first prints the command definitions offline.

```sh
build/gyr run --locked examples/discord_interactions -- --dry-run
build/gyr build --locked examples/discord_interactions -o build/discord_interactions
```

In the [Discord Developer Portal](https://discord.com/developers/applications), copy your app's **Application ID** and **Public Key** from General Information. Set `DISCORD_APPLICATION_ID` to the decimal ID and `DISCORD_PUBLIC_KEY` to the 64 hexadecimal digits. Start the server.

```sh
build/discord_interactions --port 8080
```

The listener only accepts connections on `127.0.0.1`. The default port is 8080. Use `--port 0` to print a free port selected by the OS. An unsigned probe should return HTTP 401, including for a PING.

```sh
curl -i -H 'Content-Type: application/json' --data '{"type":1}' http://127.0.0.1:8080/interactions
```

## Connect Discord

1. Forward your public HTTPS endpoint to the local listener. Preserve the original body bytes and the `X-Signature-Ed25519` and `X-Signature-Timestamp` headers. The example expects a buffered HTTP request with `Content-Length`. For [nginx](https://nginx.org/en/docs/http/ngx_http_proxy_module.html#proxy_request_buffering), add this location inside an existing HTTPS server block.

   ```nginx
   location = /interactions {
       client_max_body_size 120k;
       proxy_request_buffering on;
       proxy_pass http://127.0.0.1:8080;
   }
   ```

2. Set the app's **Interactions Endpoint URL** to `https://your-domain.example/interactions` using your actual hostname. Discord sends a signed PING when you save it. The library verifies the signature and checks that the timestamp is within five minutes of the local clock before answering. [HTTP delivery](https://docs.discord.com/developers/interactions/overview) directs interactions away from the Gateway for the entire app.
3. Install your app in a test server with the `applications.commands` scope. The [install link example](../discord_install/README.md) prints a server commands link.
4. In a separate deployment shell, supply `DISCORD_APPLICATION_ID` and the app's bot token in `DISCORD_TOKEN`. Replace the sample server ID and run this command once.

   ```sh
   build/discord_interactions --register-guild 123456789012345678
   ```

   This [registers or updates](https://docs.discord.com/developers/interactions/application-commands#registering-a-command) the two slash commands in that server. Other commands are preserved. Registration is independent of starting the listener.

Try `/ping` and `/preview` in the test server. The example allows four concurrent connections, five seconds per HTTP exchange and 128 KiB for the request including headers and parser state. Discord needs an [initial response within three seconds](https://docs.discord.com/developers/interactions/receiving-and-responding#interaction-callback). Both commands respond inline. For deferred work, supply trusted TLS roots to the REST client before editing the reply or posting a followup.
