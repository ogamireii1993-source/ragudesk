#import "mac_metal_view.hpp"
#include "../../core/keycodes.hpp"
#include "../../core/protocol.hpp"

#import <IOKit/hidsystem/IOLLEvent.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_set>

static const void* const kRenderQueueKey = &kRenderQueueKey;

static NSString* const kMetalShaderSource = @R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VertexOut {
    float4 position [[position]];
    float2 texCoord;
};

vertex VertexOut vertexMain(uint vid [[vertex_id]], constant float4& rect [[buffer(0)]]) {
    const float2 pos[4] = {
        float2(-1.0, -1.0),
        float2( 1.0, -1.0),
        float2(-1.0,  1.0),
        float2( 1.0,  1.0)
    };
    const float2 uv[4] = {
        float2(0.0, 1.0),
        float2(1.0, 1.0),
        float2(0.0, 0.0),
        float2(1.0, 0.0)
    };
    VertexOut out;
    out.position = float4(pos[vid].x * rect.z + rect.x, pos[vid].y * rect.w + rect.y, 0.0, 1.0);
    out.texCoord = uv[vid];
    return out;
}

static float3 sampleYUV(VertexOut in, texture2d<float> texY, texture2d<float> texUV,
                        float4 range, float4 coefficients) {
    constexpr sampler s(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float y = texY.sample(s, in.texCoord).r;
    float2 uv = texUV.sample(s, in.texCoord).rg;

    float yf = (y - range.x) * range.y;
    float2 chroma = (uv - range.z) * range.w;
    float r = yf + coefficients.x * chroma.y;
    float g = yf + dot(coefficients.yz, chroma);
    float b = yf + coefficients.w * chroma.x;
    return clamp(float3(r, g, b), 0.0, 1.0);
}

fragment float4 fragmentSDR(VertexOut in [[stage_in]],
                            texture2d<float> texY  [[texture(0)]],
                            texture2d<float> texUV [[texture(1)]],
                            constant float4& range [[buffer(0)]],
                            constant float4& coefficients [[buffer(1)]]) {
    return float4(sampleYUV(in, texY, texUV, range, coefficients), 1.0);
}

fragment float4 fragmentBGRA(VertexOut in [[stage_in]],
                             texture2d<float> texBGRA [[texture(0)]]) {
    constexpr sampler s(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    return texBGRA.sample(s, in.texCoord);
}

static float3 pq_eotf(float3 n) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float3 p = pow(max(n, 0.0), float3(1.0 / m2));
    float3 num = max(p - c1, 0.0);
    float3 den = max(c2 - c3 * p, 1e-5);
    return pow(num / den, float3(1.0 / m1)) * 100.0; // opticalOutputScale=100.0 -> 1.0 == 100 nits, 100.0 == 10000 nits
}

fragment float4 fragmentHDR(VertexOut in [[stage_in]],
                            texture2d<float> texY  [[texture(0)]],
                            texture2d<float> texUV [[texture(1)]],
                            constant float4& range [[buffer(0)]]) {
    const float4 bt2020 = float4(1.4746, -0.16455, -0.57135, 1.8814);
    return float4(pq_eotf(sampleYUV(in, texY, texUV, range, bt2020)), 1.0);
}
)MSL";

@implementation NDMetalView {
    id<MTLDevice> _device;
    id<MTLCommandQueue> _cmdQueue;
    id<MTLRenderPipelineState> _pipeline;
    id<MTLRenderPipelineState> _bgraPipeline;
    id<MTLRenderPipelineState> _hdrPipeline;
    bool _isHdrLayerActive;
    CVMetalTextureCacheRef _texCache;
    CAMetalLayer* _metalLayer;
    NSTrackingArea* _trackingArea;

    dispatch_queue_t _renderQueue;
    std::mutex _pbMutex;
    CVPixelBufferRef _pendingPB;
    BOOL _pendingHdr10;
    std::atomic<bool> _renderScheduled;
    std::atomic<bool> _alive;

    std::mutex _boundsMutex;
    NSSize _cachedViewSize;
    NSRect _videoDrawRectPoints;

    NSCursor* _remoteCursor;
    NSCursor* _invisibleCursor;
    BOOL _cursorHidden;
    std::unordered_set<uint16_t> _pressedKeys;
}

