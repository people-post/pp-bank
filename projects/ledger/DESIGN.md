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
| `ChainView` | What the bank reads from the chain, behind an interface: a block by height, the status (the final block by the chain's rule under the checked tip, equivocation, a takeover under way), a program account (its terms and state), submit a record. Its one implementation is pp-ledger's client over Amp to the bank's **own relay**, with the client's checks (below); the hashes it has checked under the signed tip are kept as one linked run, two a height, so a new tip costs only its new blocks and a rewind only what is above the meeting point (§ 2, "Links at a bounded cost"). Tests give it a test chain. |
| `Follower` | Follows the final blocks in order from the height it holds, as pp-ledger's SERVICE_API says a service does: each block links to the last hash it holds, and since it reads none above the finalized height, a link that breaks there is a final block rewound; that, an equivocation or a takeover **stops** it for the operator. It picks out what the bank's programs hold no list of (the challenges opened by the bank's bond: its `challenge` calls' new accounts, each then proven by its own account) and hands each to the engine as an effect. Its position (height, hash) is written in the same transaction as the effects that came from it. |
| `Deposits` | Reads the deposits from the vault, not from blocks: the vault numbers each one in order with its sender, amount, slot and reference (`vault::depositAt`), and keeps its record until a commitment that counts it has stood its check window, so none the bank still has to credit or return is gone. From the proven vault, by number from the one it holds, each once final, its amount the record's `left` at that first read (only the bank's own returns lower it later); `vault::dueBefore(…, start of p, finalitySlots)` gives the count p's commitment must reach, the number the series checks. The number it holds is written in the same transaction as the effects from it, with each deposit's record, which a later read must still show (§ 3, case 2). Payouts are read the same way (`vault::payoutAt`). |
| `Anchor` | At each period's end: every leaf brought to it, the period's tree built (FORMATS § 6), the cover checked, the series' `commit` submitted, and the tree kept for the series' `kept` periods. |
| `Payouts` | What the vault still owes: withdrawals (`withdraw` with the debit's statement) and returns (`return`), each proposed once its commitment exists, and followed to `Paid` or refused. |
| `Answers` | Every challenge of the bank's bond, answered from the closed period of the commitment it copied (its tree rebuilt from the book and checked against the commitment) and the journal (the owner's last authorization, kept on the leaf), each answer checked by pp-ledger's own `answer` run over the proven bond and series before it is sent; what it can't answer raised with why. |
| `Setup` | The operator's command line for the chain (`pp-bank setup`): make the series, the vault and the bond (in that order, PG047), each checked first by the program's own `checkCreate` under every config in force and funded with its rent through what its series needs and `ledger.rent_weeks` beyond; and `setup close`, which journals the bank's closing (the steps after it are the link's `Closing`). The rent kept ahead after the setup is the ledger link's. |
| `Closing` | The steps after `setup close` (§ 2, "Closing, step by step"): the vault's `close` over the final commitment once it has stood its wait with no challenge open (its shard nodes from the bank's tree, a new id for each distribution), a `refund` of each deposit the final commitment doesn't count, then the bond's `release`; each journaled as a record, settled from what the vault and the bond show. |
| `Rent` | The rent kept ahead after the setup: for the series, the vault and the bond, how far each is paid and what its series needs, read under every config in force; a top-up from the ledger account when one is short of half `ledger.rent_weeks` ahead, journaled before its first send, settled past its window, done or dead and built again; the alarms for an account short and a ledger account running low. |

The engine stays as it is: `Book` decides and applies, the `Journal` keeps effects, the `Standby` follows. Phase 3
adds effects (a reference issued, a deposit seen and credited, a period closed, a record built and settled, a payout
withdrawn, the follower's step with the challenges it found, a challenge ended, the bank closing) and the pieces
above, which run only on the primary.

## 2. Rules

- **Your own relay, pinned.** The bank reads the chain only from a relay its operator runs, started with the network's
  genesis hash, and checks block 0's hash itself (SERVICE_API § Trust). A wrong genesis stops it before anything else.
- **Proven reads for money.** What decides money is checked, not taken on the relay's word, as `pp-client` checks it:
  the blocks the follower reads, under the signed tip and the beacon's authority trail, each block's records the ones
  its header's `txRoot` commits (`checkBlocksUnderTip`, which checks both since pp-ledger lib-v7.2.0: a block's hash
  covers its header only, so a relay could otherwise leave out a challenge to the bond); and a program account (the
  series, the vault and its deposits, the bond, a challenge) by its account proof against a checked block
  (`verify::checkAccountProof`), its attachment hashing to the proven `attachmentHash`. A proof is at the checked tip
  or above it (then the tip is read again), never below: a relay proves at its newest block, which holds the tip's
  block once the tip checks (it served it), so a proof below is old state served on purpose and the bank asks again;
  what a setup takes for now (its newest read's slot) is then the checked tip's slot. The chain's config (its slots,
  finality, fees, window and program parameters), with an update pending, comes from the same authority proof: block
  0's, as the pinned genesis hash checks it, then each admin-signed config update the proof carries, in force from the
  epoch after its block's, as pp-ledger's authority trail keeps it (`config()`, `pending()`), and only once the tip it
  was read for checks. No account holds it (the genesis account's attachment is its own). The relay's config read and
  its account read (`ACCOUNT_GET`) alone are for display. So a relay that is wrong, or not the operator's, can stop the
  bank but not move its money. A config update can be left out of a proof but not forged, as for the authority: the bank
  asks the operator's own relay.
- **A rotation the bank has seen bounds the old generation** (pp-ledger beacon-authority B038). A certificate for the
  next beacon generation that the relay's `STATUS` shows out of band, once it checks, is held by the view with the
  lowest verified tip of that generation (`STATUS.generationTip`, or any tip it reads). Both go to every authority trail
  the view builds, whatever a later `STATUS` shows, and are checked again under each, as a node re-checks what it holds:
  they drop when the certificate no longer checks (an admin set that no longer signs it, or a recovery pending, the
  admin set frozen), as on a node. They drop too once a later certificate replaces the held one, at the same generation
  one with a cutover replacing one without included (B039): the held pair is dropped first, and that one is then a stop
  as today. A tip of the old generation at or above that tip's height doesn't verify: a wait, never a stop. The read
  fails with a text that starts with the fixed word `waiting:`, so an operator or a monitor tells it from a transport
  failure (`/status` `last_error`), and is tried again each step; like any failed read it stops nothing and moves
  nothing (the last checked tip stays). A tip of the held generation that does not check fails the read the same way,
  each step while the relay serves it: a wrong relay can stop the bank's reads, as it can by other means, never move its
  money. The honest case heals by itself: the new beacon signed a tip below the block that commits it, and the bank goes
  on once that block is in. Both drop once a tip of the held generation checks (a block commits it); from there the
  generation of a checked tip never falls, the chain's own bound for a node (a committing block can't be rewound, bp2a)
  kept in memory: a tip of a lower generation (a relay still syncing, or one that leaves the committing block out of its
  proof) is the same `waiting:` read. That covers a rotation the bank only ever saw on chain as well. It is judged on
  the tip `STATUS` shows before anything is read under it, an equivocation included: nothing shown beside it is weighed,
  so a committed takeover's certificate, or evidence against the older generation, from a relay restored from before the
  commit, is no stop (a stop holds until a restart). Past it, an equivocation stops only when it is against the
  generation of the tip checked last or a later one; one against an older generation is ignored, as a node ignores
  evidence against a superseded generation. The checked generation judges it, never the one of the tip `STATUS` shows,
  which a relay could raise to hide evidence. With no tip checked yet (after a start) any equivocation stops, as before.
  A certificate with a cutover stays a stop (a takeover under way), as today. Memory only: a restart forgets both, and
  the highest generation checked, until the relay shows them again.
