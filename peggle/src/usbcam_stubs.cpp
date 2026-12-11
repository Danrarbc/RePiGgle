// Xbox Live Vision camera (XUsbcam*) imports.
//
// Peggle can use the camera for player pictures. ReXGlue 0.10 doesn't
// implement these kernel exports, so they're stubbed here (not in the SDK,
// which RePiGgle2 shares) to report that no camera is attached.

#include <rex/hook.h>

namespace {
// Win32 ERROR_DEVICE_NOT_CONNECTED, as the camera API returns when no camera
// is plugged in.
constexpr uint32_t kErrorDeviceNotConnected = 0x48F;
}  // namespace

REX_STUB_RETURN(__imp__XUsbcamCreate, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamDestroy, 0)
REX_STUB_RETURN(__imp__XUsbcamGetConfig, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamGetState, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamGetView, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamReadFrame, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamReset, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamSetCaptureMode, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamSetConfig, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamSetView, kErrorDeviceNotConnected)
REX_STUB_RETURN(__imp__XUsbcamSnapshot, kErrorDeviceNotConnected)
