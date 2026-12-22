# The host — design

**Status:** building (phase 2 of pp-specs programs/bank DESIGN § 10, after the engine). The host is `pp-bank` run
like a node for one purpose (BA014): the engine's bank behind CALLS' two bindings, with pp-node's operator shape.

## 1. Pieces

| Piece | What it is |
|---|---|
| `Teller` | Where both bindings hand in their calls: one at a time to the engine's `Bank` (the one writer), at the time the host's clock gives. Phase 3's ledger follower reaches the bank through it too, between calls. |
| `Ticker` | Ticks the teller on a thread of its own, so the releases signed ahead are applied soon after their period starts even when no call comes. |
| `HttpBinding` | `POST <base>/<call>`, the request's JSON as the body, the answer's status and JSON back (CALLS § Bindings), on pp-cpp-core's `pp::http` with a bound on each request's size and time. HTTPS on `pp::http`'s TLS server, with the same bounds, when the settings name a certificate and key. |
| `StatusPage` | The operator's page on pp-cpp-core's status server: `/healthz`, `/status` (the build, the audience, the journal's last position) and `/metrics` (the process's metrics and `pp_bank_journal_last`), loopback unless the operator exposes it, with a bearer token when set. It answers nothing a call would. |
| `BankNode` | The bank's mesh peer (BA014): pp-cpp-mesh's host as a serving node with no mesh service and `punch_introducer` off, so it carries no one else's traffic. Its key is the transport seed's, so its PeerId is the audience; the Amp binding serves on it, and the mesh's operator metrics join `/metrics`, the bank's protocol counted as `bank`. |
| `Host` | The pieces started together, in order (the data folder and its lock, the bank, the teller and ticker, HTTP, the mesh peer with the Amp binding, the status page), stopped in reverse; a piece that fails stops those before it. `pp-bank`'s main (`src/app`) loads the settings, starts a `Host` and stops it on SIGINT or SIGTERM. |
| `HostConfig` | The binary's settings: one JSON file, then the environment over it; an unknown key is refused ([docs/CONFIGURATION.md](../../docs/CONFIGURATION.md)). |
| `DataFolder` | The data folder: its lock (one process per folder), the four seeds (transport, receipt, the bank's own account, made on the first start and never again once the journal exists; and the ledger account's, which the chain names, made when missing), the journal. `openBank` makes the bank from it and the settings. |
| `AmpBinding` | `/pp/rpc/bank/1.0.0` on pp-cpp-amp's request/reply server: one channel per call, `{ "call", "request" }` in, the answer out, then the close. It serves only on a node whose PeerId is the bank's audience, and runs the calls on a thread of its own, never on the node's io lane. |

## 2. Rules

- **The engine knows no transport.** `Bank::handle(call, body)` is its port; the binary binds HTTP, Amp and the mesh
  to it, and only the binary's build brings them (`PP_BANK_BUILD_BINARY`).
- **The binary's own.** The pieces are the binary's internals (`src/host/include/`, no `pp::` alias, nothing
  installed), not a library another project links. pp-bank's surface is the contract and the engine; a host for
  another project (a friends' bank as an add-on, BA013) asks for its need, and gets the smallest shape that meets it.
- **The bank answers, the bindings carry.** A binding never checks a call: an unknown name goes to the bank, which
  answers `unsupported`. Only the Amp envelope is the binding's, and one that isn't `{ "call", "request" }` with an
  object for the request answers `invalid_request`.
- **No local copies.** The environment overrides and the status server (`/status`, `/metrics`) are pp-cpp-core's
  product capability's, and the mesh's numbers pp-cpp-mesh's; the host takes them at those releases.

## 3. Not yet

- **Certificate reload:** the PEM files are read at the start; a renewed certificate takes a restart (pp::http's
  `update_certs_pem` could take it live).
- **`watch`:** a held Amp stream; the bank answers `unsupported` until it has one.
- **Secrets in memory:** the four seeds and the receipt secret key stay in plain strings for the process's life; they
  are not yet held in locked, wiped memory.
