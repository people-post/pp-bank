#include "bank/host/HttpBinding.h"

#include <server.h>
#include <ssl.h>

#include <thread>

namespace pp::bank::host {

struct HttpBinding::Server {
  Teller& teller;
  HttpOptions options;
  std::unique_ptr<httplib::Server> http;
  std::thread thread;
  bool started{false};

  static httplib::ServerConfig config(const HttpOptions& options) {
    httplib::ServerConfig config;
    config.limits.request_max = options.requestMaxBytes;
    config.limits.payload_max = options.requestMaxBytes;
    config.timeouts.server_request_msec = options.requestMaxMs;
    return config;
  }

  /** HTTPS when both PEM files are named (with the same limits), else HTTP. */
  static std::unique_ptr<httplib::Server> make(const HttpOptions& options) {
#ifdef CPPHTTPLIB_SSL_ENABLED
    if (!options.tlsCertFile.empty() && !options.tlsKeyFile.empty()) {
      return std::make_unique<httplib::SSLServer>(options.tlsCertFile.c_str(), options.tlsKeyFile.c_str(), nullptr,
                                                  nullptr, nullptr, config(options));
    }
#endif
    return std::make_unique<httplib::Server>(config(options));
  }

  Server(Teller& t, HttpOptions o) : teller(t), options(std::move(o)), http(make(options)) {}

  bool tls() const { return !options.tlsCertFile.empty() || !options.tlsKeyFile.empty(); }
};

HttpBinding::HttpBinding(Teller& teller, HttpOptions options)
    : server_(std::make_unique<Server>(teller, std::move(options))) {
  server_->http->Post(server_->options.base + "/([^/]+)", [this](const httplib::Request& req, httplib::Response& res) {
    const auto answer = server_->teller.call(req.matches[1].str(), req.body);
    res.status = answer.status;
    res.set_content(answer.json, "application/json");
  });
}

HttpBinding::~HttpBinding() {
  stop();
}

Roe<int> HttpBinding::start() {
  if (server_->started) {
    return Error("the HTTP binding is started already");
  }
  const auto& options = server_->options;
  if (server_->tls()) {
#ifdef CPPHTTPLIB_SSL_ENABLED
    if (options.tlsCertFile.empty() || options.tlsKeyFile.empty()) {
      return Error("HTTPS needs both a certificate and a key file");
    }
    if (!server_->http->is_valid()) {
      return Error("HTTPS: can't load the certificate " + options.tlsCertFile + " with the key " + options.tlsKeyFile);
    }
#else
    return Error("HTTPS: this build's pp::http has no TLS (PP_CORE_HTTP_TLS)");
#endif
  }
  int port = options.port;
  if (port == 0) {
    port = server_->http->bind_to_any_port(options.host);
    if (port <= 0) {
      return Error("the HTTP binding can't bind " + options.host);
    }
  } else if (!server_->http->bind_to_port(options.host, port)) {
    return Error("the HTTP binding can't bind " + options.host + ":" + std::to_string(port));
  }
  server_->started = true;
  server_->thread = std::thread([this] { server_->http->listen_after_bind(); });
  server_->http->wait_until_ready();
  return port;
}

void HttpBinding::stop() {
  if (!server_->started) {
    return;
  }
  server_->http->stop();
  if (server_->thread.joinable()) {
    server_->thread.join();
  }
}

} // namespace pp::bank::host
