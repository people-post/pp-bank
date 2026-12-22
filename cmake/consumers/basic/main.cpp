#include "bank/contract/Receipt.h"

#include <cstdio>

int main() {
  std::printf("%.*s\n", static_cast<int>(pp::bank::contract::STATEMENT_DOMAIN.size()),
              pp::bank::contract::STATEMENT_DOMAIN.data());
  return 0;
}
