# pp-bank

A small bank anyone may run beside a node: accounts in `pp_credit` held 1:1 in a vault on pp-ledger, every movement
answered by a signed receipt, and each period's books committed on the ledger so every customer can check its own
balance. The design is pp-specs [programs/bank](https://github.com/people-post/pp-specs/tree/main/programs/bank).

What is here now is the contract (`pp::bank_contract`): the bytes a bank and its customers both make and check; the
engine (`pp::bank_engine`): the bank's state, journal and calls; and the host's pieces (`pp::bank_host`): the calls'
HTTP and Amp bindings, the settings, the data folder and the mesh peer; and the `pp-bank` binary, which starts them
together ([docs/CONFIGURATION.md](docs/CONFIGURATION.md)). [AGENTS.md](AGENTS.md) and [docs/BUILD.md](docs/BUILD.md)
say how to build it.