- **Final by the chain's rule, under the checked tip** (pp-ledger PROGRAMS § 9.3, FN007, FN009). A block is final to the
  bank when its `finalAt` (in its header, so under the signed tip's hash) is at or before the start of the checked
  signed tip's slot (`genesisTime + slot × slotDuration` by the trail's config; slot timing is fixed at genesis). Never
  the bank's clock, and never a distance in slots: `finalAt` is a running maximum, so a distance would count early once
  a lowered finality bound is in force. The relay's `finalizedHeight` is a hint that moves it neither way: the search
  starts at the higher of it and the last height found final (at a start with no hint, the tip, so the cost follows the
  gap whatever the relay says), then steps in doubling steps (up toward the tip while final, down while not) and halves,
  each probe a block linked under the tip; so a relay that says too much credits nothing early, and one that says too
  little holds nothing back; `/status` shows its word beside the bank's (`relay_finalized`, `finalized`). A right hint
  costs two probes, once per checked tip. The block found final never falls: the search never goes below it, an older
  tip still over it keeps it (that tip's slot only holds the rest back), a tip below it is stale (ask again), and a tip
  it is not under is a rewound final block (a stop). Records settle, the follower reads and deposits are credited by it.
  The beacon's signed statement of the final block (`STATUS.signedFinal`, pp-ledger FN010, from lib-v7.4.0) is neither
  the search's start nor the source of the final block: it is for a client that holds no run of headers, and to a reader
  that finds the final block itself under the checked tip it adds nothing: the relay's height and the statement are both
  only a start, and the search costs the same from either. Checking a served statement against the block found is not
  built yet (§ 6).
- **Final before credit** (BA018). A deposit is credited only once final: its slot at or below the final block's. Until
  then it is shown as pending in `balance` and moves nothing, so a rewind above finality has nothing to undo: a later
  read shows it again, or not. A deposit turns final only once a tip lands past its `finalAt`, not when the time comes:
  on a quiet network that is the bank's own next record, or the next heartbeat: about 5 minutes on a network started
  from pp-ledger lib-v7.3.0 on (FN011), an epoch (about a week) on one started before, until a config update moves it.
- **Links at a bounded cost.** The view keeps the hashes it checked under the signed tip as one run of consecutive
  heights (`LinkedRun`): each block checked as it is read (its hash, its link, its records), then only its two hashes
  kept, about 200 bytes a height, never the block. A start walks from the tip down to the final block, one read a block:
  at the default bound (a day, 7-second slots) about 12,300 reads and 2.5 MB; after a stop, down to the follower's
  height too. A step on reads only the new blocks. The run is memory only: a restart walks again.
- **Stop, don't guess, and only what is in doubt.** A doubt about the chain stops the whole link: the checked status's
  stop (an equivocation against the generation checked or a later one, a takeover with a cutover, a certificate above
  the generation in force that does not check, a final block rewound; one at or below it is on chain already, as
  `STATUS` shows once a rotation commits, and is skipped), a final deposit read back changed (a final block rewound, the
  one check a restart keeps, since the held deposit is journaled), a rewind below the follower's block, a series
  owned by another key, or a slot scale not the chain's (below). So does a doubt about the bank's ledger key: a return
  or a commitment of it the bank did not make (a return on a deposit it never returned, one with no record of the
  bank's, a commitment with another root, a final one for another period or tree than the close's). Every piece signs
  with that one key, so another writer under it makes each piece's next record a guess. `/status` says why (`stop`), and
  the operator restarts it. A piece's own doubt stops that piece alone: the deposits, the returns, the anchor, the
  payouts or the close, at a state that is not the book's (a deposit gone before the bank read it, the series' terms not
  the book's), a record the chain would refuse, or one it refused by name to the end of two windows that the bank's own
  check passes, a slashed bond. `/status` lists each (`stopped`), it holds until a restart, and what waits on it waits
  by the book, not by the link: a commitment for the returns it counts, a payout for its commitment, the close for both.
  The answers, the rent and the other pieces go on, since an unanswered challenge costs the bond and a payout owed is
  the customer's. A read that fails is its piece's too, tried again next step, the others stepping on. Nothing is
  credited or committed across a stop. The calls go on only as far as the next rule lets them.
- **A period closes only once its deposits are read.** The chain fixes a deposit's due period (PG047: p's commitment
  counts every deposit final before p starts), and an account's entries chain, so nothing can be credited behind them
  later. So the book moves into period p + 1 only once the deposits were read from a vault proven at a block at or after
  p's start, and every deposit `dueBefore(…, start of p, finalitySlots)` counts is credited or returned in p, each once
  final under the checked tip (above): the close waits for that. With a finality change pending, the count takes the
  smaller `finalitySlots` (the chain counts by the one in force at the block that includes the commitment). While a
  period is overdue to close, calls that write an entry are refused `busy` with a `retry_after_s`; reads go on. Normally
  the reads are a whole period ahead of this; after a restart they are the catch-up; with the reads stopped, or the
  relay behind, the calls stop at the end of the first period whose start no read has covered. The invariant: no
  commitment counts a deposit its tree doesn't credit or return.
