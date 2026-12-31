#pragma once

#include <memory>

#include "dream/runtime/arcade_settings.h"

namespace dream {
class System;
namespace aw {
class Machine;
}
namespace boot {

class ArcadeSettings {
public:
    virtual ~ArcadeSettings() = default;
    virtual std::span<const ArcadeSettingEntry> entries() const noexcept = 0;
    virtual void on_machine_ready(aw::Machine& machine) = 0;
    // Called by the render thread. The guest thread owns all settings reads and writes.
    virtual void request(ArcadeSettingChange change) = 0;
    virtual std::span<const ArcadeSettingState> update(System& sys, bool stopping = false) = 0;
};

using ArcadeSettingsFactory = std::unique_ptr<ArcadeSettings> (*)();

}  // namespace boot
}  // namespace dream
