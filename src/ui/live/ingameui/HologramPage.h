// license:GPLv3+

#pragma once

#include "InGameUIPage.h"

#ifdef ENABLE_XR

namespace VPX::InGameUI
{

// Light copies of tables standing in the room (experimental), see HologramRoom
class HologramPage final : public InGameUIPage
{
public:
   HologramPage();

private:
   void BuildPage() override;
};

}

#endif