- **A stop has a clock.** With the anchor stopped, the series is `late` after its deadline (a fee) and `missed` after
  its grace (a slash), and the calls stop at the period's end by the rule above. `/status` and `/metrics` show the
  time left to each, with an alarm, as for a challenge's window and for rent.
- **References are journaled.** `deposit_ref` writes the reference it hands out, with its account, as an effect,
  since a reference can't be opened by anyone but its account: the follower credits a deposit only by a reference in
  the journal. An account has at most a few unused references open (a policy number in `describe`), so the calls can't
  grow the journal without paying in; at that number `deposit_ref` hands back an open one rather than refuse. A
  reference stays the account's: a second deposit under one already used is credited like the first, not returned.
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
  span); without an id the chain checks neither. The id is **derived from what the record is for**, a hash of a tag
  naming the kind (commit, return, payout, answer, rent) and its object (the series and period; the vault and a
  deposit's number; the challenge; the payout's debit), never drawn, so a record rebuilt by a restart or a standby is
  refused beside the first (the chain dedups by the sender's account and the id within the window, whatever the
  bytes), and two kinds never collide. Its signed bytes are in the journal **before the first send**;
  the bank sends those same bytes again until one is in a block (a later copy is refused as a duplicate: done, once),
  and counts it dead once its window's last slot is past without it. Only then does it build another. On start and on
  a takeover, the follower reads to the tip before any record is built.
- **A refusal is a node's word; the stop is the bank's.** An answer to a send is one node's, not a proof. A refusal
  (any answer but taken or a duplicate) is counted and warned of, and the same bytes go again to the window's end. A
  refusal that names the record itself, pp-ledger's `E_TX_INVALID` (22: that node never admits these bytes, at any
  state, so also when its library is older than the bank's or its clock says the window ended) or `E_TX_REFUSED` (23:
  the chain's rules refuse it at that node's state), is kept as the record's last answer, in memory; any other answer,
  or a send with no answer, clears it. Once a final read shows the record dead, its piece builds the next one as always,
  and the build's own check, against the newer proven state, judges: if it refuses, the piece goes by that check as
  before (a stop, a wait or an alarm, with the bank's reason: the fee, the rent, a program's check). If it passes while
  the last answer named the record, the bank and the chain disagree. The first time, that is an alarm on `/status` with
  the node's reason, and the new record is sent; if it too ends dead, refused by name, and the check passes it again,
  its piece stops with the node's reason, the record journaled and sent once a restart lifts the stop. Two in a row: the
  record in a block, or a window that ends dead with no disagreement (its last answer unnamed or none, or the bank's
  check refusing the next), clears the count, and `/status` lists the disagreements open (`disputes`) until then. So a
  disagreement that lasts costs one more window, in which nothing is paid, and one that passes never stops a piece: a
  node whose clock runs a few seconds ahead of the bank's, so that a record's last send gets 22 for a window that has
  just ended, or a state that changed between the node's answer and the bank's read (the fee paid in, a rewind above
  finality). A host whose clock is far off stops it, with a reason that names the window. The answers and the rent never
  stop (an unanswered challenge costs the bond): each disagreement is an alarm from the first, in the challenge alarms
  or the rent alarms on `/status`, with the node's reason, and the next one is sent. A window not open yet, an unnamed
  refusal (a node before pp-ledger lib-v7.6.0 answers `E_SERVER_ERROR`) or no answer leave the record to be built again.
  A node that names a record refused through two windows does stop its piece until a restart, which holding a record
  back never could: the bank's node is the operator's choice, and the stop carries that node's reason. The setup's
  records go the same way.
- **Settled on final reads.** A read is proven at the newest block, which a rewind above finality may still undo, and
  a settled record is settled for good (the book refuses to build its id again). So what a read shows of a record or
  a withdrawal (in a block, dead, held by the vault) is journaled only once the read's block is final and still the
  chain's: each read's conclusions wait in order with its block's height and hash, and are dropped if that block was
  rewound, as a later read concludes again from the chain as it is. Until then the newest read only holds the bank
  back: a record it shows done is neither built nor sent again, and one past its window is not sent again (the
  chain would refuse it) and waits to be settled dead. A commitment shown in a block lets the anchor go on to the next
  period at once. The wait is memory only: after a restart the reads conclude again.
