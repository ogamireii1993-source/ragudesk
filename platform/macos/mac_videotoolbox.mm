#include "mac_videotoolbox.hpp"

#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <cstring>

namespace novadesk {

namespace {

struct NalSlice {
    const uint8_t* ptr;
    size_t len;
};

std::vector<NalSlice> split_annexb(const uint8_t* data, size_t len) {
    std::vector<NalSlice> out;
    if (!data || len < 4) return out;

    size_t i = 0;
    auto find_sc = [&](size_t start, size_t& sc_pos, size_t& sc_len) -> bool {
        for (size_t p = start; p + 2 < len; ++p) {
            if (data[p] == 0 && data[p + 1] == 0) {
                if (data[p + 2] == 1) {
                    sc_pos = p;
                    sc_len = 3;
                    return true;
                }
                if (p + 3 < len && data[p + 2] == 0 && data[p + 3] == 1) {
                    sc_pos = p;
                    sc_len = 4;
                    return true;
                }
            }
        }
        return false;
    };

    size_t sc_pos = 0, sc_len = 0;
    if (!find_sc(0, sc_pos, sc_len)) return out;
    i = sc_pos + sc_len;

    while (i < len) {
        size_t next_pos = 0, next_len = 0;
        if (find_sc(i, next_pos, next_len)) {
            if (next_pos > i) out.push_back({data + i, next_pos - i});
            i = next_pos + next_len;
        } else {
            out.push_back({data + i, len - i});
            break;
        }
    }
    return out;
}

} // namespace

// ============================================================================
// MacVTDecoder
// ============================================================================
MacVTDecoder::~MacVTDecoder() {
    std::lock_guard<std::mutex> lk(mu_);
    reset_session();
}

void MacVTDecoder::reset_session() {
    if (latest_pb_) {
        CVPixelBufferRelease(latest_pb_);
        latest_pb_ = nullptr;
    }
    if (session_) {
        VTDecompressionSessionWaitForAsynchronousFrames(session_);
        VTDecompressionSessionInvalidate(session_);
        CFRelease(session_);
        session_ = nullptr;
    }
    if (fmt_desc_) {
        CFRelease(fmt_desc_);
        fmt_desc_ = nullptr;
    }
}

bool MacVTDecoder::init(VideoCodec codec) {
    std::lock_guard<std::mutex> lk(mu_);
    reset_session();
    vps_.clear();
    sps_.clear();
    pps_.clear();
    params_dirty_ = false;
    codec_ = codec;
    return true;
}

void MacVTDecoder::vt_output_callback(void* decompressionOutputRefCon,
                                      void*,
                                      OSStatus status,
                                      VTDecodeInfoFlags,
                                      CVImageBufferRef imageBuffer,
                                      CMTime,
                                      CMTime) {
    if (status != noErr || !imageBuffer) return;
    auto* self = static_cast<MacVTDecoder*>(decompressionOutputRefCon);
    if (self->latest_pb_) {
        CVPixelBufferRelease(self->latest_pb_);
    }
    self->latest_pb_ = CVPixelBufferRetain(imageBuffer);
}

bool MacVTDecoder::rebuild_format_and_session() {
    if (sps_.empty() || pps_.empty()) return false;
    if (codec_ == VideoCodec::HEVC && vps_.empty()) return false;

    reset_session();

    OSStatus status = noErr;
    if (codec_ == VideoCodec::H264) {
        const uint8_t* ptrs[2] = {sps_.data(), pps_.data()};
        const size_t sizes[2] = {sps_.size(), pps_.size()};
        status = CMVideoFormatDescriptionCreateFromH264ParameterSets(
            kCFAllocatorDefault, 2, ptrs, sizes, 4, &fmt_desc_);
    } else {
        const uint8_t* ptrs[3] = {vps_.data(), sps_.data(), pps_.data()};
        const size_t sizes[3] = {vps_.size(), sps_.size(), pps_.size()};
        status = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
            kCFAllocatorDefault, 3, ptrs, sizes, 4, nullptr, &fmt_desc_);
    }
    if (status != noErr || !fmt_desc_) return false;

