// pp-bank: the bank's process (projects/host DESIGN, docs/CONFIGURATION.md).

#include "bank/host/Host.h"
#include "bank/host/HostConfig.h"
#include "bank/host/SetupRun.h"

#include "common/LogText.h"
#include "common/Logger.h"
#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <thread>

namespace {

std::atomic<bool> g_stop{false};

void onSignal(int) {
  g_stop.store(true);
}

void usage(const char* argv0) {
  std::cout << "Usage: " << argv0 << " [setup] [--config <file>] [--check]\n"
            << "\n"
            << "Runs the bank: CALLS over HTTP and Amp, the operator's status page.\n"
            << "\n"
            << "  setup            With the bank stopped: make its series, vault and bond on the ledger\n"
            << "                   from its ledger account, each once the one before is final; a later\n"
            << "                   run picks up where one ended (projects/ledger DESIGN)\n"
            << "  --config <file>  The settings (else PP_BANK_CONFIG; docs/CONFIGURATION.md)\n"
            << "  --check          Read the settings and exit: 0 when they make a bank\n"
            << "  --version        Show the build and exit\n"
            << "  --help           Show this help\n";
}

} // namespace

int main(int argc, char** argv) {
  bool check = false;
  bool setup = false;
  for (int i = 1; i < argc; ++i) {
    if (i == 1 && std::strcmp(argv[i], "setup") == 0) {
      setup = true;
      continue;
    }
    if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
      usage(argv[0]);
      return 0;
    }
    if (std::strcmp(argv[i], "--version") == 0) {
      std::cout << "pp-bank " << pp::core::BuildIdentity() << "\n";
      return 0;
    }
    if (std::strcmp(argv[i], "--check") == 0) {
      check = true;
    } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
      ++i;
    } else {
      std::cerr << "pp-bank: unknown argument " << argv[i] << "\n";
      usage(argv[0]);
      return 2;
    }
  }

  auto log = pp::logging::getLogger("pp-bank");
  const auto path = pp::bank::host::hostConfigPath(argc, argv);
  auto config = pp::bank::host::loadHostConfig(path);
  if (!config) {
    std::cerr << "pp-bank: " << config.error().message << "\n";
    return 1;
  }
  if (check) {
    std::cout << "pp-bank: the settings make a bank" << (path.empty() ? "" : " (" + path + ")") << "\n";
    return 0;
  }

  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  if (setup) {
    const auto end = pp::bank::host::runSetup(
        config.value(), [] { return g_stop.load(); }, [](const std::string& line) { std::cout << line << std::endl; });
    if (!end) {
      std::cerr << "pp-bank setup: " << end.error().message << "\n";
      return 1;
    }
    switch (end.value()) {
      case pp::bank::host::SetupEnd::Done:
        return 0;
      case pp::bank::host::SetupEnd::Stopped:
        return 1;
      case pp::bank::host::SetupEnd::Interrupted:
        std::cout << "stopped: a later run picks up where this one ended" << std::endl;
        return 3;
    }
    return 1;
  }
  auto host = pp::bank::host::Host::start(config.value());
  if (!host) {
    std::cerr << "pp-bank: " << host.error().message << "\n";
    return 1;
  }
  // A log names the peer shortened and the address by kind (CS029, CS031); /status shows the audience whole.
  log.info << "pp-bank " << pp::core::BuildIdentity() << " serving as " << pp::logging::LogId(host.value()->audience())
           << ": http port " << host.value()->httpPort() << ", amp "
           << pp::logging::LogAddress(host.value()->ampAddress())
           << (host.value()->statusEndpoint().empty() ? std::string() : ", status " + host.value()->statusEndpoint());
  while (!g_stop.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  log.info << "pp-bank stopping";
  host.value().reset();
  return 0;
}
