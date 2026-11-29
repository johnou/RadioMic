#include "RadioListener.h"
#include <Block.h>
#include <stdlib.h>

struct RadioListener {
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    dispatch_queue_t queue;
    AudioObjectPropertyListenerBlock block;
};

OSStatus RadioListenerCreate(AudioObjectID object, AudioObjectPropertyAddress address,
                             dispatch_queue_t queue, AudioObjectPropertyListenerBlock block,
                             RadioListener **result) {
    *result = NULL;
    RadioListener *listener = malloc(sizeof(*listener));
    if (!listener) return kAudioHardwareUnspecifiedError;
    listener->object = object;
    listener->address = address;
    listener->queue = queue;
    dispatch_retain(queue);
    // HAL matches the exact block pointer at removal. Swift may bridge the same
    // closure to a new Objective-C block each time it crosses a C API boundary.
    listener->block = Block_copy(block);
    OSStatus status = AudioObjectAddPropertyListenerBlock(object, &address, queue, listener->block);
    if (status == noErr) {
        *result = listener;
    } else {
        Block_release(listener->block);
        dispatch_release(queue);
        free(listener);
    }
    return status;
}

void RadioListenerDestroy(RadioListener *listener) {
    if (!listener) return;
    AudioObjectRemovePropertyListenerBlock(listener->object, &listener->address,
                                           listener->queue, listener->block);
    Block_release(listener->block);
    dispatch_release(listener->queue);
    free(listener);
}
