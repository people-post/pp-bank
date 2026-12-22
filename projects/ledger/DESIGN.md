# The ledger binding — design

**Status:** proposed (phase 3 of pp-specs programs/bank DESIGN § 10). The bank on pp-ledger's programs: its series,
vault and bond; deposits credited once final; a tree committed each period; withdrawals and returns paid out by the
vault; each account's proof; challenges answered. It builds on a test chain with the programs switched on, as
pp-ledger's L1 smoke does; a public network waits for pp-ledger's pg8. Until pg8 the programs' terms, call arguments
and storage may still change in place (pp-ledger tells the bank first); only the shared formats are frozen.

The rules this follows are pp-specs': DESIGN § 4 (deposits and withdrawals), § 6 (checking a bank: anchors, the
bond, a late bank, the vault), § 8 (running `pp-bank`), FORMATS § 6–§ 8, and pp-ledger's PROGRAMS § 9.2–§ 9.6 for the
programs' bytes. This text says how `pp-bank` does them, and what it must get right that those texts leave to it.

## 1. Pieces

Each is one state, one reason to change, and testable alone. Time and the chain are handed in (CS028): no piece reads
a clock or opens a connection of its own.

| Piece | What it is |
|---|---|
| `programs/` adapters | One file per program (series, vault, bond, challenge): the bank's values to pp-ledger's formats and back, and each record built with pp-ledger's operation library (`programCreate`, `programCall`). The only place the programs' bytes appear, so a change before pg8 lands in one file. |
| `ChainView` | What the bank reads from the chain, behind an interface: a block by height, the status (`finalizedHeight`, equivocation, a takeover under way), a program account (its terms and state), submit a record. Its one implementation is pp-ledger's client over Amp to the bank's **own relay**, with the client's checks (below); tests give it a test chain. |
| `Follower` | Follows blocks in order from the height it holds, as pp-ledger's SERVICE_API says a service does: each block links to the last hash it holds, a rewind above the finalized height walks back, and a rewind of a final block, an equivocation or a takeover **stops** it for the operator. It picks out what concerns the bank (deposits into its vault, payouts, challenges against its series and bond) and hands each to the engine as an effect once final. Its position (height, hash) is written in the same transaction as the effects that came from it. |
| `Anchor` | At each period's end: every leaf brought to it, the period's tree built (FORMATS § 6), the cover checked, the series' `commit` submitted, and the tree kept for the series' `kept` periods. |
| `Payouts` | What the vault still owes: withdrawals (`withdraw` with the debit's statement) and returns (`return`), each proposed once its commitment exists, and followed to `Paid` or refused. |
| `Answers` | Every challenge against the bank's series, answered from the kept trees and the journal within its answer window. |
| `Setup` | The operator's command line for the chain: make the series, the vault and the bond (in that order, PG047), keep their rent ahead, the final commitment, drain and close the vault, release the bond. |

The engine stays as it is: `Book` decides and applies, the `Journal` keeps effects, the `Standby` follows. Phase 3
adds effects (a reference issued, a deposit seen and credited, a commitment made, a payout proposed and paid, a
challenge answered) and the pieces above, which run only on the primary.

## 2. Rules

- **Your own relay, pinned.** The bank reads the chain only from a relay its operator runs, started with the network's
  genesis hash, and checks block 0's hash itself (SERVICE_API § Trust). A wrong genesis stops it before anything else.
- **Proven reads for money.** What decides money is checked, not taken on the relay's word, as `pp-client` checks it:
  the blocks the follower credits from, under the signed tip and the beacon's authority trail (`checkBlocksUnderTip`);
  and a program account (the series, the vault, the bond, a challenge) by its account proof against a checked block
  (`verify::checkAccountProof`), its attachment hashing to the proven `attachmentHash`. The account read alone
  (`ACCOUNT_GET`) is for display. So a relay that is wrong, or not the operator's, can stop the bank but not move its
  money.
- **Final before credit** (BA018). A deposit in a block above the finalized height is shown as pending in `balance`
  and moves nothing. It is credited by an effect only once its block is final, so a rewind above finality has nothing
  to undo: the follower drops what it saw above the new tip and sees it again, or not.
- **Stop, don't guess.** A rewind of a block at or below the finalized height last read, an equivocation, or a
  takeover with a cutover stops the follower, the anchor and the payouts; the calls go on (a withdrawal still lowers
  its leaf and waits as owed). `/status` says why, and the operator restarts them. Nothing is credited or committed
  across a stop.
- **References are journaled.** `deposit_ref` writes the reference it hands out, with its account, as an effect,
  since a reference can't be opened by anyone but its account: the follower credits a deposit only by a reference in
  the journal. An account has at most a few unused references open (a policy number in `describe`), so the calls can't
  grow the journal without paying in.
- **A deposit is always accounted for.** Every final deposit into the vault is, in its due period (the first that
  starts after it is final), either credited to the account its reference names, up to the cap, with a `return` of
  the rest, or returned whole to its sender when its reference is none of the bank's. What is credited and what is
  returned add up to the deposit, never more: the vault lets a `credited` challenge claim what is left after returns,
  so a deposit credited and also returned would leave the commitment short and the series unable to commit. The
  return goes before the due period ends (after it, the series can't commit), and the commitment's `deposits` count
  then covers every deposit final before its period started, as PG047 requires. A `return` is refused once the series
  is `closed` or `missed`, so none is left for then.
- **The tree is rebuilt, not trusted.** A period's tree comes from the journal alone, by the same code, so a restart or
  a standby rebuilds the one it committed. Before a commit, and after one is included, the bank checks its tree's root
  against the series; a mismatch stops the anchor.
- **Cover before commit.** The anchor reads the vault (`held`, the payouts owed) and refuses to submit a commitment the
  ledger would refuse (its total above `held` less the payouts it covers): an alarm, not a retry.
- **Every record once, and known.** Every record the bank sends (a commitment, a payout, a return, an answer, rent)
  carries an idempotency id and a bounded window (`validationTsMin`, `validationTsMax`, within the network's maximum
  span); without an id the chain checks neither. The bank keeps each record's signed bytes until it is settled, sends
  those same bytes again until one is in a block (a later copy is refused as a duplicate: done, once), and counts it
  dead once its window's last slot is past without it. Only then does it build another.
- **A commitment names its period.** The series takes a commitment only for its `next` period (pp-ledger adds the
  period to `Commit`, refused unless it is `next`), so a repeated or late record can't be taken for a later period.
  The anchor builds a commitment for `next` as read at the tip; a restart or a standby taking over reads it first.
- **Payouts are idempotent by their authorization.** A withdrawal's payout is the vault's for one authorization; the
  bank proposes it until the vault holds it, and records `Paid` or the destination's refusal (it stays owed until the
  owner redirects it).
- **Answer early, and say when it can't.** A challenge is answered as soon as it is final, well inside its answer
  window. One the bank can't answer from its own journal (a forged receipt, a debit it has no authorization for) is
  left unanswered on purpose and raised to the operator: answering falsely is not possible, and the challenge is right.
- **Rent and fees ahead.** The series, vault and bond keep their rent weeks ahead (FORMATS § 7), and the bank's ledger
  account enough for its records' fees; `/status` and `/metrics` show both, with an alarm well before either runs out.
- **The ledger key.** The bank's ledger account (commitments, payouts, answers, rent) has a seed of its own in the data
  folder, like the receipt and account seeds, made once and never replaced. It moves no reserves: they are in the
  vault.
- **Periods from the chain.** In phase 3 the series' terms (`startSlot`, `periodSlots`, deadline, grace) are read from
  the series on the ledger, not the configuration; the configuration's `book.*` must equal them, and `--check` says
  when they don't.

## 3. The hard cases

What first use must not find open:

1. **A deposit seen, then rewound** (above finality): never credited, so nothing to undo; shown pending, then not.
2. **A final block rewound** (the emergency): everything stops for the operator; the bank credited only final
   deposits, so its books are right for the chain it followed, and the operator decides with the network's operators.
3. **A deposit with no reference of the bank's**, or one of an account that has since closed: returned whole.
4. **A deposit past the cap**: credited up to it, the rest returned (BA007, BA019); into an account already past it,
   returned whole.
5. **A crash between a commit's submit and its journal record**: on start the anchor reads the series; a period
   committed with its own root is recorded, another root stops it. A record still pending is sent again as the same
   bytes, never rebuilt, until it is in or its window is past (§ 2).
6. **A crash between a withdrawal's debit and its proposal**: the debit's effect records the payout as owed; the
   payouts propose every owed one on start.
7. **A refused payout**: stays owed; the owner's redirect is followed from the chain.
8. **The standby takes over** mid-period: it has every effect, so the same tree, the same owed payouts and the same
   follower position; the commit and the payouts are idempotent on the chain.
9. **A challenge while the bank is down**: answered on start if the window is still open; the standby answers it if
   the primary is gone. An answer window missed is a slash, so the alarm comes at half the window.
10. **The bank's own leaf** (its fees) is a leaf like any customer's: in the tree, covered, withdrawn by its own
    authorization.
11. **A late commitment**: still accepted within the grace for a fee the bank pays (PG024); `/status` shows late, and
    the anchor keeps trying until it is in or the grace ends (then the bank is `missed`, and slashable).
12. **Closing**: the final commitment, the release delay and the check window with no challenge open, then drain,
    `pay` and `refund` of what is still owed, then the bond's release, all from the command line, each step refused
    until the chain allows it.

## 4. Tests

- Each adapter: the bank's values encode to bytes pp-ledger's decoders take and back, and a record the operation
  library builds is one the chain's handlers accept.
- `Follower`, `Anchor`, `Payouts` and `Answers` against a `ChainView` of a test chain: pp-ledger's test-chain target,
  one process with the programs on from genesis and a step to make the next block, which pp-ledger builds after its
  pricing work; until then a scripted `ChainView` for the units, and the L1 smoke's way (pp-ledger's binaries,
  `op programs-on`) for one end-to-end script.
