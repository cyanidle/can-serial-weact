#include "radapter/can.hpp"
#include "radapter/worker.hpp"

#include "serialcanbackend.hpp"

RADAPTER_PLUGIN(WeactSerialCan, "serialcan-weact") {
    radapter::can::RegisterCanBackend(radapter, "serialcan-weact",
        [](radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance* inst) {
            return weact::openSerialCan(config, loop, inst);
        });
}