    @autoreleasepool {
        NSDictionary* decSpec = @{
            (__bridge NSString*)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES
        };
        NSDictionary* pbAttrs = @{
            (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:
                @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
            (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey: @YES,
            (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}
        };

        VTDecompressionOutputCallbackRecord cb{};
        cb.decompressionOutputCallback = &MacVTDecoder::vt_output_callback;
        cb.decompressionOutputRefCon = this;

        status = VTDecompressionSessionCreate(
            kCFAllocatorDefault, fmt_desc_, (__bridge CFDictionaryRef)decSpec,
            (__bridge CFDictionaryRef)pbAttrs, &cb, &session_);
    }
    if (status != noErr || !session_) {
        reset_session();
        return false;
    }

    VTSessionSetProperty(session_, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    params_dirty_ = false;
    return true;
}

CVPixelBufferRef MacVTDecoder::decode_to_pixel_buffer(const uint8_t* annexb_data, size_t len) {
    std::lock_guard<std::mutex> lk(mu_);
    auto nals = split_annexb(annexb_data, len);
    if (nals.empty()) return nullptr;

    std::vector<uint8_t> avcc_payload;
    avcc_payload.reserve(len + 16);

    for (const auto& n : nals) {
        if (n.len == 0) continue;
        auto trimmed_len = [&]() -> size_t {
            size_t plen = n.len;
            while (plen > 1 && n.ptr[plen - 1] == 0x00) {
                --plen;
            }
            return plen;
        };
        if (codec_ == VideoCodec::H264) {
            uint8_t ntype = n.ptr[0] & 0x1F;
            if (ntype == 7) {
                size_t plen = trimmed_len();
                if (sps_.size() != plen || std::memcmp(sps_.data(), n.ptr, plen) != 0) {
                    sps_.assign(n.ptr, n.ptr + plen);
                    params_dirty_ = true;
                }
                continue;
            }
            if (ntype == 8) {
                size_t plen = trimmed_len();
                if (pps_.size() != plen || std::memcmp(pps_.data(), n.ptr, plen) != 0) {
                    pps_.assign(n.ptr, n.ptr + plen);
                    params_dirty_ = true;
                }
                continue;
            }
            if (ntype == 9 || ntype == 6) continue; // Skip AUD/SEI
        } else {
            uint8_t ntype = (n.ptr[0] >> 1) & 0x3F;
            if (ntype == 32) {
                size_t plen = trimmed_len();
                if (vps_.size() != plen || std::memcmp(vps_.data(), n.ptr, plen) != 0) {
                    vps_.assign(n.ptr, n.ptr + plen);
                    params_dirty_ = true;
                }
                continue;
            }
            if (ntype == 33) {
                size_t plen = trimmed_len();
                if (sps_.size() != plen || std::memcmp(sps_.data(), n.ptr, plen) != 0) {
                    sps_.assign(n.ptr, n.ptr + plen);
                    params_dirty_ = true;
                }
                continue;
            }
            if (ntype == 34) {
                size_t plen = trimmed_len();
                if (pps_.size() != plen || std::memcmp(pps_.data(), n.ptr, plen) != 0) {
                    pps_.assign(n.ptr, n.ptr + plen);
                    params_dirty_ = true;
                }
                continue;
            }
            if (ntype == 35 || ntype == 39 || ntype == 40) continue; // Skip AUD/SEI
        }

        uint32_t be_len = htonl(static_cast<uint32_t>(n.len));
        const uint8_t* lbytes = reinterpret_cast<const uint8_t*>(&be_len);
        avcc_payload.insert(avcc_payload.end(), lbytes, lbytes + 4);
        avcc_payload.insert(avcc_payload.end(), n.ptr, n.ptr + n.len);
    }

    if (params_dirty_ || !session_) {
        if (!rebuild_format_and_session()) return nullptr;
    }
    if (avcc_payload.empty() || !session_ || !fmt_desc_) return nullptr;

    CMBlockBufferRef block_buf = nullptr;
    OSStatus st = CMBlockBufferCreateWithMemoryBlock(
        kCFAllocatorDefault, nullptr, avcc_payload.size(),
        kCFAllocatorDefault, nullptr, 0, avcc_payload.size(), 0, &block_buf);
    if (st != noErr || !block_buf) return nullptr;
    st = CMBlockBufferReplaceDataBytes(avcc_payload.data(), block_buf, 0, avcc_payload.size());
    if (st != noErr) {
        CFRelease(block_buf);
        return nullptr;
    }

    CMSampleBufferRef sample_buf = nullptr;
    const size_t sample_size = avcc_payload.size();
    st = CMSampleBufferCreateReady(
        kCFAllocatorDefault, block_buf, fmt_desc_, 1, 0, nullptr, 1, &sample_size, &sample_buf);
    CFRelease(block_buf);
    if (st != noErr || !sample_buf) return nullptr;

    if (latest_pb_) {
        CVPixelBufferRelease(latest_pb_);
        latest_pb_ = nullptr;
    }

    VTDecodeInfoFlags info_flags = 0;
    // Synchronous decode (decodeFlags = 0) ensures zero buffering delay and safe avcc_payload lifetime
    st = VTDecompressionSessionDecodeFrame(session_, sample_buf, 0, nullptr, &info_flags);
    if ((st == kVTInvalidSessionErr || st == kVTVideoDecoderMalfunctionErr) && rebuild_format_and_session()) {
        st = VTDecompressionSessionDecodeFrame(session_, sample_buf, 0, nullptr, &info_flags);
    }
    CFRelease(sample_buf);
    if (st != noErr) return nullptr;

    CVPixelBufferRef out = latest_pb_;
    latest_pb_ = nullptr;
    return out; // Already retained
}

// ============================================================================
// MacVTEncoder
// ============================================================================
MacVTEncoder::~MacVTEncoder() {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();
}

void MacVTEncoder::cleanup() {
    if (session_) {
        VTCompressionSessionCompleteFrames(session_, kCMTimeInvalid);
        VTCompressionSessionInvalidate(session_);
        CFRelease(session_);
        session_ = nullptr;
    }
}

bool MacVTEncoder::init(uint32_t width, uint32_t height, uint32_t fps,
                        uint32_t bitrate_kbps, VideoCodec codec, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();
    width_ = width & ~1u;
    height_ = height & ~1u;
    if (width_ == 0 || height_ == 0) return false;
    fps_ = fps > 0 ? fps : 60;
    codec_ = codec;
    frame_pts_ = 0;
    force_idr_ = true;

    CMVideoCodecType ctype = (codec == VideoCodec::HEVC) ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
    OSStatus st = noErr;
    @autoreleasepool {
        NSDictionary* srcAttrs = @{
            (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (__bridge NSString*)kCVPixelBufferWidthKey: @(width_),
            (__bridge NSString*)kCVPixelBufferHeightKey: @(height_),
            (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}
        };
        st = VTCompressionSessionCreate(
            kCFAllocatorDefault, static_cast<int32_t>(width_), static_cast<int32_t>(height_),
            ctype, nullptr, (__bridge CFDictionaryRef)srcAttrs, nullptr,
            &MacVTEncoder::vt_encode_callback, this, &session_);
    }
    if (st != noErr || !session_) return false;

    VTSessionSetProperty(session_, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    int br = static_cast<int>(bitrate_kbps) * 1000;
    CFNumberRef brNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &br);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_AverageBitRate, brNum);
    CFRelease(brNum);

    int fpsInt = static_cast<int>(fps_);
    CFNumberRef fpsNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &fpsInt);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_ExpectedFrameRate, fpsNum);
    CFRelease(fpsNum);

    int gop = static_cast<int>(fps_ * 4);
    CFNumberRef gopNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &gop);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_MaxKeyFrameInterval, gopNum);
    CFRelease(gopNum);

    double gopDur = 4.0;
    CFNumberRef gopDurNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &gopDur);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, gopDurNum);
    CFRelease(gopDurNum);

    VTSessionSetProperty(session_, kVTCompressionPropertyKey_ProfileLevel,
                         (codec == VideoCodec::HEVC)
                             ? kVTProfileLevel_HEVC_Main_AutoLevel
                             : kVTProfileLevel_H264_Main_AutoLevel);
    VTCompressionSessionPrepareToEncodeFrames(session_);

    encoder_name_ = (codec == VideoCodec::HEVC) ? "VideoToolbox-HEVC" : "VideoToolbox-H264";
    return true;
}

