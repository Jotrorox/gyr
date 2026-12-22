# HTTP for Preview 2 guests

The Gyr host implements the synchronous [WASI HTTP 0.2 types](https://github.com/WebAssembly/wasi-http/blob/v0.2.8/wit/types.wit)
and [incoming and outgoing handlers](https://github.com/WebAssembly/wasi-http/blob/v0.2.8/wit/handler.wit).
It uses the context's bounded byte storage and WASI streams. No socket,
DNS request, or TLS connection is opened. The host supplies the requests
and responses a guest can exchange.

## Provision a response for an outgoing request

```gyr
use wasm
use wasm.wasi

fn run(binary: &[u8]) -> Result<u32, wasm.Error> {
    var c = wasi.create()
    let headers = [wasi.HttpField { name: "Content-Type", value: "text/plain" }]
    let empty: [wasi.HttpField; ..1] = []
    wasi.http_response(&mut c, &wasi.HttpResponse {
        method: "GET", scheme: "https", authority: "example.test", path: "/message",
        status: 200, headers: &headers, trailers: &empty, body: "hello"
    })?
    wasi.run_preview2(&mut c, binary, &wasm.DEFAULT_LIMITS)
}
```

A matching request consumes one registration. Multiple registrations for
the same destination are served in order. The method and path, including
the query, match exactly. Scheme and authority use ASCII case-insensitive
comparison. An omitted scheme defaults to HTTPS and an empty path to
`/`. A missing authority yields `HTTP-request-URI-invalid`. An unlisted or
exhausted destination yields `HTTP-request-denied`.

The guest can write a request body and finish it with trailers. Responses
are available immediately. Request timeout options round-trip without
introducing a network delay. Header names are case-insensitive, while
field enumeration preserves spelling, order, and duplicates.

## Run an incoming handler

Pass an explicit request to `wasi.handle_preview2`. It accepts a proxy
component exporting `wasi:http/incoming-handler@0.2.x#handle` or the
corresponding core module. A bare core export called `handle` also works.

```gyr
let empty: [wasi.HttpField; ..1] = []
let request = wasi.HttpRequest {
    method: "POST", scheme: "https", authority: "example.test",
    path: "/echo", headers: &empty, trailers: &empty, body: "hello"
}
let result = wasi.handle_preview2(&mut c, binary, &wasm.DEFAULT_LIMITS, &request)?
let body = wasi.http_response_body(&c, &result)
let first_header = wasi.http_response_field(&c, &result, false, 0)
```

Read `result.status` for the HTTP status. For a guest-provided HTTP error
the status is zero and `result.error_code` contains the WIT variant index.
`result.error_number` and `wasi.http_response_error(&c, &result)` expose
optional numeric and text payloads. The field accessor takes a boolean
selecting trailers and a zero-based index. It returns `None` at the end.
Use the originating context for all accessors. The guest can transfer its
outparam before writing the body, but it must finish any acquired output
body and drop its stream. Invalid resource handles, reuse, and missing
responses trap.

Each context permits 1,024 message and option records and 4,096 field
entries, including replacements and clones. Bodies and metadata count
toward the context's storage and I/O limits.

## Regression tests

Run `build/gyr test --locked lib/wasm/test_http/tests`. The suite includes
a proxy component built from [proxy.wat](test_http/tests/proxy.wat) with
the [0.2.8 WIT package](https://github.com/WebAssembly/wasi-http/tree/v0.2.8/wit).
To rebuild the fixture from the repository root with `WIT` set to the
package's `wit` directory, use

```sh
wasm-tools component embed "$WIT" lib/wasm/test_http/tests/proxy.wat -w proxy -o build/proxy-core.wasm
wasm-tools component new build/proxy-core.wasm -o build/proxy-component.wasm
wasm-tools strip -a build/proxy-component.wasm -o lib/wasm/test_http/tests/proxy.wasm
build/gyr test lib/wasm/test_http/tests
```

## Answer a live request

An instance can suspend on a guest request while the host performs I/O.
Grant a single exact route with an opaque host ID before calling the guest.

```gyr
wasi.http_grant(&mut p, "GET", "https", "example.test", "/api", 27)?
```

The grant matches and is consumed just like a provisioned response. When
the guest first reads its future, the running call yields
`wasi.Step.Http(27)`. Read the request with `wasi.http_exchange(&p)?`.
The method, authority, scheme and path are the host's granted values.
The body and `wasi.request_field(&request, trailers, index)` expose guest
bytes. Copy what asynchronous work needs. Choose the upstream from the
host ID and apply your own header, timeout, size and redirect policy.

Resume with `wasi.http_resume(&mut p, &app, status, headers, trailers, body)?`
and keep handling steps until `Step.Done`. Use `rift.http_resume` on a
`rift.Plugin`. An ungranted request gets the ordinary WASI denial without
a host step. The runtime opens no connections on its own.

The [dynamic grant test](test_http/tests/http.gyr) uses
[client.wat](test_http/tests/client.wat). Its world imports
`wasi:http/types@0.2.12` and `wasi:http/outgoing-handler@0.2.12` and
exports `request: func() -> u32;`. To rebuild, put those three declarations
inside `package demo:http; world client { ... }` with the WASI 0.2.12
packages in `deps`, then follow the component commands above using
`client` for the world and file names.
