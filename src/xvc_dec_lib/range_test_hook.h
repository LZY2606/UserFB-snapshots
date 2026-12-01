/******************************************************************************
* Copyright (C) 2018, Divideon.
*
* This library is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* This library is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with this library; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*
* This library is also available under a commercial license.
* Please visit https://xvc.io/license/ for more information.
******************************************************************************/

#ifndef XVC_DEC_LIB_RANGE_TEST_HOOK_H_
#define XVC_DEC_LIB_RANGE_TEST_HOOK_H_

#include <cstddef>

namespace xvc {

// Read-only instrumentation for tests driving DecodeRange. The hook is
// installed per calling thread with SetRangeExecHook; the range engine keeps
// using the hook that was current when DecodeRange was entered, so a hook
// implementation may be called from the ThreadDecoder worker threads and
// must be thread safe.
class RangeExecHook {
public:
  virtual ~RangeExecHook() {}
  // Fired once at the entry of every actual PictureDecoder::Decode call.
  virtual void OnPictureDecoderDecode() {}
  // Fired when a new production reconstruction slot (and its primary
  // YuvPicture) is allocated.
  virtual void OnProductionSlotCreated() {}
  // Reports the number of production reconstruction slots currently kept
  // in the engine pool after a slot allocation.
  virtual void OnResidentSlots(size_t live_slots) {}
};

// Install the hook used by the next DecodeRange call on this thread.
// Pass nullptr to disable instrumentation.
void SetRangeExecHook(RangeExecHook* hook);

}  // namespace xvc

#endif  // XVC_DEC_LIB_RANGE_TEST_HOOK_H_