+ (Class)layerClass {
    return [CAMetalLayer class];
}

- (CALayer*)makeBackingLayer {
    CAMetalLayer* layer = [CAMetalLayer layer];
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    // Keep at most one pending presentation. The render worker (never the
    // main thread) waits for a drawable, while newer decoded frames coalesce.
    layer.maximumDrawableCount = 2;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (srgb) {
        layer.colorspace = srgb;
        CGColorSpaceRelease(srgb);
    }
    if (@available(macOS 10.13, *)) {
        layer.displaySyncEnabled = YES; // Present complete images at vblank.
        layer.allowsNextDrawableTimeout = YES;
    }
    return layer;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (self) {
        self.wantsLayer = YES;
        _metalLayer = (CAMetalLayer*)self.layer;
        _device = MTLCreateSystemDefaultDevice();
        _mapCmdToCtrl = YES;
        _relativeMouseMode = NO;
        _pendingPB = nullptr;
        _renderScheduled = false;
        _alive = true;
        _cachedViewSize = frameRect.size;
        _videoDrawRectPoints = self.bounds;

        NSImage* blankImg = [[NSImage alloc] initWithSize:NSMakeSize(1, 1)];
        [blankImg lockFocus];
        [[NSColor clearColor] set];
        NSRectFill(NSMakeRect(0, 0, 1, 1));
        [blankImg unlockFocus];
        _invisibleCursor = [[NSCursor alloc] initWithImage:blankImg hotSpot:NSZeroPoint];

        dispatch_queue_attr_t qattr = dispatch_queue_attr_make_with_qos_class(
            DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
        _renderQueue = dispatch_queue_create("com.novadesk.metal", qattr);
        dispatch_queue_set_specific(_renderQueue, kRenderQueueKey, const_cast<void*>(kRenderQueueKey), nullptr);

        if (!_device) {
            NSLog(@"RaguDesk: Metal device unavailable on this Mac");
            return self;
        }
        _metalLayer.device = _device;
        _cmdQueue = [_device newCommandQueue];

        NSError* err = nil;
        id<MTLLibrary> lib = [_device newLibraryWithSource:kMetalShaderSource options:nil error:&err];
        if (!lib) {
            NSLog(@"RaguDesk: Failed to compile Metal shader library: %@", err);
        } else {
            MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
            desc.vertexFunction = [lib newFunctionWithName:@"vertexMain"];
            desc.fragmentFunction = [lib newFunctionWithName:@"fragmentSDR"];
            desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            _pipeline = [_device newRenderPipelineStateWithDescriptor:desc error:&err];
            if (!_pipeline) {
                NSLog(@"RaguDesk: Failed to create Metal pipeline state: %@", err);
            }

            desc.fragmentFunction = [lib newFunctionWithName:@"fragmentBGRA"];
            _bgraPipeline = [_device newRenderPipelineStateWithDescriptor:desc error:&err];

            desc.fragmentFunction = [lib newFunctionWithName:@"fragmentHDR"];
            desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
            _hdrPipeline = [_device newRenderPipelineStateWithDescriptor:desc error:&err];
        }
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nullptr, _device, nullptr, &_texCache);
        [self updateDrawableSize];
        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    }
    return self;
}

- (void)shutdown {
    bool wasAlive = _alive.exchange(false);
    {
        std::lock_guard<std::mutex> lk(_pbMutex);
        if (_pendingPB) {
            CVPixelBufferRelease(_pendingPB);
            _pendingPB = nullptr;
        }
    }
    if (_relativeMouseMode) {
        _relativeMouseMode = NO;
        CGAssociateMouseAndMouseCursorPosition(true);
        [NSCursor unhide];
    }
    if (wasAlive && _renderQueue && dispatch_get_specific(kRenderQueueKey) != kRenderQueueKey) {
        dispatch_sync(_renderQueue, ^{});
    }
    if (_texCache) {
        CFRelease(_texCache);
        _texCache = nullptr;
    }
}

- (void)dealloc {
    [self shutdown];
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    [self updateDrawableSize];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self updateDrawableSize];
}

- (void)setFrameSize:(NSSize)newSize {
    [super setFrameSize:newSize];
    {
        std::lock_guard<std::mutex> lk(_boundsMutex);
        _cachedViewSize = newSize;
    }
    [self updateDrawableSize];
}