- End to end on the test chain: open, deposit, credited once final, transfer, commit, withdraw, paid after the check
  window; a deposit past the cap and one with an unknown reference, returned; a challenge of each kind, answered; a
  rewind above finality; a restart and a standby takeover at each step's edge; the close.
- The calls' vectors for `deposit_ref` and `withdraw` join pp-specs' next batch once a customer's round trip passes
  (pp-specs CURRENT_STATE).

## 5. Steps

One branch and one PR, a commit per step, draft until the end-to-end passes:

1. The adapters and `ChainView`, with the ledger seed.
2. The follower, the references journaled, deposits credited once final, the cap's returns.
3. The anchor: trees kept, cover, commit.
4. The payouts: withdrawals and returns proposed and followed.
5. `proof`, and the answers.
6. The setup and close on the command line, rent and fee alarms in `/status` and `/metrics`.
7. End to end on the test chain.

## 6. Asks and open points

- **pp-ledger** (answered 2026-12-22): the test-chain target, after its pricing work; `Commit` gains its period,
  refused unless it is `next` (a PG decision, in place, since the series isn't frozen); records are settled by their
  idempotency id and window (§ 2); program accounts are read with their account proof, `ACCOUNT_GET` alone for
  display; a vault `return` checks no reference, so a whole unknown deposit can go back, before its due period ends.
- **Open:** who keeps a customer's last proof after a bank fails, and deriving `refNonce` from the identity seed so a
  restored identity can open an uncredited deposit, stay with the watcher's design (pp-specs CURRENT_STATE).
