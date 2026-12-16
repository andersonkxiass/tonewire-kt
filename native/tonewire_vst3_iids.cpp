// SPDX-License-Identifier: MIT
/*
 * The interface identifiers for the VST3 interfaces this host uses.
 *
 * VST3 headers *declare* an interface's UID and leave exactly one translation unit to
 * *define* it. The SDK does this in `public.sdk/source/vst/vstinitiids.cpp`, which is not
 * vendored here — only `pluginterfaces` is — so it is done explicitly, and only for the
 * interfaces actually touched. Adding an interface to the host means adding it here too,
 * and the linker will say so if it is forgotten.
 */

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"

namespace Steinberg {
namespace Vst {

DEF_CLASS_IID(IComponent)
DEF_CLASS_IID(IAudioProcessor)
DEF_CLASS_IID(IHostApplication)
DEF_CLASS_IID(IEventList)
DEF_CLASS_IID(IParameterChanges)
DEF_CLASS_IID(IParamValueQueue)
DEF_CLASS_IID(IAttributeList)
DEF_CLASS_IID(IMessage)
DEF_CLASS_IID(IConnectionPoint)
DEF_CLASS_IID(IEditController)
DEF_CLASS_IID(IComponentHandler)

} // namespace Vst

DEF_CLASS_IID(IPlugView)
DEF_CLASS_IID(IPlugFrame)

} // namespace Steinberg
