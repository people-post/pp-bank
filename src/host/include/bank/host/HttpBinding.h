#ifndef PP_BANK_HOST_HTTP_BINDING_H
#define PP_BANK_HOST_HTTP_BINDING_H

#include "bank/host/Teller.h"

#include "common/Error.h"

#include <cstddef>
#include <memory>
#include <string>

namespace pp::bank::host {

struct HttpOptions {
  /** The address to listen on, and the port; 0: any free port (tests). */
  std::string host{"127.0.0.1"};
  int port{0};
  /** The calls' path: `POST <base>/<call>` (CALLS § Bindings); empty or starting with `/`, without a trailing one. */
  std::string base;
  /** The most bytes one request may take, line, headers and body together. */
  size_t requestMaxBytes{256 * 1024};
  /** The most time one request may take to arrive. */
  int requestMaxMs{10'000};
  /** HTTPS: the certificate chain and its private key, PEM files; both or neither (HTTP). */
  std::string tlsCertFile;
  std::string tlsKeyFile;
};

/**
 * CALLS' HTTP binding: `POST <base>/<call>` with the request's JSON as the body, answered with the call's status and
 * JSON. A call name the bank doesn't know answers `unsupported` (the bank's own answer). HTTPS on pp::http's TLS
 * server when the options name a certificate and key, with the same bounds on each request; else plain HTTP (behind a
 * front that terminates TLS, or on loopback).
 */
class HttpBinding {
public:
  HttpBinding(Teller& teller, HttpOptions options);
  /** Stops. */
  ~HttpBinding();
  HttpBinding(const HttpBinding&) = delete;
  HttpBinding& operator=(const HttpBinding&) = delete;

  /** Binds and serves on a thread of its own; the port it listens on. Once. */
  Roe<int> start();
  /** Stops serving and joins the thread. Idempotent. */
  void stop();

private:
  struct Server;
  std::unique_ptr<Server> server_;
};

} // namespace pp::bank::host

#endif
