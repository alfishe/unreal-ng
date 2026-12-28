// DeviceState::UltraGs (emulator/state/devicestate.h): the Sprinter ISA Ultra GS card's report for every automation
// surface (docs/inprogress/2026-12-27-ultrags), built beside the card so shared code names no card type

#include "emulator/state/devicestate.h"

#include "emulator/emulatorcontext.h"
#include "emulator/io/sprinter/isa/cards/isaultragscard.h"
#include "emulator/ports/models/portdecoder_sprinter.h"

namespace DeviceState
{

StateNode UltraGs(EmulatorContext* context)
{
    StateNode out = StateNode::Object();
    auto* decoder = context ? dynamic_cast<PortDecoder_Sprinter*>(context->pPortDecoder) : nullptr;
    StateNode cards = StateNode::Array();
    if (decoder)
    {
        for (int n = 0; n < SprinterIsaBus::kSlots; ++n)
        {
            auto* card = dynamic_cast<sprinterisa::IsaUltraGsCard*>(decoder->GetIsaBus().Card(n));
            if (!card)
                continue;
            StateNode c = StateNode::Object();
            c["slot"] = n + 1;
            card->Describe(c);
            cards.push(c);
        }
    }
    if (cards.size() == 0)
    {
        out["available"] = false;
        out["description"] = "no Ultra GS card: a SPRINTER with [ISA] Slot1=ULTRAGS (or create with sprinter "
                             "isa_slot1 = ultrags)";
        return out;
    }
    out["available"] = true;
    out["cards"] = cards;
    return out;
}

}  // namespace DeviceState