- (void)layout {
    [super layout];
    {
        std::lock_guard<std::mutex> lk(_boundsMutex);
        _cachedViewSize = self.bounds.size;
    }
    [self updateDrawableSize];
}

- (void)updateDrawableSize {
    CGFloat scale = self.window ? self.window.backingScaleFactor
                                : (_metalLayer.contentsScale > 0 ? _metalLayer.contentsScale : 2.0);
    if (scale <= 0.0) scale = 2.0;
    _metalLayer.contentsScale = scale;
    NSRect b = self.bounds;
    _metalLayer.drawableSize = CGSizeMake(std::max<CGFloat>(1.0, std::round(b.size.width * scale)),
                                          std::max<CGFloat>(1.0, std::round(b.size.height * scale)));
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackingArea) {
        [self removeTrackingArea:_trackingArea];
    }
    NSTrackingAreaOptions opts = NSTrackingMouseMoved | NSTrackingActiveInKeyWindow |
                                 NSTrackingInVisibleRect | NSTrackingCursorUpdate;
    _trackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:opts owner:self userInfo:nil];
    [self addTrackingArea:_trackingArea];
}

- (BOOL)isPointOverOverlaySubview:(NSPoint)winPoint {
    if (!self.superview || !self.window) return NO;
    NSPoint sp = [self.superview convertPoint:winPoint fromView:nil];
    NSView* hit = [self.superview hitTest:sp];
    return hit != nil && hit != self && ![hit isDescendantOf:self];
}

- (void)cursorUpdate:(NSEvent*)event {
    if (_relativeMouseMode) return;
    if (event && [self isPointOverOverlaySubview:event.locationInWindow]) {
        [[NSCursor arrowCursor] set];
        return;
    }
    if (_cursorHidden && _invisibleCursor) {
        [_invisibleCursor set];
    } else if (_remoteCursor) {
        [_remoteCursor set];
    } else {
        [[NSCursor arrowCursor] set];
    }
}

- (void)setRelativeMouseMode:(BOOL)relativeMouseMode {
    if (_relativeMouseMode == relativeMouseMode) return;
    _relativeMouseMode = relativeMouseMode;
    if (relativeMouseMode) {
        if (self.window) {
            [self.window makeFirstResponder:self];
            NSRect winRect = [self convertRect:self.bounds toView:nil];
            NSRect scrRect = [self.window convertRectToScreen:winRect];
            CGFloat primaryH = NSScreen.screens.count > 0
                ? NSScreen.screens.firstObject.frame.size.height
                : (self.window.screen ? self.window.screen.frame.size.height : 0.0);
            if (primaryH > 0.0) {
                CGWarpMouseCursorPosition(CGPointMake(NSMidX(scrRect), primaryH - NSMidY(scrRect)));
            }
        }
        CGAssociateMouseAndMouseCursorPosition(false);
        [NSCursor hide];
    } else {
        CGAssociateMouseAndMouseCursorPosition(true);
        [NSCursor unhide];
    }
}

- (void)submitPixelBuffer:(CVPixelBufferRef)pixelBuffer hdr10:(BOOL)hdr10 {
    if (!pixelBuffer || !_alive) return;
    CVPixelBufferRetain(pixelBuffer);
    {
        std::lock_guard<std::mutex> lk(_pbMutex);
        if (!_alive) {
            CVPixelBufferRelease(pixelBuffer);
            return;
        }
        if (_pendingPB) {
            // Drop stale unrendered frame so latency never builds up
            CVPixelBufferRelease(_pendingPB);
        }
        _pendingPB = pixelBuffer;
        _pendingHdr10 = hdr10;
    }
    if (!_renderScheduled.exchange(true)) {
        __weak NDMetalView* weakSelf = self;
        dispatch_async(_renderQueue, ^{
            NDMetalView* s = weakSelf;
            if (s) [s renderDrainOnQueue];
        });
    }
}

