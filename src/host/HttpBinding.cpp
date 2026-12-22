#include "bank/host/HttpBinding.h"

#include <server.h>

#include <thread>

namespace pp::bank::host {

struct HttpBinding::Server {
  Teller& teller;
  HttpOptions options;
  httplib::Server http;
  std::thread thread;
  bool started{false};

  static httplib::ServerConfig config(const HttpOptions& options) {
    httplib::ServerConfig config;
    config.limits.request_max = options.requestMaxBytes;
    config.limits.payload_max = options.requestMaxBytes;
    config.timeouts.server_request_msec = options.requestMaxMs;
    return config;
  }

  Server(Teller& t, HttpOptions o) : teller(t), options(std::move(o)), http(config(options)) {}
};

HttpBinding::HttpBinding(Teller& teller, HttpOptions options)
    : server_(std::make_unique<Server>(teller, std::move(options))) {
  server_->http.Post(server_->options.base + "/([^/]+)", [this](const httplib::Request& req, httplib::Response& res) {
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
  int port = server_->options.port;
  if (port == 0) {
    port = server_->http.bind_to_any_port(server_->options.host);
    if (port <= 0) {
      return Error("the HTTP binding can't bind " + server_->options.host);
    }
  } else if (!server_->http.bind_to_port(server_->options.host, port)) {
    return Error("the HTTP binding can't bind " + server_->options.host + ":" + std::to_string(port));
  }
  server_->started = true;
  server_->thread = std::thread([this] { server_->http.listen_after_bind(); });
  server_->http.wait_until_ready();
  return port;
}

void HttpBinding::stop() {
  if (!server_->started) {
    return;
  }
  server_->http.stop();
  if (server_->thread.joinable()) {
    server_->thread.join();
  }
}

} // namespace pp::bank::host