- **A record's id, window and fee, exactly.** The id is the engine's `recordId`: the first 8 bytes, big-endian, of
  SHA-256 over `pp-bank/record-id/v1`, the kind's byte (1 commit, 2 return, 3 payout, 4 answer, 5 rent, 6 setup, 7
  pay, 8 close, 9 release, 10 refund) and the object as the engine's `Records.h` gives it for the kind (the period;
  the deposit's number; the debit; the challenge's account; for rent the account, the slot it pays through and the
  slot its account was proven at when it was built; the account made; the vault's payout number; the vault; the bond;
  the deposit's number), never 0. A rent top-up names its account's slot because no two of an account's share one: one
  is built only with none pending, and one pending settles only once its account is proven past its window, at a later
  slot than the one it was built from, which starts before its window ends. Only a bank clock behind the chain's by
  more than a window breaks that: the node refuses such a top-up as past its window, and the one built after it can be
  the same record under the same id, which the book takes again for a dead id (never for a pending or included one).
  So a rent rise that keeps the same target is a new record, not an included id; the amount could repeat and is not
  named. A rent object journaled
  before, the account and the slot alone, is still read. The window opens a minute before the bank's clock and lasts an
  hour, or the network's `maxValidationTimespanSeconds` when that is shorter: one not in a block by then is dead and
  built again, and the series' period and deadline must hold finality twice and a window (the setup
  checks it), so the network's day would ask days of them; the fee is what a node asks of a program call (pp-ledger's
  ProgramTxHandler): the size fee (`calculateSizeFee`) on its arguments, the effects the node fills in when it runs it
  and 8 bytes for each account id it names (PG051), plus the cost (`programs.costOf`) of every frame it runs, nested
  calls included, and the charge for each account it makes (its rent fee and the new-account fee, its whole first
  record in the effects). The effects aren't known before a node runs the call, so each adapter states the most its
  method's can take (the storage writes the program's layout fixes, every number at full width), and the fee is priced
  on that bound: a fee above the minimum is taken whole, never refused. Both from the chain's config as the authority
  proof shows it; with a change pending, the shorter window and the larger fee, so neither config refuses it. A call a
  config refuses on its bytes alone (above `maxCustomMetaSize`: a close over a deep tree on a small network, say) is a
  stop, the same every read, not a record tried again; with a config pending it is a stop when either refuses it, since
  only a pending one raising `maxCustomMetaSize` would take it later (the setup, below, waits instead when only the
  config in force refuses). The records are built with pp-ledger's operation library (`programCall`, `sign`,
  `signedRecord`), signed by the ledger key, and packed as a node takes them; the adapters are the only code that names
  a program's method or arguments.
- **The anchor, step by step.** Period p's tree is taken when the book closes p: the close gate holds back every entry
  of p + 1 until then, so no leaf has moved past p (one that has is a stop). The book keeps, for each closed period,
  every leaf open at its end brought to p (each account's, a zero-amount one too; the bank's own; each hold's while it
  holds money; and an emptied hold's, or one an account moved away from, while the series keeps the period of its last
  change, `book.kept` periods: a `holds` challenge of its last statement may target any later kept period, and only the
  leaf, at 0 with its `debited`, answers it), every receipt statement signed since the close before (its sequence `seq ·
  16 + i` and its content hash), and the last statement sequence p covers (the one before's when it signed none). It
  comes from the effects alone, so a restart or a standby has the same, and it is kept for the newest 1024 closed
  periods, the most a series keeps. A step reads the series proven, then its vault and its bond (an open one; the chain
  checks all three again when it runs the commitment, so these reads only keep the bank from sending one it would
  refuse, and find the stops), plans under the bank's lock, builds holding none, and:
  1. settles the commitments pending by the series, once final: proven with `next` past one's period and the bank's
     root kept for it, it is in a block at the height kept; another root, or none kept to check, is a stop (§ 3, case
     5); a block that starts after its window with `next` still at its period, it is dead. One still pending and not
     shown in a block is sent again, the same bytes, and nothing is built;
  2. for `next` n, once the book has closed it and the series' periods, `kept` and vault are the book's (else a stop):
     waits while a return of a deposit n counts is owed (not yet settled in a final block); the count the close took
     below what the vault asks for n, or above what it recorded, is a stop; waits, an alarm, while the series, its bond
     or its vault can't pay its rent from the read's slot through the windows n's commitment needs (`livesThrough` the
     grace of n + 1, finality and the bond's check window, under each config in force), as the series checks it;
  3. builds n's tree (pp-ledger's `Tree::build`, the leaves by key): a statement leaf for each statement (the ledger's
     statement key, the statement's content hash, amount none: what answers an `included` challenge, FORMATS § 6), then
     the balance leaves; deeper than the network lets a settlement split under a bond (PG042, the least of the configs
     in force), or a leaf whose credits make no list, is a stop;
  4. checks the cover: the total within the vault's `held` less what it owes (`vault::owed`), as the series checks it;
     short is a stop, an alarm, never a retry;
  5. builds the commitment (the root, the total, the depth, the last sequence, `deposits` the count the close took,
     not final); one whose window reaches past n's deadline pays in the late fee for the whole grace
     (`series::lateFee` on the bond's `held`; the rest comes back); journals it and sends it. One dead in step 1 is
     built again once its death is journaled, in a new window.
- **Every record idempotent on the chain.** A commitment is held by its period (PG049), a withdrawal by its debit, a
  `return` by what the deposit keeps (PG050: it names the deposit's `left − returning` after it, accepted only below
  the current one; that amount, which a `credited` challenge may claim, only a return lowers, so a repeat is refused
  before or after the payout is paid). The bank's `keep` is what it credited. A refusal that says the thing is done
  already ("period N is due", "nothing to return") is read as done once the bank has confirmed it by a proven read of
  the series or the deposit; anything else is an alarm.
- **Returns before the commitment that counts them.** A return of part of a deposit must be in a block before the
  commitment that counts the deposit: until it lands, a `credited` challenge may name the full amount against a leaf
  that lists the capped one. So the anchor sends p's commitment only once every return of a deposit it counts is in a
  block, **and final**. A rewind drops blocks above the cutover, and their records come back only if someone sends
  them again (a node that rewinds starts with an empty pool), so a commitment re-sent by anyone could land without a
  return that was only in a dropped block. A final return can't be dropped (only the operators' emergency reaches
  final blocks), so waiting for finality closes the gap with nothing from the chain.
- **A return, sent and settled.** The returns owed are the deposits the bank accounted for with something to return
  (`amount − credited`), each down to `keep` = what it credited. Once the closing period is closed, a deposit past its
  count is owed none: the vault refuses a return once the series ended, and the close refunds it (§ 2, "Closing, step
  by step"). Each step builds one for every owed return with no record pending or in a block, journals it, and only
  then sends it; it sends every pending one again, the same bytes. A return settles by the vault, never by a send's
  answer: a vault proven at block h whose record of the deposit keeps (`left − returning`) no more than `keep` settles
  it in a block at h; a vault proven at a block whose slot starts after the record's window ends, without that,
  settles it dead, and the next step builds another (the same id, its old window past). Both are journaled once the
  read's block is final, so a return settled is a final one, and the commitment that counts the deposit waits for
  that. One return per deposit: the id is the deposit's, so a second return of one deposit inside the first's window
  would be refused as a duplicate. The chain is read and the record built and sent holding nothing; only the plan, the
  settling and the journaling go through the bank.
- **Payouts, step by step.** A withdrawal is owed from its debit's effect, which keeps what the vault's `withdraw`
  needs: the owner's authorization as signed (every debit leg journals its authorization, so the answers have it too),
  the account's key and the leaf's salt and ids in the debit's period, the debit leg's statement, its entry's hash and
  the leaf's amount after. Each step reads the vault's payouts, the series and the bond proven, then:
  1. a withdrawal the vault holds a payout of (by its debit, `debitOf(key, prevDebited)`) is withdrawn: the book
     records the payout's number and owes it no more, whoever sent it (its owner may, with the receipt), and a record
     of the bank's for it settles in a block;
  2. one with none, its statement in a period the series keeps a commitment of, is built (`withdraw` with the
     statement as its proof), journaled and sent, the same bytes again each step, dead past its window and built
     again; one whose statement is not committed yet waits, and one while the bond is not open (the vault takes none
     then); one whose period left the series' ring before the vault held it is a stop, for the operator;
  3. every payout the vault owes that it would pay now (its period committed and that commitment past the bond's check
     window, no timely challenge open at or below it, the series current or closed, or the vault drained or closed) is
     paid by a `pay` of its number, the withdrawals and the deposits' returns alike: the vault's money is owed to
     whoever it names. What `pay` refuses at run time is checked first, so no record dies of it: a payout waits while
     the vault holds less than it (with the others built before it in the step), or while its destination is not on
     the ledger, until its owner redirects it. A `pay` settles in a block once the vault shows the payout paid, or no
     longer owed, and dead past its window; after three of one payout's die unpaid for another reason, it waits for
     the operator (a restart tries again).
- **The terms leave room for finality.** A deposit's return is sent once the deposit is final, at the latest as its due
  period starts, and must be final before that period's commitment is due. So the setup refuses series terms where twice
  the network's finality bound (`finalitySeconds`: the deposit final, then its return) plus the record window (the
  return landing) reaches the period plus the deadline. A config change that raises the bound later is an alarm: the
  anchor waits, the series goes `late` (a fee) and, past its grace, `missed`.
- **A commitment names its period.** The series takes a commitment only for its `next` period (pp-ledger adds the
  period to `Commit`, refused unless it is `next`), so a repeated or late record can't be taken for a later period.
  The anchor builds a commitment for `next` as read at the tip; a restart or a standby taking over reads it first.
- **Payouts are idempotent by their authorization.** A withdrawal's payout is the vault's for one authorization; the
  bank proposes it until the vault holds it, and records `Paid` or the destination's refusal (it stays owed until the
  owner redirects it).