- (void)renderDrainOnQueue {
    @autoreleasepool {
        _renderScheduled = false;
        if (!_alive || !_pipeline || !_texCache || !_cmdQueue) return;

        CVPixelBufferRef pb = nullptr;
        BOOL hdr10 = NO;
        {
            std::lock_guard<std::mutex> lk(_pbMutex);
            pb = _pendingPB;
            hdr10 = _pendingHdr10;
            _pendingPB = nullptr;
        }
        if (!pb) return;

        size_t w = CVPixelBufferGetWidth(pb);
        size_t h = CVPixelBufferGetHeight(pb);
        OSType pixFmt = CVPixelBufferGetPixelFormatType(pb);
        const bool isBGRA = (pixFmt == kCVPixelFormatType_32BGRA);
        const bool isP010 = (pixFmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
                             pixFmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);
        const bool isNV12 = (pixFmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                             pixFmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
        // The decoded storage format and transfer are independent. A 10-bit
        // SDR source stays SDR, and a PQ stream remains PQ on NV12 fallback.
        const bool wantHdr = !isBGRA && hdr10;
        if (!w || !h || (isBGRA && !_bgraPipeline) || (wantHdr && !_hdrPipeline) ||
            (!isBGRA && ((!isNV12 && !isP010) || CVPixelBufferGetPlaneCount(pb) != 2))) {
            CVPixelBufferRelease(pb);
            return;
        }

        if (wantHdr != _isHdrLayerActive) {
            CVMetalTextureCacheFlush(_texCache, 0);
            if (wantHdr) {
                _metalLayer.pixelFormat = MTLPixelFormatRGBA16Float;
                if (@available(macOS 10.15, *)) {
                    _metalLayer.wantsExtendedDynamicRangeContent = YES;
                    if ([CAEDRMetadata respondsToSelector:@selector(HDR10MetadataWithDisplayInfo:contentInfo:opticalOutputScale:)]) {
                        _metalLayer.EDRMetadata = [CAEDRMetadata HDR10MetadataWithDisplayInfo:nil
                                                                                   contentInfo:nil
                                                                            opticalOutputScale:100.0];
                    }
                }
                CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearITUR_2020);
                if (!cs) {
                    cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearDisplayP3);
                }
                if (cs) {
                    _metalLayer.colorspace = cs;
                    CGColorSpaceRelease(cs);
                }
            } else {
                _metalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
                if (@available(macOS 10.15, *)) {
                    _metalLayer.wantsExtendedDynamicRangeContent = NO;
                    _metalLayer.EDRMetadata = nil;
                }
                CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                if (cs) {
                    _metalLayer.colorspace = cs;
                    CGColorSpaceRelease(cs);
                }
            }
            _isHdrLayerActive = wantHdr;
        }

        CVMetalTextureRef yTexRef = nullptr;
        CVMetalTextureRef uvTexRef = nullptr;
        id<MTLRenderPipelineState> activePipe = _pipeline;

        if (isBGRA && _bgraPipeline) {
            CVReturn r0 = CVMetalTextureCacheCreateTextureFromImage(
                kCFAllocatorDefault, _texCache, pb, nullptr,
                MTLPixelFormatBGRA8Unorm, w, h, 0, &yTexRef);
            if (r0 != kCVReturnSuccess || !yTexRef) {
                if (yTexRef) CFRelease(yTexRef);
                CVPixelBufferRelease(pb);
                return;
            }
            activePipe = _bgraPipeline;
        } else {
            size_t uvW = CVPixelBufferGetWidthOfPlane(pb, 1);
            size_t uvH = CVPixelBufferGetHeightOfPlane(pb, 1);
            if (uvW == 0) uvW = w / 2;
            if (uvH == 0) uvH = h / 2;
            if (w == 0 || h == 0 || uvW == 0 || uvH == 0) {
                CVPixelBufferRelease(pb);
                return;
            }

            MTLPixelFormat yFmt = isP010 ? MTLPixelFormatR16Unorm : MTLPixelFormatR8Unorm;
            MTLPixelFormat uvFmt = isP010 ? MTLPixelFormatRG16Unorm : MTLPixelFormatRG8Unorm;
            CVReturn r0 = CVMetalTextureCacheCreateTextureFromImage(
                kCFAllocatorDefault, _texCache, pb, nullptr, yFmt, w, h, 0, &yTexRef);
            CVReturn r1 = CVMetalTextureCacheCreateTextureFromImage(
                kCFAllocatorDefault, _texCache, pb, nullptr, uvFmt, uvW, uvH, 1, &uvTexRef);

            if (r0 != kCVReturnSuccess || r1 != kCVReturnSuccess || !yTexRef || !uvTexRef) {
                if (yTexRef) CFRelease(yTexRef);
                if (uvTexRef) CFRelease(uvTexRef);
                CVPixelBufferRelease(pb);
                return;
            }
            activePipe = wantHdr ? _hdrPipeline : _pipeline;
        }

        id<MTLTexture> texY = CVMetalTextureGetTexture(yTexRef);
        id<MTLTexture> texUV = uvTexRef ? CVMetalTextureGetTexture(uvTexRef) : nil;
        id<CAMetalDrawable> drawable = [_metalLayer nextDrawable];

        if (!drawable || !texY || (!isBGRA && !texUV)) {
            if (yTexRef) CFRelease(yTexRef);
            if (uvTexRef) CFRelease(uvTexRef);
            CVPixelBufferRelease(pb);
            return;
        }

        float sx = 1.0f, sy = 1.0f;
        {
            std::lock_guard<std::mutex> lk(_boundsMutex);
            float vw = static_cast<float>(std::max<CGFloat>(1.0, _cachedViewSize.width));
            float vh = static_cast<float>(std::max<CGFloat>(1.0, _cachedViewSize.height));
            float srcAR = static_cast<float>(w) / static_cast<float>(h);
            float dstAR = vw / vh;
            if (dstAR > srcAR) {
                sx = srcAR / dstAR;
            } else {
                sy = dstAR / srcAR;
            }
            float drawW = vw * sx;
            float drawH = vh * sy;
            _videoDrawRectPoints = NSMakeRect((vw - drawW) * 0.5, (vh - drawH) * 0.5, drawW, drawH);
        }

        float rectUniform[4] = {0.0f, 0.0f, sx, sy};

        MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = drawable.texture;
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].clearColor = MTLClearColorMake(0.04, 0.05, 0.07, 1.0);
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;

        id<MTLCommandBuffer> cmd = [_cmdQueue commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rp];
        if (!enc) {
            CFRelease(yTexRef);
            if (uvTexRef) CFRelease(uvTexRef);
            CVPixelBufferRelease(pb);
            return;
        }
        [enc setRenderPipelineState:activePipe];
        [enc setVertexBytes:rectUniform length:sizeof(rectUniform) atIndex:0];
        [enc setFragmentTexture:texY atIndex:0];
        if (!isBGRA && texUV) {
            [enc setFragmentTexture:texUV atIndex:1];
            const bool full = pixFmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
                              pixFmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
            // Convert normalized samples to digital code values, then remove
            // the exact black/neutral offsets (64/512 in narrow-range P010).
            const float scale = isP010 ? 65535.0f / 64.0f : 255.0f;
            const float unit = isP010 ? 4.0f : 1.0f;
            const float fullMax = isP010 ? 1023.0f : 255.0f;
            const float range[4] = {
                full ? 0.0f : 16.0f * unit / scale,
                scale / (full ? fullMax : 219.0f * unit),
                128.0f * unit / scale,
                scale / (full ? fullMax : 224.0f * unit)
            };
            [enc setFragmentBytes:range length:sizeof(range) atIndex:0];
            if (!wantHdr) {
                const float bt709[4] = {1.5748f, -0.187324f, -0.468124f, 1.8556f};
                const float bt601[4] = {1.402f, -0.344136f, -0.714136f, 1.772f};
                CFTypeRef matrix = CVBufferGetAttachment(pb, kCVImageBufferYCbCrMatrixKey, nullptr);
                const bool use601 = matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
                [enc setFragmentBytes:(use601 ? bt601 : bt709) length:sizeof(bt709) atIndex:1];
            }
        }
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [enc endEncoding];

        // Keep CVPixelBuffer & Metal texture wrappers alive until GPU finishes rendering!
        [cmd addCompletedHandler:^(id<MTLCommandBuffer> cb) {
            (void)cb;
            if (yTexRef) CFRelease(yTexRef);
            if (uvTexRef) CFRelease(uvTexRef);
            CVPixelBufferRelease(pb);
        }];

        [cmd presentDrawable:drawable];
        [cmd commit];

        // If a newer frame arrived while encoding, schedule immediately
        bool hasMore = false;
        {
            std::lock_guard<std::mutex> lk(_pbMutex);
            hasMore = (_pendingPB != nullptr);
        }
        if (hasMore && !_renderScheduled.exchange(true)) {
            __weak NDMetalView* weakSelf = self;
            dispatch_async(_renderQueue, ^{
                NDMetalView* s = weakSelf;
                if (s) [s renderDrainOnQueue];
            });
        }
    }
}

