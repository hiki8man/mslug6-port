#include "aw/aw_pad.h"

namespace dream::aw {

std::uint16_t dc_to_aw_buttons(std::uint16_t dc) noexcept {
    // The panel word is active low. Keep each arcade button independent so the game's
    // input settings determine what it does.
    std::uint16_t aw = 0xFFFFu;
    const auto down = [dc](std::uint16_t mask) { return (dc & mask) == 0; };
    const auto set = [&aw](std::uint16_t mask, bool pressed) {
        if (pressed)
            aw = static_cast<std::uint16_t>(aw & ~mask);
    };
    set(1u << 2, down(maple::kA));    // Button 1
    set(1u << 1, down(maple::kB));    // Button 2
    set(1u << 0, down(maple::kC));    // Button 3
    set(1u << 3, down(maple::kStart));
    set(1u << 4, down(maple::kUp));
    set(1u << 5, down(maple::kDown));
    set(1u << 6, down(maple::kLeft));
    set(1u << 7, down(maple::kRight));
    set(1u << 10, down(maple::kX));   // Button 4
    set(1u << 9, down(maple::kY));    // Button 5
    set(1u << 8, down(maple::kZ));    // Button 6
    set(1u << 13, down(1u << 14));   // DC Up2 -> SERVICE
    set(1u << 14, down(1u << 15));   // DC Down2 -> TEST
    return aw;
}

maple::Reply Pad::handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                         maple::Payload& out) {
    switch (command) {
        case maple::kDeviceRequest:
        case maple::kAllStatusReq: {
            out.u32(maple::kInput);
            out.u32(0xFF663F00u);  // Atomiswave panel identification word
            out.u32(0);
            out.u32(0);
            out.u8(0xFF);  // area code
            out.u8(0);     // connector direction
            out.str("Atomiswave Controller", 30);
            out.str("Produced By or Under License From SEGA ENTERPRISES,LTD.", 60);
            out.u16(0x01AE);
            out.u16(0x01F4);
            if (command == maple::kAllStatusReq) {
                const char* extra = "Version 1.000,2005/01/01,315-6214-AB   ,Atomiswave Panel";
                for (const char* p = extra; *p; ++p)
                    out.u8(static_cast<std::uint8_t>(*p));
                while (out.bytes().size() % 4)
                    out.u8(0);
                return maple::kDeviceStatusAll;
            }
            return maple::kDeviceStatus;
        }
        case maple::kGetCondition: {
            if (nwords < 1 || args[0] != maple::kInput)
                return maple::kUnknownFunction;
            ++condition_reads;
            out.u32(maple::kInput);
            out.u16(dc_to_aw_buttons(state.buttons));
            // Six axes: the panel's travel, centred at 0x80.
            out.u8(state.joy_x);
            out.u8(state.joy_y);
            out.u8(state.rtrigger);
            out.u8(state.ltrigger);
            out.u8(state.joy2_x);
            out.u8(state.joy2_y);
            return maple::kDataTransfer;
        }
        case maple::kDeviceReset:
        case maple::kDeviceKill:
            return maple::kDeviceReply;
        default:
            return maple::kUnknownCommand;
    }
}

}  // namespace dream::aw
