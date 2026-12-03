// host_save.cpp -- HOST_SAVEAT: the game saved as the save menu does (host_gl.cpp)
#include "common.h"
#include "PCSave.h"
#include "ps4_platform.h"

void
HostSaveTest(void)
{
	int8 r = PcSaveHelper.SaveSlot(0);
	PS4_Log("[host] SaveSlot(0): %d", r);
	PcSaveHelper.PopulateSlotInfo();
	PS4_Log("[host] slot info read back");
}