void MacVTEncoder::force_keyframe() {
    force_idr_ = true;
}

void MacVTEncoder::vt_encode_callback(void* outputCallbackRefCon,
                                      void*,
                                      OSStatus status,
                                      VTEncodeInfoFlags,
                                      CMSampleBufferRef sampleBuffer) {
    if (status != noErr || !sampleBuffer) return;
    auto* self = static_cast<MacVTEncoder*>(outputCallbackRefCon);

    bool is_key = true;
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFDictionaryRef dict = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachments, 0));
        const void* notSyncVal = nullptr;
        if (dict && CFDictionaryGetValueIfPresent(dict, kCMSampleAttachmentKey_NotSync, &notSyncVal) &&
            notSyncVal && CFGetTypeID(notSyncVal) == CFBooleanGetTypeID()) {
            if (CFBooleanGetValue(static_cast<CFBooleanRef>(notSyncVal))) {
                is_key = false;
            }
        }
    }

    std::vector<uint8_t> annexb;
    static constexpr uint8_t kStartCode[4] = {0, 0, 0, 1};

    if (is_key) {
        CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sampleBuffer);
        if (fmt) {
            size_t count = 0;
            if (self->codec_ == VideoCodec::H264) {
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, nullptr, nullptr, &count, nullptr);
                for (size_t i = 0; i < count; ++i) {
                    const uint8_t* ptr = nullptr;
                    size_t sz = 0;
                    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &ptr, &sz, nullptr, nullptr) == noErr && ptr) {
                        annexb.insert(annexb.end(), kStartCode, kStartCode + 4);
                        annexb.insert(annexb.end(), ptr, ptr + sz);
                    }
                }
            } else {
                CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, 0, nullptr, nullptr, &count, nullptr);
                for (size_t i = 0; i < count; ++i) {
                    const uint8_t* ptr = nullptr;
                    size_t sz = 0;
                    if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, i, &ptr, &sz, nullptr, nullptr) == noErr && ptr) {
                        annexb.insert(annexb.end(), kStartCode, kStartCode + 4);
                        annexb.insert(annexb.end(), ptr, ptr + sz);
                    }
                }
            }
        }
    }

    CMBlockBufferRef data_buf = CMSampleBufferGetDataBuffer(sampleBuffer);
    if (!data_buf) return;
    size_t total_len = CMBlockBufferGetDataLength(data_buf);
    if (total_len == 0) return;

    std::vector<uint8_t> non_contig;
    const uint8_t* data_bytes = nullptr;
    if (CMBlockBufferIsRangeContiguous(data_buf, 0, total_len)) {
        size_t len_at_offset = 0;
        char* data_ptr = nullptr;
        if (CMBlockBufferGetDataPointer(data_buf, 0, &len_at_offset, nullptr, &data_ptr) != noErr ||
            !data_ptr || len_at_offset < total_len) {
            return;
        }
        data_bytes = reinterpret_cast<const uint8_t*>(data_ptr);
    } else {
        non_contig.resize(total_len);
        if (CMBlockBufferCopyDataBytes(data_buf, 0, total_len, non_contig.data()) != noErr) {
            return;
        }
        data_bytes = non_contig.data();
    }

    size_t off = 0;
    while (off + 4 <= total_len) {
        uint32_t be_len = 0;
        std::memcpy(&be_len, data_bytes + off, 4);
        uint32_t nal_len = ntohl(be_len);
        off += 4;
        if (off + nal_len > total_len) break;
        annexb.insert(annexb.end(), kStartCode, kStartCode + 4);
        annexb.insert(annexb.end(), data_bytes + off, data_bytes + off + nal_len);
        off += nal_len;
    }

    self->pending_pkt_.data = std::move(annexb);
    self->pending_pkt_.is_keyframe = is_key;
    self->pending_pkt_.codec = self->codec_;
    self->has_pending_pkt_ = !self->pending_pkt_.data.empty();
}

