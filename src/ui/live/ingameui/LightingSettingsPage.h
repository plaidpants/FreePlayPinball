// license:GPLv3+

#pragma once

#include "InGameUIPage.h"

namespace VPX::InGameUI
{

// All what changes the lighting of the scene in the headset. Otherwise, these settings are split between the table, graphics and VR pages
class LightingSettingsPage final : public InGameUIPage
{
public:
   LightingSettingsPage();
   void Open(bool isBackwardAnimation) override;
   void Close(bool isBackwardAnimation) override;

private:
   void BuildPage() override;
   void OnLightingChanged();
};

}
