// license:GPLv3+

#pragma once

// Name of the time zone of the device, like Europe/Berlin, empty if it is unknown
string GetTimeZoneName();

// Approximate position (degrees, positive north and east) of a place in this time zone: enough to know when the sun rises and sets, without asking for the real position
bool GetTimeZoneLocation(const string& name, float& latitude, float& longitude);
