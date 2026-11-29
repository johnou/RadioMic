#pragma once
#include <CoreAudio/CoreAudio.h>

typedef struct RadioListener RadioListener;

OSStatus RadioListenerCreate(AudioObjectID object, AudioObjectPropertyAddress address,
                             dispatch_queue_t _Nonnull queue, AudioObjectPropertyListenerBlock _Nonnull block,
                             RadioListener * _Nullable * _Nonnull listener);
void RadioListenerDestroy(RadioListener * _Nullable listener);
