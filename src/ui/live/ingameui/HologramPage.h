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
   void Render(float elapsedS) override;

private:
   void BuildPage() override;
   bool m_wasBusy = false;
};

class HolodeckHelpPage final : public InGameUIPage
{
public:
   HolodeckHelpPage();

private:
   void BuildPage() override;
};

class OpenTablePage final : public InGameUIPage
{
public:
   OpenTablePage();

private:
   void BuildPage() override;
};

}

#endif
