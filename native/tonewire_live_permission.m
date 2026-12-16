// SPDX-License-Identifier: MIT
/*
 * Microphone permission, the one part of live input that is not CoreAudio.
 *
 * CoreAudio never reports a refusal: an input the user has not allowed simply delivers
 * zeros, which looks exactly like a guitar with its volume knob down. So the UI asks
 * here first and can say which of the two it is.
 */
#import <AVFoundation/AVFoundation.h>

#include "tonewire_live.h"

int tonewire_live_mic_permission(void) {
    if (@available(macOS 10.14, *)) {
        return (int)[AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    }
    return 3; /* Before Mojave there was nothing to ask. */
}

void tonewire_live_request_mic_permission(void) {
    if (@available(macOS 10.14, *)) {
        if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] !=
            AVAuthorizationStatusNotDetermined) {
            return;
        }
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                 completionHandler:^(BOOL granted) { (void)granted; }];
    }
}