- **Answers, step by step.** The follower reads the final blocks after its position (block 0 and the genesis hash at
  first, until the setup journals the block that made the bond), a bounded run a step, and picks out the challenges
  the series' bond opened. Its position is journaled with the challenges it finds, as one effect, and otherwise every
  4096 blocks, running ahead in memory between: a restart reads again from the journaled position, and none is missed
  or seen twice, as no block in between held one. The book holds each challenge until it ends. A step then plans from
  the book (the open challenges, the pending answers, the closed periods), reads each open challenge proven (its
  terms: the kind, the opening, the commitment it copied, the period of its statement, the deadline; its status),
  builds holding none, and:
  1. a challenge no longer open ends: answered or settled (slashed for); a pending answer of the bank's for it settles
     in a block when it was answered (the chain takes one answer, the bank's or another's), else dead. Both once the
     read's block is final, like every settle;
  2. an open one is answered from the closed period of the commitment it copied: the bank rebuilds that period's
     tree and checks it is the committed one (root, total, depth), else it can't answer;
  3. the answer, by kind (pp-ledger WIRE_SCHEMA § the challenge's `answer`):
     - `included`: the statement's leaf (the ledger's statement key, its content hash) and its path (form 1);
     - `holds` of an owned leaf: the leaf the chain gives in that period (the statement's key, or with a target the
       last of `chainKeys` from the target's state and ids), opened (amount, `debited`, `lastAuth`, `creditedBefore`,
       its credit list opened one level, `content`) with its path (form 3); when its `debited` is past the
       statement's, the owner's say: the authorization the leaf applied last (journaled with its debit), its key
       (the account's; for a hold, whichever party's verifies it) and the salt and ids of the leaf it named;
     - `credited` and `deposit`: the payee's leaf in that period (by the purpose's ids, or the deposit's account),
       opened, its path, and the credit's path in its list (the authorization's credit id, or the deposit's), the
       amount listed (form 4);
     - `holds` of a service's own leaf: a small bank has none, so it can't answer;
  4. the bank checks its answer against the opening as the chain will (the leaf rebuilds, the paths reach the
     commitment, the sum rule, the owner's test) and sends none that fails; then it builds the `answer` record (its
     id from the challenge's account), journals it and sends it, again each step until settled, dead past its window
     and built again while the deadline allows;
  5. what it can't answer (its tree not the committed one, a leaf or a credit it doesn't hold, an answer that fails
     its own check, an account that doesn't read as a challenge) it leaves unanswered and raises at once, with the
     challenge's account and why, the others answered all the same; an open challenge still unanswered at half its
     window (from the slot it opened in, its deadline less the network's answer window) raises an alarm, and one
     past its deadline is slashable. `/status` lists them (`challenge_alarms`), beside the follower's block and the
     challenges open; `/metrics` counts them.
- **Answer early, and say when it can't.** A challenge is answered as soon as it is final, well inside its answer
  window. One the bank can't answer from its own journal (a forged receipt, a debit it has no authorization for) is
  left unanswered on purpose and raised to the operator: answering falsely is not possible, and the challenge is right.
- **Setup, step by step.** `pp-bank setup` is the operator's command line for the chain, on the bank's data folder with
  the bank stopped: the journal has one writer, and these steps come once, at the start and at the close. A run starts
  pp-ledger's client as the ledger link does and steps until the three accounts are made and final, saying what it did
  and what it waits for; stopped, or at a stop, a later run picks up where it ended. The bank's ledger account
  (`ledger.account`) comes first, made by the operator with pp-ledger's tools: keyed by the bank's ledger key alone (the
  setup prints it) and holding what the next account costs, rent and fee (the setup says how much). Each record it makes
  is journaled (kind `setup`, its object the account's id) before its first send, sent again as the same bytes until it
  is in a final block, and built again once dead. Before a record is built, it is checked as the chain checks a new
  program account (the programs on and open to new accounts, a user id, where its balances go) and by its program's own
  `checkCreate`, under every config in force: what the newest of them would refuse is a stop, never a record refused and
  built again for ever; what only the one in force refuses and a pending one takes waits for it (programs switched on
  take effect in the next epoch, so a new network shows them pending first). An account made is the bank's when it is
  what the configuration names; what the configuration leaves to the network (0) is read back from the chain, and the
  later steps are made for the series as it is, never as today's config would make it again. In order (PG047):
  1. the series, at the configured id (`book.series`), its terms from the configuration (the periods, deadline,
     grace and `kept`, the domain `pp-bank:balance`, the late fee, the vault's and the bond's ids), refused where
     finality leaves no room (above) or where the ledger account isn't its owner;
  2. the vault (`book.vault`), its rings of deposits and payouts and its least deposit, naming the series and the
     bond;
  3. the bond, last, so it risks nothing until all it answers for exists: the receipt key its one key, its check window
     and release delay, its stake held, its ring of timely periods sized by `timelyPeriodsNeeded`; before its first send
     the setup journals the final tip as the follower's start, as the bond can only be in a later block. A bond found
     made with the configured terms, still open, holding another stake than `setup.stake` is a stop naming the setting
     (an open bond holds the stake it was made with; a slash, a settle or a release changes it and closes it), and so is
     one whose state does not read, since what it holds can't be judged;
  4. each is funded with its rent through the windows its series needs (PG046) and `ledger.rent_weeks` beyond. An
     id a stranger took first is a stop: the operator configures another, before any deposit (the series and the
     vault are made before the bond, so the stake is never at risk of it).
- **Rent and fees ahead.** The ledger link keeps the series', the vault's and the bond's rent paid `ledger.rent_weeks`
  ahead (FORMATS § 7) of the slot the series needs it through for its next commitment (`livesThrough`, PG046), under
  every config in force, the smallest any gives. An account paid less than half the weeks ahead gets one transfer from
  the ledger account back to the whole weeks, journaled as a record (kind `rent`, its object the account, the slot it
  pays through and the slot of the read that built it) before its first send and sent again as the same bytes; it is
  settled only once a block past its window shows the account, when it can no longer land beside a later one: done if
  the account no longer needs one, dead and built again if it is still short. An account short of what its series needs
  now, a top-up the ledger account can't pay, and a ledger account holding less than the weeks ahead of all three are
  alarms: `/status` shows how far each is paid, what its series needs and the ledger account's balance, and `/metrics`
  the balance and the alarms (the operator tops the ledger account up; nothing else does). The step runs before the
  commitment, which the series takes only with its accounts'
  rent paid.
- **Closing, step by step.** A bank closes as a late one is frozen (pp-specs BA015): for new money, never for
  withdrawals.
  1. `pp-bank setup close` journals a closing effect naming the period it ends with (the open one, or a later one
     the operator names): from it, `open` and `deposit_ref` are refused, a deposit arriving is returned whole, and
     every other call goes on until that period ends;
  2. after it, every call that writes an entry is refused, and the anchor's commitment of that period is the final one
     (`final` set), its rent paid through its slot, the bond's release delay and its check window (PG047 (5)); the link
     goes on answering challenges and paying what the vault owes. Nothing the receipt key signs goes past the final
     commitment, where it would answer no `included` challenge: a release signed ahead that falls in a later period is
     dead (as one not applied in its period is, CALLS), and the hold's leaf goes into the final tree as it stands,
     claimed by the ledger's rule for a hold's leaf. One due in a period still being closed (overdue, its deposits being
     read) is written into it, before its tree is built, so it is inside the final tree;
  3. once the final commitment has stood the release delay and the check window (the vault's own wait, `max(release
     delay, check window + 1)` slots from its block) with no challenge open, and the vault holds every payout the book
     owes (each withdrawal's payout, each return in a block: after its close the vault takes neither, so one the link
     had not sent, stopped across the wait, say, would be the customer's loss), the ledger link calls the vault's
     `close` itself, a drain over the final commitment: its shard nodes are the final period's tree at the
     distribution program's shard level (`level(shardDepth)`, none when the tree fits one distribution; the bank's
     tree checked against the commitment the series keeps, a stop if they differ), with a new account id for each
     distribution it may make (it may make fewer, none when nothing is left after the cut; an id it doesn't use
     stays free: PG051), drawn from a hash of the vault and the record's window (a taken id refuses the record,
     which is dead at its window's end and built again with others); while the configs in force differ on the shard
     level it waits. What the vault still owes is paid by `pay` as before; what is free goes into distributions
     over the final commitment, which each customer claims with its `proof`; a deposit the final commitment doesn't
     count the link `refund`s to its sender (anyone may). A close or refund made by someone else first settles the
     bank's as included;
  4. once the vault is closed or drained, the release delay past and no challenge open, the link releases the bond
     (only its owner may), its stake back to the ledger account. The bank is then closed: the link shows it, and
     keeps paying what the vault owes.
  The operator runs only `pp-bank setup close`; every later step is the link's, journaled as any record, so a restart
  resumes it.
- **The calls refused at a close** name no code in CALLS yet: the bank answers `frozen` (a default, § 6), with why.
- **The ledger key.** The bank's ledger account (commitments, payouts, answers, rent) has a seed of its own in the data
  folder, like the receipt and account seeds, made once and never replaced. It moves no reserves: they are in the
  vault.
- **Periods from the chain.** In phase 3 the series' terms (`startSlot`, `periodSlots`, deadline, grace) are read from
  the series on the ledger, not the configuration; the configuration's `book.*` must equal them, and `--check` says
  when they don't.
- **The slot scale is the chain's** (pp-specs outside-time § 3). The book places its own clock on slots by
  `book.genesis_ms` and `book.slot_ms`; bound to a ledger, they must be the genesis time and slot length of the config
  the checked tip's proof carries (in force, and pending when one is: slot timing is fixed at genesis). The setup
  checks them before it makes anything, and the link at each step before any piece: a config not read is the step's
  failed read, tried again next step, so no piece (the follower too) reads the ledger on a scale not checked; a scale
  not the chain's places every period wrong, so it stops the whole link, naming both. Nothing is taken from the chain
  into the clock.
- **An account's proof, and the anchors.** `proof` answers from the closed period's tree, rebuilt from the book (the
  same function the anchor and the answers use), once the period's commitment is journaled in a final block: each of
  the caller's leaves (its own, a retired one of its chain, each hold it is party to) opened with its path, and the
  commitment. A period not committed yet is `busy`; one no longer kept (past the series' `kept`) is `invalid_request`,
  as a client asks only for periods `anchors` lists; a bank bound to no ledger answers `unsupported`. `anchors` lists,
  newest first, the kept periods whose commitment is in a final block, each root taken once at the period's close: the
  anchor settles one only with the bank's root, so they are the series' own, which a client checks on the ledger.

## 3. The hard cases

What first use must not find open:

1. **A deposit seen, then rewound** (above finality): never credited, so nothing to undo; shown pending, then not.
2. **A final block rewound** (the emergency): everything stops for the operator; the bank credited only final
   deposits, so its books are right for the chain it followed, and the operator decides with the network's operators.
   The follower sees it by hash; the deposits see it when a deposit the bank holds reads back changed (each read checks
   the newest one it holds while the vault keeps it): its sender, slot and reference never change, and what it keeps
   (`left − returning`) only goes down, and only by the bank's own returns (PG050). Anything else stops it.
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
   follower position, and it reads to the tip before building a record; every record it sends again is the journaled
   bytes or, rebuilt, the same derived id, refused beside the first.
9. **The deposits' read stopped, or the relay behind, across a period's end with a deposit due**: the book doesn't close
   the period; entries wait `busy` until a read at or after the period's start has credited or returned the deposit,
   then the period closes and commits with it.
10. **A return sent twice**, or rebuilt by a standby: refused beside the first by its derived id (and by the vault,
    once `return` names its total).
11. **A takeover between a record's send and its journal reaching the standby**: can't happen as written, since the
    bytes are journaled before the send; and a standby that rebuilds a record makes the same id.
12. **A challenge while the bank is down**: answered on start if the window is still open; the standby answers it if
   the primary is gone. An answer window missed is a slash, so the alarm comes at half the window.
13. **The bank's own leaf** (its fees) is a leaf like any customer's: in the tree, covered, withdrawn by its own
    authorization.
14. **A late commitment**: still accepted within the grace for a fee the bank pays (PG024); `/status` shows late, and
    the anchor keeps trying until it is in or the grace ends (then the bank is `missed`, and slashable).
15. **Closing**: the final commitment, the release delay and the check window with no challenge open, then drain,
    `pay` and `refund` of what is still owed, then the bond's release, all from the command line, each step refused
    until the chain allows it.
16. **A `holds` challenge of an account since emptied, or moved off its key**: answered from the leaf itself, never a
    later statement. The bond opens one only for a statement and a target the series both still keeps, so the target is
    less than `kept` periods past the statement's; the leaf was last changed at or after the statement, and the book
    keeps an emptied or retired leaf in the trees through its last change plus `kept`, at 0 with its `debited`. So the
    leaf is in the target's tree, and the `Later` form (a later statement naming an earlier key at 0) is never needed;
    the closed periods are kept to the series' most (1024).

## 4. Tests

- Each adapter: the bank's values encode to bytes pp-ledger's decoders take and back, and a record the operation
  library builds is one the chain's handlers accept.
- `Follower`, `Deposits`, `Anchor`, `Payouts`, `Answers`, `Rent`, `Closing` and the setup's steps against a scripted
  `ChainView`, each case on its own; `ClientChainView` and every step through it on pp-ledger's test chain (below),
  which no scripted view can stand for: its checks are pp-ledger's.
- End to end on the test chain (`src/e2e`, a ctest): pp-ledger's test-chain target (`pp::ledger_test_chain`, from
  lib-v7.2.0, built with pp-bank's tests as a test helper) runs one beacon and one miner in the test's process, its
  clock moved by the test (`advance`, `step`, `finalize`), nothing moving by itself. The bank runs on it as it runs on a
  network: `ClientChainView` over pp-ledger's `Client` through the chain's in-process transport, `stepSetup`, the teller
  and the ledger link (its test constructor, stepped by the test), the ledger key the key of one of the chain's
  accounts. One clock for both: the teller's and the setup's `now` read the chain's (`TestChain::now`), so every
  record's window and the book's slots go by it, never the wall clock. Between the link's steps the chain moves as a
  live network's traffic moves it: what is pooled goes into a block, else every block made final and one block after it
  (a block is final only under a tip whose slot starts past its `finalAt`). In order: the setup (series, vault and bond,
  each final); two customers open, a deposit paid in by a customer's own call, credited once final; a deposit with no
  reference of the bank's and one past the cap, returned (the latter past it); a transfer; the period committed, `proof`
  checked against the root the series keeps; a withdrawal, paid once due; then `setup close`: the final commitment, the
  vault's close once the release delay and the check window have passed, distributions over the final tree, a deposit
  seen after the final period's close refunded (no return of it sent), the bond released; every record the bank sent
  taken by the chain. For that late deposit the clock moves a minute at a time near the closing period's end, with a
  deposit held back (its return not yet final), so the late one lands after the count and before the final commitment is
  in a block. Each run twice: as it is, and with a restart before every third of the link's steps (the view, the data
  folder, the bank and the link made again from the journal). A restart before every step never settles under true
  finality: what a read concludes waits in memory for its block to be final (`UntilFinal`), and a restart drops it.
  Then, one at a time: a challenge of each kind answered, a standby takeover at each step's edge, the deposits' read
  stopped across a period's end with a deposit due, a return sent twice, a takeover between a record's send and its
  journal reaching the standby.
- `ClientChainView` on the test chain, through a relay put in between: one that calls its tip final settles nothing
  early; a block served without one of its records is refused; a start reads one block a height from the tip down to
  the final block (some 2,000 at a 4-hour bound), a step on only the new ones, and a new view walks again; and a relay
  wrong by the whole gap either way (its tip final, or nothing final at a start) costs about twice the walk, not the
  chain; one that calls nothing final while its tips move on holds nothing back and is shown low; the final block
  holds under an older tip over it, a tip below it is refused, and it is found once a tip; and a proof below the tip,
  old but true, is refused, so a read's slot is the tip's.
- The live part: `scripts/e2e/live.sh` brings up pp-ledger's smoke network from a checkout at the pin (its own
  scripts: beacon, relay, miners; the programs switched on by the admin keys), makes the bank's ledger account keyed
  by its ledger key alone, runs `pp-bank setup` and then the bank, and drives two customers with `pp_bank_e2e` (built
  with the tests, not a ctest): open, a reference and a deposit paid in with pp-client, credited once final, a
  transfer, the period committed, and `proof` checked against the root the series keeps. It covers what the test chain
  doesn't: the bank's mesh peer and the relay, several miners, pp-client. On any network finality is an hour at least
  (pp-ledger's ConfigPolicy) and the programs take their default parameters (a bond's check window a day at least, its
  release delay a week), so it takes hours and stops before withdraw, pay and the close; a rewind above finality waits
  for a network with several miners that the test can drive.
- The calls' vectors for `deposit_ref` and `withdraw` join pp-specs' next batch once a customer's round trip passes
  (pp-specs CURRENT_STATE).

## 5. Steps

One branch and one PR, a commit per step, draft until the end-to-end passes:

1. The adapters and `ChainView`, with the ledger seed.
2. The follower and the deposits, the references journaled, deposits credited once final, the cap's returns.
3. The anchor: trees kept, cover, commit.
4. The payouts: withdrawals and returns proposed and followed.
5. `proof`, and the answers.
6. The setup and `setup close` on the command line, the close's later steps in the link, rent and fee alarms in
   `/status` and `/metrics`.
7. End to end on the test chain.

## 6. Asks and open points

- **pp-ledger** (answered 2026-12-22): the test-chain target, after its pricing work; `Commit` gains its period,
  refused unless it is `next` (a PG decision, in place, since the series isn't frozen); records are settled by their
  idempotency id and window (§ 2); program accounts are read with their account proof, `ACCOUNT_GET` alone for
  display; a vault `return` checks no reference, so a whole unknown deposit can go back, before its due period ends.
- **pp-ledger** (answered 2026-12-22, pp-ledger#245): PG049, a commitment names its period; PG050, a `return` names
  what the deposit keeps; derived ids fit the dedup (by sender and id within the window); a rewind re-includes
  nothing on its own, so the bank waits for its returns to be final, with nothing from the chain (§ 2).
- **Open:** who keeps a customer's last proof after a bank fails, and deriving `refNonce` from the identity seed so a
  restored identity can open an uncredited deposit, stay with the watcher's design (pp-specs CURRENT_STATE).
- **Settled (pp-specs #123, 2026-12-22):** a period's tree holds a statement leaf per receipt statement, so an
  `included` challenge has a leaf to answer it; the vector cases follow from pp-bank's contract tests.
- **Settled (2026-12-23):** the beacon's signed statement of the final block (pp-ledger FN010) is not used as the
  search's start, nor as the final block: § 2, "Final by the chain's rule, under the checked tip", says why.
- **Open (low priority):** the check of a served statement (pp-ledger FN010, SERVICE_API § Following), as other
  following readers make it, since the bank holds the headers: against the block the search finds under that same tip, a
  statement its generation's key signed that names another block is refused, said on `/status` and counted; the bank's
  own block stands, never a stop. A statement naming a block below the one the bank already found final (an older tip
  still over it) is not compared: the run under the tip starts there.
- **Open:** the closed periods keep their statements in memory, a leg's sequence and hash each (40 bytes); a bank with
  millions of legs a period would rebuild a period's from the journal when a challenge asks, rather than keep them.
- **Open (from review, 2026-12-23):** text a relay sends (its errors, a refusal's reason) goes into the log as it
  came. Follow-up: log it as outside text (pp-cpp-common's `LogOutsideText`, from v1.15.0) at the next common pin. The
  stop for a final block a new signed tip is not over, the other item found then, has its test: a relay serving
  another chain from the final block up, every block hashing and linked, under a tip signed for its top.
- **Open:** a restart forgets a held certificate, its generation's lowest tip and the highest generation of a checked
  tip, and the bank reads a single relay: one that leaves them out leaves the old generation unbounded for this bank, as
  before B038. To be decided with pp-ledger's open item for a reader that never met a certificate (BEACON_AUTHORITY §
  Certificates out of band), before any network carries value.
- **Open (defaults):** CALLS names no refusal for a `proof` of a period not committed or no longer kept, nor for a call
  a closing bank refuses; the bank answers `busy`, `invalid_request` (§ 2, "An account's proof, and the anchors") and
  `frozen` (§ 2, "Closing, step by step"), to be written into CALLS with the statement leaves' vector cases. A refusal
  carries its code alone, so a wallet can't tell a period too old from a request it got wrong: that CALLS change
  proposes a code of its own for it.
