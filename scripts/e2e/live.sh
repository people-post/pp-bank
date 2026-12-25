#!/usr/bin/env bash
# The live end-to-end run (projects/ledger DESIGN § 4): pp-ledger's smoke network from a checkout at the pin, its
# programs switched on by the admin keys; the bank's ledger account keyed by its ledger key; `pp-bank setup`; the bank;
# then two customers driven by pp_bank_e2e. It takes hours: finality is an hour at least on any network.
#
# Usage: scripts/e2e/live.sh <pp-ledger checkout> <pp-ledger build> <pp-bank build> <work dir> [stop]
#   With `stop`, stops the network and the bank of an earlier run in <work dir> and exits.
set -euo pipefail

if (($# < 4)); then
  sed -n '2,8p' "$0" >&2
  exit 2
fi
LEDGER_SRC=$(cd "$1" && pwd)
export PP_LEDGER_BUILD_DIR=$(cd "$2" && pwd)
BANK_BUILD=$(cd "$3" && pwd)
mkdir -p "$4"
WORK=$(cd "$4" && pwd)

# The smoke network's own ports, away from pp-ledger's defaults, so a run beside another network doesn't meet it.
export PP_LEDGER_SMOKE_DIR="$WORK/smoke"
export PP_LEDGER_SMOKE_BEACON_PORT=${PP_LEDGER_SMOKE_BEACON_PORT:-8917}
export PP_LEDGER_SMOKE_RELAY_PORT=${PP_LEDGER_SMOKE_RELAY_PORT:-8922}
export PP_LEDGER_SMOKE_RELAY2_PORT=${PP_LEDGER_SMOKE_RELAY2_PORT:-8923}
export PP_LEDGER_SMOKE_MINER_BASE_PORT=${PP_LEDGER_SMOKE_MINER_BASE_PORT:-8930}
export PP_LEDGER_SMOKE_HTTP_PORT=${PP_LEDGER_SMOKE_HTTP_PORT:-8980}
STATUS_PORT=${PP_BANK_E2E_STATUS_PORT:-8981}
# Rent renews daily, not every slot: the bank pays its accounts' rent weeks ahead.
export PP_LEDGER_SMOKE_CHECKPOINT_MIN_AGE_SECONDS=86400
# Finality at its least (pp-ledger's ConfigPolicy), not the 24 h default: the smoke fixtures with it set.
export PP_LEDGER_SMOKE_FIXTURES="$WORK/fixtures"
rm -rf "$PP_LEDGER_SMOKE_FIXTURES"
cp -r "$LEDGER_SRC/scripts/test/fixtures" "$PP_LEDGER_SMOKE_FIXTURES"
python3 - "$PP_LEDGER_SMOKE_FIXTURES/init-config.json.tmpl" <<'PY'
import sys
path = sys.argv[1]
text = open(path, encoding="utf-8").read()
text = text.replace('"slotDuration": __SLOT_DURATION__,', '"slotDuration": __SLOT_DURATION__,\n  "finalitySeconds": 3600,', 1)
assert '"finalitySeconds": 3600' in text
open(path, "w", encoding="utf-8").write(text)
PY

# shellcheck source=/dev/null
source "$LEDGER_SRC/scripts/test/pp_ledger_smoke_lib.sh"

BANK_DIR="$WORK/bank"
BANK_PID="$WORK/bank.pid"
stop_bank() {
  if [[ -f "$BANK_PID" ]]; then
    kill "$(cat "$BANK_PID")" 2>/dev/null || true
    rm -f "$BANK_PID"
  fi
}
if [[ ${5:-} == stop ]]; then
  stop_bank
  stop_network
  exit 0
fi

say() { echo "live.sh $(date -u +%H:%M:%S): $*"; }

LEDGER_ACCOUNT=$(((1 << 30) + 400))
PAYER=$(((1 << 30) + 401))
SERIES=$(((1 << 30) + 500))
VAULT=$(((1 << 30) + 501))
BOND=$(((1 << 30) + 502))
KEYS="$TEST_DIR/keys"

say "the smoke network"
clear_network >/dev/null 2>&1 || true
network_up
RELAY=$(relay_multiaddr)
[[ -n "$RELAY" ]] || die "no relay multiaddr"
say "relay $RELAY"

say "the programs switched on"
# The config in force is read under a tip checked from block 0, named here.
genesis=$(genesis_hash_hex)
operation_flow programs-on "$KEYS/genesis1.key" "$KEYS/genesis2.key" "$KEYS/genesis3.key" -- \
  programs-on --genesis-hash "${genesis#0x}" --program series --program bond --program challenge --program distribution --program vault
deadline=$((SECONDS + 300))
until run_pp_client -b --host "$RELAY" config 2>/dev/null | grep "^Config in force" |
  grep -q "enabled: \[65537, 65538, 65539, 65540, 65541\]"; do
  ((SECONDS < deadline)) || die "the programs are not on"
  sleep 2
done

say "the payer, who pays the customers' deposits in"
payer_key=$(generate_tx_keypair e2e-payer)
operation_flow payer "$KEYS/reserve1.key" "$KEYS/reserve2.key" "$KEYS/reserve3.key" -- \
  new-account --from "$RESERVE_ACCOUNT_ID" --id "$PAYER" --account-key "$(cat "$KEYS/e2e-payer.pub")" \
  --amount 100000000 -f 1000
wait_for_account "$PAYER" '"mBalances":\{"0":[1-9]' "the payer's account" 300

# The bank's settings: the chain's clock, its periods inside finality's room, its accounts.
config=$(run_pp_client -b --host "$RELAY" config 2>/dev/null)
in_force=$(grep "^Config in force" <<<"$config")
genesis_s=$(sed -n 's/.*genesisTime: \([0-9][0-9]*\).*/\1/p' <<<"$in_force")
slot_s=$(sed -n 's/.*slotDuration: \([0-9][0-9]*\).*/\1/p' <<<"$in_force")
[[ -n "$genesis_s" && -n "$slot_s" ]] || die "the chain's clock is not in pp-client config:
$config"
genesis_hash=$(run_pp_client -b --host "$RELAY" block 0 2>/dev/null |
  sed -n 's/^  "hash": "0x\([0-9a-f]\{64\}\)",$/\1/p')
[[ -n "$genesis_hash" ]] || die "block 0's hash is not in pp-client block 0"
# The series starts no earlier than the slot it is made in: ten minutes ahead, room for the setup's first record.
start_slot=$((($(date +%s) - genesis_s) / slot_s + 600 / slot_s))
mkdir -p "$BANK_DIR"
cat >"$WORK/bank.json" <<JSON
{
  "config_version": 1,
  "data_dir": "$BANK_DIR",
  "network": "testnet",
  "http": { "host": "127.0.0.1", "port": 0, "base": "/bank" },
  "status": { "bind": "127.0.0.1:$STATUS_PORT", "token": "" },
  "mesh": { "udp_port": 0, "bootstrap_peers": [], "advertise_multiaddrs": [], "router_mapping": false,
            "reachability_probe": false },
  "book": {
    "series": $SERIES, "vault": $VAULT, "bond": $BOND, "cap": "1000000", "least_deposit": "100",
    "fees": { "transfer": 2, "withdraw": 3 },
    "start_slot": $start_slot, "period_slots": 4800, "deadline_slots": 900, "grace_slots": 43200, "kept": 16,
    "genesis_ms": $((genesis_s * 1000)), "slot_ms": $((slot_s * 1000))
  },
  "ledger": { "relay": "$RELAY", "genesis_hash": "$genesis_hash", "account": $LEDGER_ACCOUNT, "rent_weeks": 1 },
  "setup": { "stake": 100000, "deposits_kept": 64, "payouts_kept": 32 }
}
JSON
"$BANK_BUILD/src/app/pp-bank" --config "$WORK/bank.json" --check

say "pp-bank setup: it prints the bank's ledger key, then waits for its account"
"$BANK_BUILD/src/app/pp-bank" setup --config "$WORK/bank.json" >"$WORK/setup.log" 2>&1 &
setup_pid=$!
trap 'kill "$setup_pid" 2>/dev/null || true' EXIT
deadline=$((SECONDS + 120))
until key=$(sed -n "s/^the bank's ledger key: \([0-9a-f]*\)$/\1/p" "$WORK/setup.log") && [[ -n "$key" ]]; do
  ((SECONDS < deadline)) || die "pp-bank setup printed no ledger key: $(cat "$WORK/setup.log")"
  kill -0 "$setup_pid" 2>/dev/null || die "pp-bank setup ended: $(cat "$WORK/setup.log")"
  sleep 1
done
operation_flow bank-ledger "$KEYS/reserve1.key" "$KEYS/reserve2.key" "$KEYS/reserve3.key" -- \
  new-account --from "$RESERVE_ACCOUNT_ID" --id "$LEDGER_ACCOUNT" --account-key "$key" \
  --amount 600000000 -f 1000
say "the bank's ledger account $LEDGER_ACCOUNT made; the setup makes the series, the vault and the bond"
if ! wait "$setup_pid"; then
  die "pp-bank setup failed: $(tail -20 "$WORK/setup.log")"
fi
trap - EXIT
tail -3 "$WORK/setup.log"

say "the bank"
"$BANK_BUILD/src/app/pp-bank" --config "$WORK/bank.json" >"$WORK/bank.log" 2>&1 &
echo $! >"$BANK_PID"
deadline=$((SECONDS + 60))
until port=$(sed -n 's/.*http port \([0-9][0-9]*\).*/\1/p' "$WORK/bank.log" | head -1) && [[ -n "$port" ]]; do
  ((SECONDS < deadline)) || die "the bank did not start: $(tail -20 "$WORK/bank.log")"
  sleep 1
done
say "the bank serves on port $port"

"$BANK_BUILD/src/e2e/pp_bank_e2e" --port "$port" --client "$PP_LEDGER_BUILD_DIR/app/pp-client" --relay "$RELAY" \
  --payer "$PAYER" --payer-key "$payer_key"
say "PASSED; the network and the bank keep running: live.sh ... stop"