- (void)updateRemoteCursorRGBA:(const uint8_t*)rgba
                         width:(uint16_t)width
                        height:(uint16_t)height
                          hotX:(uint16_t)hotX
                          hotY:(uint16_t)hotY
                       visible:(BOOL)visible {
    BOOL overOverlay = NO;
    if (self.window) {
        NSPoint winPt = [self.window mouseLocationOutsideOfEventStream];
        overOverlay = [self isPointOverOverlaySubview:winPt];
    }
    if (!visible) {
        _cursorHidden = YES;
        if (!_relativeMouseMode) {
            if (overOverlay) {
                [[NSCursor arrowCursor] set];
            } else if (_invisibleCursor) {
                [_invisibleCursor set];
            }
        }
        return;
    }
    if (!rgba || width == 0 || height == 0) {
        _cursorHidden = NO;
        _remoteCursor = nil;
        if (!_relativeMouseMode) {
            [[NSCursor arrowCursor] set];
        }
        return;
    }

    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:nullptr
                      pixelsWide:width
                      pixelsHigh:height
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace
                     bytesPerRow:width * 4
                    bitsPerPixel:32];
    if (!rep) return;
    std::memcpy([rep bitmapData], rgba, static_cast<size_t>(width) * height * 4);
    NSImage* img = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
    [img addRepresentation:rep];
    _remoteCursor = [[NSCursor alloc] initWithImage:img hotSpot:NSMakePoint(hotX, hotY)];
    _cursorHidden = NO;
    if (!_relativeMouseMode) {
        if (overOverlay) {
            [[NSCursor arrowCursor] set];
        } else {
            [_remoteCursor set];
        }
    }
}

