#import <AVFoundation/AVFoundation.h>

#include "video.h"

#include <math.h>
#include <stdlib.h>

struct Video {
    CFTypeRef reader; // an AVAssetReader with one output
    int width;
    int height;
};

// wait_for calls start with a block to call when it is done, and waits for it.
static void wait_for(void (^start)(dispatch_block_t done))
{
    dispatch_semaphore_t finished = dispatch_semaphore_create(0);
    start(^{
        dispatch_semaphore_signal(finished);
    });
    dispatch_semaphore_wait(finished, DISPATCH_TIME_FOREVER);
}

static AVAssetTrack *video_track(AVURLAsset *asset)
{
    __block AVAssetTrack *track = nil;
    wait_for(^(dispatch_block_t done) {
        [asset loadTracksWithMediaType:AVMediaTypeVideo
                     completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
                         track = tracks.firstObject;
                         done();
                     }];
    });
    if (track != nil) {
        wait_for(^(dispatch_block_t done) {
            [track loadValuesAsynchronouslyForKeys:@[ @"naturalSize", @"preferredTransform", @"timeRange" ]
                                 completionHandler:done];
        });
    }
    return track;
}

// upright_composition draws track turned as it is meant to be seen and scaled
// to fit in max_side, a frame every frame_ms.
static AVVideoComposition *upright_composition(AVAssetTrack *track, int max_side, int frame_ms, int *width,
                                               int *height)
{
    CGAffineTransform turn = track.preferredTransform;
    CGRect shown = CGRectApplyAffineTransform((CGRect){ CGPointZero, track.naturalSize }, turn);
    double scale = fmin(1.0, max_side / fmax(shown.size.width, shown.size.height));
    *width = (int)fmax(1.0, round(shown.size.width * scale));
    *height = (int)fmax(1.0, round(shown.size.height * scale));
    CGAffineTransform placed = CGAffineTransformConcat(
        CGAffineTransformConcat(turn, CGAffineTransformMakeTranslation(-shown.origin.x, -shown.origin.y)),
        CGAffineTransformMakeScale(scale, scale));

    AVMutableVideoCompositionLayerInstruction *layer =
        [AVMutableVideoCompositionLayerInstruction videoCompositionLayerInstructionWithAssetTrack:track];
    [layer setTransform:placed atTime:kCMTimeZero];
    AVMutableVideoCompositionInstruction *instruction = [AVMutableVideoCompositionInstruction videoCompositionInstruction];
    instruction.timeRange = track.timeRange;
    instruction.layerInstructions = @[ layer ];
    AVMutableVideoComposition *composition = [AVMutableVideoComposition videoComposition];
    composition.renderSize = CGSizeMake(*width, *height);
    composition.frameDuration = CMTimeMake(frame_ms, 1000);
    composition.instructions = @[ instruction ];
    return composition;
}

Video *video_open(const char *path, int max_side, int frame_ms, int *width, int *height)
{
    @autoreleasepool {
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(path)] options:nil];
        AVAssetTrack *track = video_track(asset);
        if (track == nil) {
            return nullptr;
        }
        AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
        AVAssetReaderVideoCompositionOutput *output = [AVAssetReaderVideoCompositionOutput
            assetReaderVideoCompositionOutputWithVideoTracks:@[ track ]
                                               videoSettings:@{
                                                   (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)
                                               }];
        output.videoComposition = upright_composition(track, max_side, frame_ms, width, height);
        if (reader == nil || ![reader canAddOutput:output]) {
            return nullptr;
        }
        [reader addOutput:output];
        if (![reader startReading]) {
            return nullptr;
        }
        Video *video = malloc(sizeof *video);
        if (video == nullptr) {
            return nullptr;
        }
        *video = (Video){ CFBridgingRetain(reader), *width, *height };
        return video;
    }
}

// copy_rgb copies pixels, BGRA, into rgb when they are as large as video's.
static bool copy_rgb(const Video *video, CVPixelBufferRef pixels, uint8_t *rgb)
{
    if ((int)CVPixelBufferGetWidth(pixels) != video->width || (int)CVPixelBufferGetHeight(pixels) != video->height) {
        return false;
    }
    CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
    const uint8_t *base = CVPixelBufferGetBaseAddress(pixels);
    size_t row_bytes = CVPixelBufferGetBytesPerRow(pixels);
    for (size_t y = 0; y < (size_t)video->height; y++) {
        const uint8_t *bgra = base + y * row_bytes;
        for (size_t x = 0; x < (size_t)video->width; x++, bgra += 4, rgb += 3) {
            rgb[0] = bgra[2];
            rgb[1] = bgra[1];
            rgb[2] = bgra[0];
        }
    }
    CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
    return true;
}

bool video_read(Video *video, uint8_t *rgb, int64_t *at_ms)
{
    @autoreleasepool {
        AVAssetReader *reader = (__bridge AVAssetReader *)video->reader;
        CMSampleBufferRef sample = [reader.outputs.firstObject copyNextSampleBuffer];
        if (sample == nullptr) {
            return false;
        }
        CMTime at = CMSampleBufferGetPresentationTimeStamp(sample);
        *at_ms = CMTimeConvertScale(at, 1000, kCMTimeRoundingMethod_RoundHalfAwayFromZero).value;
        CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
        bool read = pixels != nullptr && copy_rgb(video, pixels, rgb);
        CFRelease(sample);
        return read;
    }
}

void video_close(Video *video)
{
    if (video == nullptr) {
        return;
    }
    @autoreleasepool {
        AVAssetReader *reader = CFBridgingRelease(video->reader);
        [reader cancelReading];
    }
    free(video);
}
