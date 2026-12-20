# WebSocket conformance with Autobahn

[peer.gyr](peer.gyr) runs as a Gyr client and server against the
[Autobahn Testsuite](https://github.com/crossbario/autobahn-testsuite).
The runner calls the same factories as `wstest` so it can bind only to
IPv4 loopback on OS-assigned ports. It runs one connection per case and
checks the suite's JSON results for both roles. The normal Gyr build
and tests have no dependency on Autobahn.

The suite uses Python 2.7. Use a disposable, isolated environment for
this test dependency. With `PYTHON2` pointing to its interpreter and
pip 20.3.4 installed, run the following from the repository root.

```sh
export PYTHON2=/path/to/isolated/python2.7
"$PYTHON2" -m pip install setuptools==44.0.0 wheel typing incremental==16.10.1
"$PYTHON2" -m pip install autobahntestsuite==25.10.1
REPORT_DIR=build/autobahn sh test/ws/autobahn/run.sh build/gyr
```

The default run selects all 517 cases in version 25.10.1 with compression
off. In each role, 298 cases exercise the base protocol, three are
informational and 216 offer compression. Autobahn calls a declined
extension `UNIMPLEMENTED`. The runner checks closing behavior even on
these cases. A missing case, non-strict result, wrong status code or
unexpectedly unclean close fails the run.

With compression enabled, every selected compression case must run. This shorter
selection covers all five fixture types, large and fragmented messages,
and all seven negotiation profiles.

```sh
export WS_DEFLATE=1
CASES=12.1.1,12.2.1,12.3.1,12.4.1,12.5.1,12.1.10,12.1.11,13.1.1,13.2.1,13.3.1,13.4.1,13.5.1,13.6.1,13.7.1 \
    sh test/ws/autobahn/run.sh build/gyr
```

Omit `CASES` to run the full compression matrix with `WS_DEFLATE=1`.
Allow time for thousands of messages and several GiB of data per role.
`TIMEOUT` sets the limit in seconds per role, by default 1800.
`REPORT_DIR` preserves HTML, JSON and logs in a fresh subdirectory
for each invocation. Without it the runner removes the reports on exit.