// ============================================================================
// Mouse Input
// ============================================================================
- (NSPoint)normalizedPointForEvent:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    NSRect r;
    {
        std::lock_guard<std::mutex> lk(_boundsMutex);
        r = _videoDrawRectPoints;
    }
    if (r.size.width <= 1 || r.size.height <= 1) r = self.bounds;
    float nx = static_cast<float>((p.x - r.origin.x) / std::max<CGFloat>(1.0, r.size.width));
    float ny = 1.0f - static_cast<float>((p.y - r.origin.y) / std::max<CGFloat>(1.0, r.size.height));
    nx = std::clamp(nx, 0.0f, 1.0f);
    ny = std::clamp(ny, 0.0f, 1.0f);
    return NSMakePoint(nx, ny);
}

- (void)dispatchMouseMove:(NSEvent*)event {
    if (!_onMouseMove) return;
    if (!_relativeMouseMode && event && [self isPointOverOverlaySubview:event.locationInWindow]) {
        [[NSCursor arrowCursor] set];
        return;
    }
    if (_relativeMouseMode) {
        if (event.deltaX == 0.0 && event.deltaY == 0.0) return;
        _onMouseMove(static_cast<float>(event.deltaX), static_cast<float>(event.deltaY), YES);
    } else {
        // The host coalesces absolute positions. A time gate here would
        // drop the final event of a short movement or drag.
        NSPoint np = [self normalizedPointForEvent:event];
        _onMouseMove(static_cast<float>(np.x), static_cast<float>(np.y), NO);
    }
}

- (void)mouseMoved:(NSEvent*)event { [self dispatchMouseMove:event]; }
- (void)mouseDragged:(NSEvent*)event { [self dispatchMouseMove:event]; }
- (void)rightMouseDragged:(NSEvent*)event { [self dispatchMouseMove:event]; }
- (void)otherMouseDragged:(NSEvent*)event { [self dispatchMouseMove:event]; }

