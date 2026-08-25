#pragma once
#include "InputDevice.h"
#include <xtl.h>

struct RawInputState;

// Merge the state of all connected pads (1-4) into one, so any controller
// controls the game the same way. Returns false if no controller is connected.
bool XboxGetMergedXinputState(XINPUT_STATE &mergedState);

class XinputDevice :
	public InputDevice
{
public:
	XinputDevice();
	virtual int UpdateState(InputState &input_state);
	virtual bool IsPad() { return true; }
	int UpdateRawStateSingle(RawInputState &rawState);
private:
	void ApplyDiff(XINPUT_STATE &state, InputState &input_state);
	int gamepad_idx;
	int check_delay;
	XINPUT_STATE prevState;
};

