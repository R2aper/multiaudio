#define COBJMACROS
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <stdbool.h>
#include <windows.h>

// Some magic shit
static const GUID clsid_enumerator = {
    0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID iid_enumerator = {
    0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID iid_endpoint_volume = {
    0x5CDF2C82, 0x841E, 0x4546, {0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A}};

static bool com_owned;

typedef struct {
  void *endpoint; // IAudioEndpointVolume*
  float original_level;
  int original_mute;
  bool level_changed;
  bool mute_changed;

} volume_t;

bool volume_create(void) {
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  com_owned = SUCCEEDED(hr);
  return com_owned || hr == RPC_E_CHANGED_MODE;
}

void volume_destory(void) {
  if (com_owned)
    CoUninitialize();
  com_owned = false;
}

bool volume_open(volume_t *v, const wchar_t *device_id) {
  IMMDeviceEnumerator *enumerator = NULL;
  IMMDevice *device = NULL;
  IAudioEndpointVolume *ep = NULL;
  BOOL mute = FALSE;

  *v = (volume_t){0};

  if (SUCCEEDED(CoCreateInstance(&clsid_enumerator, NULL, CLSCTX_ALL, &iid_enumerator,
                                 (void **)&enumerator)) &&
      SUCCEEDED(IMMDeviceEnumerator_GetDevice(enumerator, device_id, &device)))
    IMMDevice_Activate(device, &iid_endpoint_volume, CLSCTX_ALL, NULL, (void **)&ep);

  if (device)
    IMMDevice_Release(device);
  if (enumerator)
    IMMDeviceEnumerator_Release(enumerator);
  if (!ep)
    return false;

  if (FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(ep, &v->original_level)) ||
      FAILED(IAudioEndpointVolume_GetMute(ep, &mute))) {
    IAudioEndpointVolume_Release(ep);
    return false;
  }

  v->original_mute = mute;
  v->endpoint = ep;

  return true;
}

bool volume_get(const volume_t *v, float *level, bool *muted) {
  IAudioEndpointVolume *ep = (IAudioEndpointVolume *)v->endpoint;
  BOOL mute = FALSE;
  if (!ep || FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(ep, level)) ||
      FAILED(IAudioEndpointVolume_GetMute(ep, &mute)))
    return false;
  *muted = mute != FALSE;

  return true;
}

void volume_set(volume_t *v, float level) {
  IAudioEndpointVolume *ep = (IAudioEndpointVolume *)v->endpoint;
  if (!ep)
    return;

  level = level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level;
  if (SUCCEEDED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(ep, level, NULL)))
    v->level_changed = true;
}

void volume_set_mute(volume_t *v, bool muted) {
  IAudioEndpointVolume *ep = (IAudioEndpointVolume *)v->endpoint;
  if (ep && SUCCEEDED(IAudioEndpointVolume_SetMute(ep, muted, NULL)))
    v->mute_changed = true;
}

void volume_restore(volume_t *v) {
  IAudioEndpointVolume *ep = (IAudioEndpointVolume *)v->endpoint;
  if (!ep)
    return;
  if (v->level_changed)
    IAudioEndpointVolume_SetMasterVolumeLevelScalar(ep, v->original_level, NULL);
  if (v->mute_changed)
    IAudioEndpointVolume_SetMute(ep, v->original_mute, NULL);

  v->level_changed = v->mute_changed = false;
}

void volume_close(volume_t *v) {
  if (!v->endpoint)
    return;

  volume_restore(v);
  IAudioEndpointVolume_Release((IAudioEndpointVolume *)v->endpoint);
  v->endpoint = NULL;
}