bool MacVTEncoder::encode(const CapturedFrame& frame, EncodedPacket& out_pkt) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!session_ || !frame.bgra_data) return false;

    @autoreleasepool {
        CVPixelBufferRef pb = nullptr;
        CVReturn cvr = kCVReturnError;
        CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(session_);
        if (pool) {
            cvr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
        }
        if (cvr != kCVReturnSuccess || !pb) {
            NSDictionary* attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}};
            cvr = CVPixelBufferCreate(kCFAllocatorDefault, width_, height_,
                                      kCVPixelFormatType_32BGRA,
                                      (__bridge CFDictionaryRef)attrs, &pb);
        }
        if (cvr != kCVReturnSuccess || !pb) return false;

        CVPixelBufferLockBaseAddress(pb, 0);
        uint8_t* dst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pb));
        size_t dst_stride = CVPixelBufferGetBytesPerRow(pb);
        size_t copy_bytes = std::min<size_t>(dst_stride, frame.stride);
        for (uint32_t y = 0; y < height_; ++y) {
            std::memcpy(dst + y * dst_stride, frame.bgra_data + y * frame.stride, copy_bytes);
        }
        CVPixelBufferUnlockBaseAddress(pb, 0);

        NSDictionary* frameProps = nil;
        if (force_idr_.exchange(false)) {
            frameProps = @{(__bridge NSString*)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES};
        }

        has_pending_pkt_ = false;
        CMTime pts = CMTimeMake(frame_pts_++, static_cast<int32_t>(fps_));
        CMTime dur = CMTimeMake(1, static_cast<int32_t>(fps_));
        OSStatus st = VTCompressionSessionEncodeFrame(
            session_, pb, pts, dur, (__bridge CFDictionaryRef)frameProps, nullptr, nullptr);
        CVPixelBufferRelease(pb);
        if (st != noErr) return false;

        VTCompressionSessionCompleteFrames(session_, pts);
        if (!has_pending_pkt_) return false;
        out_pkt = std::move(pending_pkt_);
        out_pkt.capture_ts_us = frame.capture_ts_us;
        has_pending_pkt_ = false;
        return true;
    }
}

} // namespace novadesk
