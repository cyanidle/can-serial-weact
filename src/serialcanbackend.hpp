#pragma once

#include <memory>

namespace radapter {
class Instance;
class Loop;
namespace can {
struct CanConfig;
class CanBackend;
}
}

namespace weact {

std::shared_ptr<radapter::can::CanBackend> openSerialCan(
    radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance* inst);

}
