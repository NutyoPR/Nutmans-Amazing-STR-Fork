
#include <Games/Skyrim/Interface/IMenu.h>

void IMenu::SetFlag(uint32_t auiFlag)
{
    uiMenuFlags |= auiFlag;
}

void IMenu::ClearFlag(uint32_t auiFlag)
{
    uiMenuFlags &= ~auiFlag;
}

void IMenu::Accept(CallbackProcessor* apProcessor)
{
    // Menus registered by the game have their own. STR's menus (see PartyDialogueMenu) override it.
}