- (void)mouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    if (_onMouseButton) _onMouseButton(1, YES, static_cast<float>(np.x), static_cast<float>(np.y));
}
- (void)mouseUp:(NSEvent*)event {
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    if (_onMouseButton) _onMouseButton(1, NO, static_cast<float>(np.x), static_cast<float>(np.y));
}
- (void)rightMouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    if (_onMouseButton) _onMouseButton(3, YES, static_cast<float>(np.x), static_cast<float>(np.y));
}
- (void)rightMouseUp:(NSEvent*)event {
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    if (_onMouseButton) _onMouseButton(3, NO, static_cast<float>(np.x), static_cast<float>(np.y));
}
- (void)otherMouseDown:(NSEvent*)event {
    [self.window makeFirstResponder:self];
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    uint8_t btn = (event.buttonNumber == 2) ? 2 : (event.buttonNumber == 3 ? 4 : 5);
    if (_onMouseButton) _onMouseButton(btn, YES, static_cast<float>(np.x), static_cast<float>(np.y));
}
- (void)otherMouseUp:(NSEvent*)event {
    NSPoint np = _relativeMouseMode ? NSMakePoint(-1.0, -1.0) : [self normalizedPointForEvent:event];
    uint8_t btn = (event.buttonNumber == 2) ? 2 : (event.buttonNumber == 3 ? 4 : 5);
    if (_onMouseButton) _onMouseButton(btn, NO, static_cast<float>(np.x), static_cast<float>(np.y));
}

- (void)scrollWheel:(NSEvent*)event {
    if (!_onMouseWheel) return;
    float dx = static_cast<float>(event.scrollingDeltaX);
    float dy = static_cast<float>(event.scrollingDeltaY);
    if (event.hasPreciseScrollingDeltas) {
        dx *= 0.12f;
        dy *= 0.12f;
    }
    if (dx != 0.0f || dy != 0.0f) {
        _onMouseWheel(dx, dy);
    }
}

// ============================================================================
// Keyboard Input
// ============================================================================
- (uint16_t)mapEventModifiers:(NSEventModifierFlags)f {
    uint16_t m = novadesk::MOD_NONE;
    if (f & NSEventModifierFlagShift) m |= novadesk::MOD_LSHIFT;
    if (f & NSEventModifierFlagControl) m |= novadesk::MOD_LCTRL;
    if (f & NSEventModifierFlagOption) m |= novadesk::MOD_LALT;
    if (f & NSEventModifierFlagCommand) m |= (_mapCmdToCtrl ? novadesk::MOD_LCTRL : novadesk::MOD_LGUI);
    if (f & NSEventModifierFlagCapsLock) m |= novadesk::MOD_CAPS;
    return m;
}

- (uint16_t)remapHidIfCmd:(uint16_t)hid {
    if (_mapCmdToCtrl) {
        if (hid == novadesk::ND_KEY_LGUI) return novadesk::ND_KEY_LCTRL;
        if (hid == novadesk::ND_KEY_RGUI) return novadesk::ND_KEY_RCTRL;
    }
    return hid;
}

- (BOOL)handleLocalHotkeys:(NSEvent*)event {
    NSEventModifierFlags flags = event.modifierFlags;
    BOOL ctrlOpt = (flags & NSEventModifierFlagControl) && (flags & NSEventModifierFlagOption);
    uint16_t hid = novadesk::macos_vk_to_hid(event.keyCode);

    if (ctrlOpt && hid == novadesk::ND_KEY_F) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"fullscreen");
        return YES;
    }
    if (ctrlOpt && (hid == novadesk::ND_KEY_G || (_relativeMouseMode && hid == novadesk::ND_KEY_ESCAPE))) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"mouselock");
        return YES;
    }
    if (ctrlOpt && hid == novadesk::ND_KEY_H) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"hud");
        return YES;
    }
    if (ctrlOpt && hid == novadesk::ND_KEY_M) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"mute");
        return YES;
    }
    if (ctrlOpt && hid == novadesk::ND_KEY_V) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"mic");
        return YES;
    }
    if (ctrlOpt && hid == novadesk::ND_KEY_Q) {
        [self releaseAllPressedKeys];
        if (_onHotkey) _onHotkey(@"quit");
        return YES;
    }
    return NO;
}

