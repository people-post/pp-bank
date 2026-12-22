#include "bank/host/AmpBinding.h"

#include "bank/contract/Calls.h"
#include "bank/contract/Refusal.h"

#include "amp/L3/ChannelPolicy.h"
#include "common/ValueJson.h"

#include <string>

namespace pp::bank::host {

AmpBinding::AmpBinding(amp::AmpGuest guest)
    : server_(std::move(guest), amp::RequestServerOptions{
                                    {}, {}, {}, [this](std::function<void()> run) { worker_.Post(std::move(run)); }}) {}

AmpBinding::~AmpBinding() {
  server_.Stop();
  worker_.Stop();
}

Roe<std::unique_ptr<AmpBinding>> AmpBinding::serve(Teller& teller, amp::AmpGuest guest, AmpOptions options) {
  if (guest.LocalPeerId() != teller.audience()) {
    return Error("the bank's audience isn't the node's PeerId");
  }
  std::unique_ptr<AmpBinding> binding(new AmpBinding(std::move(guest)));
  amp::ServedProtocol protocol;
  protocol.protocol_id = std::string(AMP_PROTOCOL);
  protocol.policy = amp::ControlJsonChannelPolicy(options.requestDeadline);
  auto reply = protocol.policy;
  reply.max_message_bytes = options.maxAnswerBytes;
  protocol.reply_policy = reply;
  protocol.request_deadline = options.requestDeadline;
  protocol.max_per_peer = options.maxPerPeer;
  protocol.max_total = options.maxTotal;
  auto served = binding->server_.Serve(
      std::move(protocol), [&teller](amp::ServedRequest request, std::shared_ptr<amp::ServedReply> served) {
        const auto text =
            answer(teller, std::string_view(reinterpret_cast<const char*>(request.body.data()), request.body.size()));
        served->Reply(std::vector<uint8_t>(text.begin(), text.end()));
      });
  if (!served) {
    return served.error();
  }
  return binding;
}

std::string AmpBinding::answer(Teller& teller, std::string_view message) {
  const auto envelope = common::ParseObject(std::string(message));
  if (!envelope) {
    return contract::refusalJson(contract::Refusal::InvalidRequest);
  }
  const auto call = envelope.value().getString("call");
  const auto* request = envelope.value().getObject("request");
  if (!call || !request) {
    return contract::refusalJson(contract::Refusal::InvalidRequest);
  }
  return teller.call(*call, common::DumpJson(*request)).json;
}

} // namespace pp::bank::host
