# Configuring pp-bank

```bash
pp-bank --config /etc/pp-bank/config.json           # runs until SIGINT or SIGTERM
pp-bank --config /etc/pp-bank/config.json --check   # reads the settings, exit 0 when they make a bank
```

`pp-bank` reads one JSON file, named by `--config <path>` or `PP_BANK_CONFIG`, then the environment over it
(pp-specs programs/bank DESIGN § 8: pp-node's operator shape). A key the file doesn't know is refused, so a misspelt
one never runs as a default. The settings that make the bank (its series, vault and periods) come from the file;
phase 3 reads the periods from the ledger instead.

```json
{
  "config_version": 1,
  "data_dir": "/var/lib/pp-bank",
  "network": "testnet",
  "http": { "host": "0.0.0.0", "port": 8443, "base": "/bank",
            "tls_cert": "/etc/pp-bank/fullchain.pem", "tls_key": "/etc/pp-bank/privkey.pem" },
  "status": { "bind": "127.0.0.1:18531", "token": "" },
  "mesh": { "udp_port": 443, "bootstrap_peers": [], "advertise_multiaddrs": [], "router_mapping": false },
  "tick_ms": 1000,
  "book": {
    "series": 7, "vault": 9, "cap": "500000", "least_deposit": "100", "hold_max_days": 30,
    "fees": { "transfer": 2, "hold": 1, "capture": 1, "release": 1, "refund": 1, "withdraw": 3, "move": 1 },
    "start_slot": 0, "period_slots": 3600, "deadline_slots": 600, "grace_slots": 600,
    "genesis_ms": 0, "slot_ms": 1000, "provider": ""
  }
}
```

| Key | What it is | Default |
|---|---|---|
| `data_dir` | The data folder (below). Required. | |
| `network` | The network `describe` names; not empty. | `testnet` |
| `http` | CALLS' HTTP binding: `POST <base>/<call>` on `host:port` (port 0: any free one). With `tls_cert` and `tls_key` (PEM files, both or neither) it is HTTPS, with the same bounds on each request; without them plain HTTP, for loopback or behind a front that terminates TLS. The files are read at the start. | `127.0.0.1`, 0, no base, HTTP |
| `status` | The operator's page (`/healthz`, `/status`, `/metrics`): `bind` as `host:port`, a bare port (loopback) or `off`; `token`, a bearer token every request carries (empty: none, on loopback only: off loopback a token is required). | `127.0.0.1`, any free port |
| `mesh` | The bank's mesh peer, where CALLS' Amp binding serves: `udp_port` (0: any free one), `bootstrap_peers` and `advertise_multiaddrs` (ADP multiaddrs), `router_mapping` (map the port on the router when its own address isn't reached), `reachability_probe`. It serves no mesh service and is a punch target only. | port 0, no peers, no mapping, probe on |
| `tick_ms` | How often the releases signed ahead are applied without a call. | 1000 |
| `book.series`, `book.vault` | The series' and the vault's ledger account numbers. Required. | |
| `book.bond` | The bond's ledger account number, which `pp-bank setup` makes; set it with the series and the vault, as their terms name it. | 0 |
| `book.cap`, `book.least_deposit`, `book.fees` | The limits `describe` states (policy, not API); amounts as numbers or decimal text. A call not in `fees` takes none. | 0 |
| `book.open_refs` | The deposit references an account may hold handed out and not yet credited; at it, `deposit_ref` hands back the oldest open one (`describe` states it). Above 0. | 4 |
| `book.hold_max_days` | The longest a hold lives: a `hold` whose `expiry_slot` is further than this past the bank's clock is refused when it is placed (`describe` states it in slots, `hold_max_slots`). 1 to 365. | 30 |
| `book.start_slot`, `book.period_slots`, `book.deadline_slots`, `book.grace_slots` | The series' terms, in the network's slots; `period_slots` above 0, each at most 2^40 (the series program's own bound). They must equal the series' terms on the ledger exactly: nothing checks them until phase 3 reads them from there, and a difference makes every period wrong. | 0 |
| `book.kept` | How many commitments the series keeps (its `kept` term, 1 to 1024): a leaf emptied, or moved away from, stays in the period's tree that many periods after its last change, so a challenge of its last statement can still be answered. It must equal the series' on the ledger; the anchor stops when it doesn't. | 30 |
| `book.genesis_ms`, `book.slot_ms` | Where slot 0 starts (Unix ms) and each slot's length; `slot_ms` above 0 and at most 3 600 000 (an hour). Bound to a ledger, they must be the chain's genesis time and slot length: `pp-bank setup` and the ledger link stop when the proven config says otherwise. | 0 |
| `book.provider` | The bank's provider, or empty. | empty |
| `ledger` | The chain the bank is bound to (absent: unbound, periods by the clock and no deposits, for tests and conformance runs). `relay`: the operator's own relay's Amp multiaddr with its PeerId (`/ip4/<ip>/udp/<port>/adp/<wire>/p2p/<PeerId>`), the one peer the bank reads the chain from; `genesis_hash`: the network's, 64 hex digits, checked against block 0 before anything else; `step_ms`: how often it reads. Bound, a period closes only once the deposits due in it are read, and entries wait `busy` until then. | absent; `step_ms` 2000 |
| `ledger.account` | The bank's ledger account, which the operator makes with pp-ledger's tools before `pp-bank setup`: keyed by the bank's ledger key alone (the setup prints it), it pays for the series, the vault and the bond, their rent and the bank's records. | 0 |
| `ledger.rent_weeks` | How many weeks beyond what the series needs the setup, and then the ledger link, pay the program accounts' rent ahead; at most 520. | 4 |
| `setup` | What `pp-bank setup` makes the vault and the bond with, fixed once made (projects/ledger DESIGN § 2): `stake`, what the bond holds (above 0; a bond found made, still open, that holds another amount is a stop); `check_window_slots` and `release_delay_slots` (0: the network's least); `prover_share`, a prover's part of a slash in parts in 10 000 (absent: the network's most); `rent_periods`, each distribution's rent (0: the network's least); `late_fee`, a day late's cost in parts in 10 000 of the stake (0: the network's least); `deposits_kept` and `payouts_kept`, the vault's rings. The bank itself reads none of it. | rings 4096, the rest the network's |

## The environment

| Variable | Over |
|---|---|
| `PP_BANK_CONFIG` | the file to read, when `--config` names none |
| `PP_BANK_DATA_DIR` | `data_dir` |
| `PP_BANK_NETWORK` | `network` |
| `PP_BANK_HTTP_HOST`, `PP_BANK_HTTP_PORT` | `http.host`, `http.port` |
| `PP_BANK_HTTP_TLS_CERT`, `PP_BANK_HTTP_TLS_KEY` | `http.tls_cert`, `http.tls_key` |
| `PP_BANK_MESH_UDP_PORT` | `mesh.udp_port` |
| `PP_BANK_STATUS` | `status.bind` (`off` turns the page off) |
| `PP_BANK_STATUS_TOKEN` | `status.token` |
| `PP_BANK_LEDGER_RELAY`, `PP_BANK_LEDGER_GENESIS_HASH` | `ledger.relay`, `ledger.genesis_hash` (either one binds the bank) |

A value that isn't what its variable takes stops the start, as a bad file does.

## The data folder

| Path | What it holds |
|---|---|
| `pp-bank.lock` | Held while the bank runs: a second process on the same folder exits. |
| `keys/transport.seed` | The transport identity's seed (hex): its PeerId is the bank's audience, which every call is signed for. |
| `keys/receipt.seed` | The receipt key's seed, fixed for its bond's life (rotating it is a new series, vault and bond). |
| `keys/account.seed` | The bank's own account's seed: the key and chain state of the leaf its fees go to. |
| `keys/ledger.seed` | The bank's ledger account's seed: it signs the commitments, payouts, answers and rent, and moves no reserves (they are in the vault). The chain names its key as the series' owner, so a lost one is made again and the bank then refuses to bind to a series it doesn't own: restore it. |
| `journal.sqlite` | The journal, written before each answer; the bank rebuilds from it at each start. |

The folder is the owner's alone (0700): the journal holds every account's balance and history. The seeds are made on
the first start, owner-only, and never over an existing file. Once the journal exists a missing seed stops the start
rather than being made again: the journal's accounts and receipts name the old keys, so restore the file from a
backup. The ledger seed is the exception: the chain names its key, so it is made again, and the bank refuses to bind
to a series another key owns until the old one is restored. A seed others can read stops the start too (`chmod 600` it), as does a path the system can't check. Back up
`keys/` once, and the journal as it grows.

On Windows these modes set no ACL: give the data folder an ACL that admits only the account the bank runs as.

Plain HTTP on an address other than loopback is logged as a warning at the start: answers carry balances, so it
belongs behind a front that terminates TLS, or set `http.tls_cert` and `http.tls_key`.