- (BOOL)performKeyEquivalent:(NSEvent*)event {
    id fr = self.window ? self.window.firstResponder : nil;
    BOOL editingText = ([fr isKindOfClass:[NSText class]] || [fr isKindOfClass:[NSTextView class]]);
    if (self.window.isKeyWindow && (!editingText || _relativeMouseMode)) {
        if (fr != self) {
            [self.window makeFirstResponder:self];
        }
        [self handleKeyDownEvent:event];
        return YES;
    }
    return [super performKeyEquivalent:event];
}

- (void)handleKeyDownEvent:(NSEvent*)event {
    if ([self handleLocalHotkeys:event]) return;
    if (event.isARepeat) return;
    uint16_t hid = [self remapHidIfCmd:novadesk::macos_vk_to_hid(event.keyCode)];
    if (hid != novadesk::ND_KEY_UNKNOWN) {
        _pressedKeys.insert(hid);
        if (_onKeyEvent) {
            _onKeyEvent(hid, YES, [self mapEventModifiers:event.modifierFlags]);
        }
    }
}

- (void)handleKeyUpEvent:(NSEvent*)event {
    uint16_t hid = [self remapHidIfCmd:novadesk::macos_vk_to_hid(event.keyCode)];
    if (hid != novadesk::ND_KEY_UNKNOWN) {
        _pressedKeys.erase(hid);
        if (_onKeyEvent) {
            _onKeyEvent(hid, NO, [self mapEventModifiers:event.modifierFlags]);
        }
    }
}

- (void)handleFlagsChangedEvent:(NSEvent*)event {
    uint16_t vk = event.keyCode;
    uint16_t hid = [self remapHidIfCmd:novadesk::macos_vk_to_hid(vk)];
    if (hid == novadesk::ND_KEY_UNKNOWN) return;

    NSEventModifierFlags f = event.modifierFlags;
    BOOL down = NO;
    switch (vk) {
        case 0x38: down = (f & NX_DEVICELSHIFTKEYMASK) != 0; break;
        case 0x3C: down = (f & NX_DEVICERSHIFTKEYMASK) != 0; break;
        case 0x3B: down = (f & NX_DEVICELCTLKEYMASK) != 0; break;
        case 0x3E: down = (f & NX_DEVICERCTLKEYMASK) != 0; break;
        case 0x3A: down = (f & NX_DEVICELALTKEYMASK) != 0; break;
        case 0x3D: down = (f & NX_DEVICERALTKEYMASK) != 0; break;
        case 0x37: down = (f & NX_DEVICELCMDKEYMASK) != 0; break;
        case 0x36: down = (f & NX_DEVICERCMDKEYMASK) != 0; break;
        case 0x39: down = (f & NSEventModifierFlagCapsLock) != 0; break;
        default: break;
    }
    if (down) {
        _pressedKeys.insert(hid);
    } else {
        _pressedKeys.erase(hid);
    }
    if (_onKeyEvent) {
        _onKeyEvent(hid, down, [self mapEventModifiers:f]);
    }
}

- (void)keyDown:(NSEvent*)event {
    [self handleKeyDownEvent:event];
}

- (void)keyUp:(NSEvent*)event {
    [self handleKeyUpEvent:event];
}

- (void)flagsChanged:(NSEvent*)event {
    [self handleFlagsChangedEvent:event];
}

- (void)releaseAllPressedKeys {
    if (_pressedKeys.empty()) return;
    if (_onKeyEvent) {
        for (uint16_t hid : _pressedKeys) {
            _onKeyEvent(hid, NO, novadesk::MOD_NONE);
        }
    }
    _pressedKeys.clear();
}

// ============================================================================
// Drag & Drop File Transfer
// ============================================================================
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    NSPasteboard* pb = [sender draggingPasteboard];
    if ([[pb types] containsObject:NSPasteboardTypeFileURL]) {
        return NSDragOperationCopy;
    }
    return NSDragOperationNone;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    NSPasteboard* pb = [sender draggingPasteboard];
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[[NSURL class]]
                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count == 0 || !_onDropFiles) return NO;
    NSMutableArray<NSString*>* paths = [NSMutableArray arrayWithCapacity:urls.count];
    for (NSURL* u in urls) {
        if (u.path) [paths addObject:u.path];
    }
    if (paths.count > 0) {
        _onDropFiles(paths);
        return YES;
    }
    return NO;
}

@end
