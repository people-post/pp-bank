# The engine — design

**Status:** building (phase 2 of pp-specs programs/bank DESIGN § 10). The engine is the journal, the receipts, the
accounts and holds, and the calls that move money, as pp-specs contracts/bank CALLS and FORMATS define them. Deposits,
payouts, commitments and the ledger come with phase 3, and the host (`pp-bank`, run like a node) after this.

## 1. Pieces

Each is one state, one reason to change, and testable alone. Time is handed in (CS028).

| Piece | What it is |
|---|---|
| `Periods` | The series' terms (pp-ledger `Terms`: `startSlot`, `periodSlots`) and the slot clock (the network's genesis time and slot length): a time's slot and period, a period's start. Configured in phase 2, read from the series on the ledger in phase 3. |
| `OwnedLeaf` | One owned leaf across periods (FORMATS § 6): its ids, its chain state and the period it is at, `amount`, `debited`, `lastAuth`, the period's credits, `creditedBefore`, `content`. Brought to a later period, it takes the next states' key, keeps its amount, `debited` (a running total along the chain: pp-ledger reads a later leaf below an earlier one's `debited` or floor as a fault) and `lastAuth`, and starts with no credits, `creditedBefore` its `amount + debited`. |
| `Book` | The bank's state: the accounts (key, leaf), the holds (by `seq`: leaf, parties, expiry, the release signed ahead), the bank's own leaf, the journal's head, the idempotency index, what each movement credited and its refunds so far. It **decides** a call (checks it and gives an effect, changing nothing) and **applies** an effect. |
| `PeriodTree` | A closed period's tree (FORMATS § 6): its statement leaves, then its balance leaves, by key. The anchor commits it, an answer opens it, `proof` shows an account its leaves in it; its root, total and depth are taken once at the close, for `anchors`. |
| `Records` | The ledger records the bank sends (projects/ledger DESIGN § 2): each one's id derived from what it is for (its kind and object), and in `Book` the ones pending, with their signed bytes, and the ones in a block. A record is an effect before its first send and settled once (in a block, or dead with its window past); one is never rebuilt beside a pending one, nor sent again once in. The bytes are opaque here. |
| `Journal` | SQLite: the log of effects, each written in one transaction before its answer; replayed into a `Book` at start; read from a position for a standby. |
| Deposit references | In `Book`: each reference handed out (CALLS `deposit_ref`), with its account and nonce, kept as an effect before it is answered, so a deposit under it is always credited (projects/ledger DESIGN § 2). The same nonce answers the same reference; at `open_refs` references handed out and not yet credited, the oldest of them comes back with its own nonce. |
| Deposits and closes | In `Book` (phase 3, projects/ledger DESIGN § 2): a final deposit read from the vault, the next by number, is one effect with its record, credited up to the cap to the account its reference names and the rest to return (all of it when the reference is none of the bank's); its credit is an entry the journal indexes. With `closesByChain`, a period closes only by a close effect, once the vault was read at or after its start and every deposit due before it is accounted for; until then the book stays in it and calls that write an entry are `busy` with `retry_after_s`. |
| `Standby` | Fed the primary's journal record by record, in order: its own journal and book. Told to, it takes over as a `Bank` over its journal. The feed's transport is the host's. |
| `Bank` | The calls: CALLS' check order (sign version through the call's own rules), decide, write, apply, answer. It holds the receipt key and signs each leg's statement once, when the effect is decided. |

## 2. Rules

- **Decide, then apply.** Every change is an effect: an account opened, or an entry with its legs, each leg's leaf and
  credit, and its signed statements. Live calls, a restart's replay and a standby all apply effects, so they reach the
  same state by the same code. Only `decide` checks anything. The journal keeps effects, not requests, so a replay
  never needs the code that decided them.
- **One writer.** A `Bank` and its `Journal` are one process's. A standby applies the effects it is fed, and takes
  over by opening its own journal as a `Bank`.
- **Leaves move to a period lazily.** A leaf is brought to the current period when a call touches or reads it. No
  entry is written for a new period: a leaf's statement is per entry, and a period's tree (phase 3) reads every leaf
  brought to its end.
- **The release signed ahead** is applied by `Bank::tick`, which the host calls at each period's start, and before
  any other entry on that hold's leaf in the first period after its expiry, if nothing was captured. After that period
  it is dropped (CALLS § Calls that lower a leaf).
- **A hold's end** is its payer's, judged by the bank's clock (pp-specs outside-time, rule 2b): when it is placed,
  its `expiry_slot` is at most `hold_max_slots` past the slot the bank's clock is in (the operator's
  `book.hold_max_days`, 30 by default), else `invalid_request`. The chain judges the payer's own lowering at its
  block's slot; the bank's clock decides only what the bank does before.
- **The bank's own leaf** is a claimable leaf of the bank's own account key, from a state the bank derives from its
  seed. Each call's fee is a credit to it, `0x01 ‖` the authorization's id, so its leg is in the entry (FORMATS § 4).
- **Idempotency** (BA004): an account's key maps to the hash of the call's name and its own fields, and to its entry.
  The same fields answer the stored receipt again, with the statements signed the first time; other fields are
  `key_reused`.
- **A receipt** goes to each account party to a leg: an account's own leaf, and both parties of a hold's leaf. The
  bank's own leaf's legs are the bank's.
- **Limits are policy** (DESIGN § 8): the fees per call, the cap and the least deposit come from the configuration and
  `describe` states them. The cap counts only deposits (BA019): no call is refused for it, and a payment in may take a
  balance past it.

## 3. Not yet

Deposits are credited by the ledger follower in phase 3, which credits one past the cap up to it and returns the rest;
until then a test's deposit past the cap is not credited. In phase 2, only tests give `Book` a deposit's effect: no
host credits money the ledger hasn't paid into the vault. Withdrawals lower the leaf and record the payout as owed;
proposing it to the vault is phase 3. The proof, the anchors and `settle` come with phases 3 and 4.
