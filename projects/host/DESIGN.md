# The host — design

**Status:** building (phase 2 of pp-specs programs/bank DESIGN § 10, after the engine). The host is `pp-bank` run
like a node for one purpose (BA014): the engine's bank behind CALLS' two bindings, with pp-node's operator shape.

## 1. Pieces

| Piece | What it is |
|---|---|
| `Teller` | Where both bindings hand in their calls: one at a time to the engine's `Bank` (the one writer), at the time the host's clock gives. Phase 3's ledger follower reaches the bank through it too, between calls. |
| `Ticker` | Ticks the teller on a thread of its own, so the releases signed ahead are applied soon after their period starts even when no call comes. |
| `HttpBinding` | `POST <base>/<call>`, the request's JSON as the body, the answer's status and JSON back (CALLS § Bindings), on pp-cpp-core's `pp::http` with a bound on each request's size and time. HTTPS on `pp::http`'s TLS server, with the same bounds, when the settings name a certificate and key. |
| `StatusPage` | The operator's page on pp-cpp-core's status server: `/healthz`, `/status` (the build, the audience, the journal's last position; with a ledger, the link's relay, its stop, the deposits pending, the next deposit, the first open period, the ledger account, what the records wait for, the records pending and the refused ones, the records the chain refused by name while the bank's check passes them (`disputes`), the block final by the chain's rule and the relay's word for it, the follower's block, the challenges open and the alarms on them, how far the series, the vault and the bond are paid for rent, the ledger account's balance and the rent alarms, and whether the bank is closed) and `/metrics` (the process's metrics, `pp_bank_journal_last`, and with a ledger `pp_bank_ledger_stopped`, `pp_bank_deposits_pending`, `pp_bank_ledger_read_errors`, `pp_bank_records_pending`, `pp_bank_records_refused`, `pp_bank_challenges_open`, `pp_bank_challenge_alarms`, `pp_bank_ledger_balance`, `pp_bank_rent_alarms`, `pp_bank_closed`), loopback unless the operator exposes it, with a bearer token when set. It answers nothing a call would. |
| `BankNode` | The bank's mesh peer (BA014): pp-cpp-mesh's host as a serving node with no mesh service and `punch_introducer` off, so it carries no one else's traffic. Its key is the transport seed's, so its PeerId is the audience; the Amp binding serves on it (the setup starts it serving nothing), and the mesh's operator metrics join `/metrics`, the bank's protocol counted as `bank`. |
| `Host` | The pieces started together, in order (the data folder and its lock, the bank, the teller and ticker, HTTP, the mesh peer with the Amp binding, the ledger link, the status page), stopped in reverse; a piece that fails stops those before it. `pp-bank`'s main (`src/app`) loads the settings, starts a `Host` and stops it on SIGINT or SIGTERM. |
| `HostConfig` | The binary's settings: one JSON file, then the environment over it; an unknown key is refused ([docs/CONFIGURATION.md](../../docs/CONFIGURATION.md)). |
| `DataFolder` | The data folder: its lock (one process per folder), the four seeds (transport, receipt, the bank's own account, made on the first start and never again once the journal exists; and the ledger account's, which the chain names, made when missing), the journal. `openBank` makes the bank from it and the settings. |
| `AmpBinding` | `/pp/rpc/bank/1.0.0` on pp-cpp-amp's request/reply server: one channel per call, `{ "call", "request" }` in, the answer out, then the close. It serves only on a node whose PeerId is the bank's audience, and runs the calls on a thread of its own, never on the node's io lane. |
| `LedgerClient` | pp-ledger's client on the bank's own mesh peer (pp-ledger's `HostedAmpRuntime` over the node's Amp), its one peer the operator's relay by its PeerId, and the checked `ClientChainView` on it; the runtime closes after the client. The ledger key from its seed, for the pinned genesis. |
| `LedgerLink` | Phase 3's link to the chain (projects/ledger DESIGN), when the settings name a ledger: the `LedgerClient` on the bank's node; the deposits' `Binding`, then the `Answers` (first, for their deadlines, the follower's position ahead in memory between the journaled ones), the `Rent` (before the commitment, which needs it paid), the `Returns`, the `Anchor`, the `Payouts` and, once the bank is closing, the `Closing` (last; what it waits for is what the records wait for) signed with the ledger seed's key, stepped on a thread of its own. The ledger account is the series' owner, read from the chain: until the series is there the records wait, and an owner whose keys are not the ledger key alone is a stop. A record the chain refuses is counted and shown, an alarm (most likely a fee the ledger account can't pay). A doubt about the chain or the bank's ledger key stops the whole link, a piece's own doubt that piece alone (projects/ledger DESIGN § 2, "Stop, don't guess"); each holds until a restart and shows on `/status` (`stop`, `stopped`); a failed read is logged, counted and tried again at the next step, the other pieces stepping on. Each read waits at most 5 s (10 s for a block or an account): the relay is the operator's own, near. |
| `SetupRun` | `pp-bank setup` (projects/ledger DESIGN § 2, "Setup, step by step"): the data folder held (so the bank is stopped), the bank opened from its journal, the node serving no calls and the `LedgerClient`; the chain's `Setup` stepped every `ledger.step_ms`, its settlements journaled once final, each new thing it did or waits for said once. It ends done (0), at a stop (1, with why) or interrupted (3: a later run picks up). `pp-bank setup close [<period>]`, also with the bank stopped, journals the bank's closing with that period (by default the book's open one, the first the chain hasn't closed) and exits: 0, or 1 with why it is refused. |

## 2. Rules

- **The engine knows no transport.** `Bank::handle(call, body)` is its port; the binary binds HTTP, Amp and the mesh
  to it, and only the binary's build brings them (`PP_BANK_BUILD_BINARY`).
- **The binary's own.** The pieces are the binary's internals (`src/host/include/`, no `pp::` alias, nothing
  installed), not a library another project links. pp-bank's surface is the contract and the engine; a host for
  another project (a friends' bank as an add-on, BA013) asks for its need, and gets the smallest shape that meets it.
- **The bank answers, the bindings carry.** A binding never checks a call: an unknown name goes to the bank, which
  answers `unsupported`. Only the Amp envelope is the binding's, and one that isn't `{ "call", "request" }` with an
  object for the request answers `invalid_request`.
- **No chain read under the bank's lock.** A call never waits on the relay. Each step of the ledger link takes what
  to read from the book through the teller (no I/O), reads the chain holding nothing, and applies the read through
  the teller again. Only the link moves the book's deposits and periods, so the plan still holds when it applies; an
  apply whose first deposit is no longer the book's next is refused, a stop.
- **Settings bounded at every start.** Every start, the bank's and `pp-bank setup`'s, checks the settings' bounds
  before anything opens, refusing to start with the setting named: the series' slot numbers at most 2^40 each (the
  series program's own bound), `book.slot_ms` at most an hour, so a span in milliseconds never overflows, and
  `ledger.rent_weeks` at most 520. What only the chain shows, a found bond's stake, is the setup's to check.
- **Bound, or not.** With a ledger in the settings the book closes its periods by the chain (projects/ledger DESIGN
  § 2: an overdue period waits for a read, entries `busy`). Without one the bank runs as in phase 2, periods by the
  clock and no deposits: for tests and conformance runs, which hold no money.
- **A node's words, one clean line.** Text that carries what the chain or a node holds (a stop, a refusal, a read's
  error, a wait, an alarm) goes on `/status`, into the log and into setup's lines as one line of valid UTF-8 of at
  most 1024 bytes (pp-cpp-common's `LogOutsideText`); a log line puts the bank's own words before it.
- **No local copies.** The environment overrides and the status server (`/status`, `/metrics`) are pp-cpp-core's
  product capability's, and the mesh's numbers pp-cpp-mesh's; the host takes them at those releases.

## 3. Not yet

- **Certificate reload:** the PEM files are read at the start; a renewed certificate takes a restart (pp::http's
  `update_certs_pem` could take it live).
- **`watch`:** a held Amp stream; the bank answers `unsupported` until it has one.
- **A prompt stop with a read in flight:** pp-ledger's client has no way to drop a read it waits on, so stopping the
  host waits out the read's timeout (at most about 11 s). An ask of pp-ledger if a stop must be quicker.
- **Secrets in memory:** the four seeds, the receipt secret key and the ledger secret key stay in plain strings for the
  process's life; they are not yet held in locked, wiped memory. The copies made on the way to a key are wiped (the
  seed's bytes, the derived account seed, a key pair's secret once copied or unused), and the mesh's transport key is
  held by its signer alone.
