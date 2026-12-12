#include "mac_videotoolbox.hpp"

#import <Foundation/Foundation.h>
#include <algorithm>
#include <arpa/inet.h>
#include <cstring>

#ifndef kCMVideoCodecType_AV1
#define kCMVideoCodecType_AV1 ((CMVideoCodecType)'av01')
#endif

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

// Parse AV1 OBU units to extract Sequence Header (obu_type == 1) for av1C atom.
bool extract_av1_seq_hdr_obu(const uint8_t* data, size_t len, std::vector<uint8_t>& out_seq_obu) {
    size_t pos = 0;
    while (pos < len) {
        size_t obu_start = pos;
        uint8_t hdr = data[pos++];
        uint8_t obu_type = (hdr >> 3) & 0x0F;
        bool has_ext = ((hdr >> 2) & 0x01) != 0;
        bool has_size = ((hdr >> 1) & 0x01) != 0;
        if (has_ext) {
            if (pos >= len) break;
            ++pos;
        }
        size_t payload_size = 0;
        if (has_size) {
            uint32_t shift = 0;
            bool ok = false;
            for (int i = 0; i < 8 && pos < len; ++i) {
                uint8_t b = data[pos++];
                payload_size |= static_cast<size_t>(b & 0x7F) << shift;
                if ((b & 0x80) == 0) {
                    ok = true;
                    break;
                }
                shift += 7;
            }
            if (!ok || pos + payload_size > len) break;
        } else {
            payload_size = len - pos;
        }
        size_t obu_end = pos + payload_size;
        if (obu_type == 1) { // OBU_SEQUENCE_HEADER
            out_seq_obu.assign(data + obu_start, data + obu_end);
            return true;
        }
        pos = obu_end;
    }
    return false;
}

// Probe approximate AV1 frame dimensions from Sequence Header OBU bit-stream defaults if needed,
// using safe 1920x1080 container hint (VideoToolbox overrides dimensions from actual frame OBU).
CMVideoFormatDescriptionRef create_av1_format_desc(const std::vector<uint8_t>& seq_obu) {
    if (seq_obu.empty()) return nullptr;
    std::vector<uint8_t> av1c;
    av1c.reserve(4 + seq_obu.size());
    av1c.push_back(0x81); // marker=1, version=1
    av1c.push_back(0x00); // seq_profile=0, seq_level_idx_0=0
    av1c.push_back(0x0C); // tier=0, high_bitdepth=0, twelve_bit=0, chroma_subsampling_x=1,y=1
    av1c.push_back(0x00);
    av1c.insert(av1c.end(), seq_obu.begin(), seq_obu.end());

    CMVideoFormatDescriptionRef fmt = nullptr;
    @autoreleasepool {
        NSData* av1cData = [NSData dataWithBytes:av1c.data() length:av1c.size()];
        NSDictionary* exts = @{
            (__bridge NSString*)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms: @{
                @"av1C": av1cData
            }
        };
        if (CMVideoFormatDescriptionCreate(
                kCFAllocatorDefault, kCMVideoCodecType_AV1,
                1920, 1080, (__bridge CFDictionaryRef)exts, &fmt) != noErr) {
            fmt = nullptr;
        }
    }
    return fmt;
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
    if (session_) {
        VTDecompressionSessionWaitForAsynchronousFrames(session_);
        VTDecompressionSessionInvalidate(session_);
        CFRelease(session_);
        session_ = nullptr;
    }
    if (latest_pb_) {
        CVPixelBufferRelease(latest_pb_);
        latest_pb_ = nullptr;
    }
    if (fmt_desc_) {
        CFRelease(fmt_desc_);
        fmt_desc_ = nullptr;
    }
}

bool MacVTDecoder::init(VideoCodec codec) {
    return init(codec, false, false);
}

bool MacVTDecoder::init(VideoCodec codec, bool hdr10, bool yuv444) {
    std::lock_guard<std::mutex> lk(mu_);
    reset_session();
    vps_.clear();
    sps_.clear();
    pps_.clear();
    av1_seq_obu_.clear();
    params_dirty_ = false;
    codec_ = codec;
    hdr10_ = hdr10;
    yuv444_ = yuv444;
    return true;
}

void MacVTDecoder::vt_output_callback(void* decompressionOutputRefCon,
                                      void*,
                                      OSStatus status,
                                      VTDecodeInfoFlags flags,
                                      CVImageBufferRef imageBuffer,
                                      CMTime,
                                      CMTime) {
    if (status != noErr || (flags & kVTDecodeInfo_FrameDropped) || !imageBuffer) return;
    auto* self = static_cast<MacVTDecoder*>(decompressionOutputRefCon);
    if (self->latest_pb_) {
        CVPixelBufferRelease(self->latest_pb_);
    }
    self->latest_pb_ = CVPixelBufferRetain(imageBuffer);
}

bool MacVTDecoder::rebuild_format_and_session() {
    if (codec_ == VideoCodec::AV1) {
        if (av1_seq_obu_.empty()) return false;
    } else {
        if (sps_.empty() || pps_.empty()) return false;
        if (codec_ == VideoCodec::HEVC && vps_.empty()) return false;
    }

    reset_session();

    OSStatus status = noErr;
    if (codec_ == VideoCodec::AV1) {
        fmt_desc_ = create_av1_format_desc(av1_seq_obu_);
        status = fmt_desc_ ? noErr : paramErr;
    } else if (codec_ == VideoCodec::H264) {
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

    OSType target_cv_fmt = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    // Main10 is a bit depth, independent of PQ. Preserve a 10-bit SDR
    // source where available. The wire HDR flag selects the Metal transfer.
    int bit_depth = 8;
    CFTypeRef bits = CMFormatDescriptionGetExtension(fmt_desc_, kCMFormatDescriptionExtension_BitsPerComponent);
    if (bits && CFGetTypeID(bits) == CFNumberGetTypeID()) {
        CFNumberGetValue(static_cast<CFNumberRef>(bits), kCFNumberIntType, &bit_depth);
    }
    if (hdr10_ || (bit_depth == 10 && !yuv444_)) {
        target_cv_fmt = kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
    } else if (yuv444_) {
        // Requesting 32BGRA preserves full 4:4:4 chroma fidelity in Metal without planar subsampling.
        target_cv_fmt = kCVPixelFormatType_32BGRA;
    }

    auto create_with_fmt = [&](OSType cvfmt) -> OSStatus {
        @autoreleasepool {
            NSDictionary* decSpec = @{
                (__bridge NSString*)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES
            };
            NSDictionary* pbAttrs = @{
                (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey: @(cvfmt),
                (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey: @YES,
                (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}
            };

            VTDecompressionOutputCallbackRecord cb{};
            cb.decompressionOutputCallback = &MacVTDecoder::vt_output_callback;
            cb.decompressionOutputRefCon = this;

            return VTDecompressionSessionCreate(
                kCFAllocatorDefault, fmt_desc_, (__bridge CFDictionaryRef)decSpec,
                (__bridge CFDictionaryRef)pbAttrs, &cb, &session_);
        }
    };

    status = create_with_fmt(target_cv_fmt);
    if ((status != noErr || !session_) && target_cv_fmt != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
        if (session_) {
            VTDecompressionSessionInvalidate(session_);
            CFRelease(session_);
            session_ = nullptr;
        }
        status = create_with_fmt(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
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
    if (!annexb_data || len == 0) return nullptr;

    std::vector<uint8_t> avcc_payload;
    if (codec_ == VideoCodec::AV1) {
        std::vector<uint8_t> new_seq;
        if (extract_av1_seq_hdr_obu(annexb_data, len, new_seq) && new_seq != av1_seq_obu_) {
            av1_seq_obu_ = std::move(new_seq);
            params_dirty_ = true;
        }
        avcc_payload.assign(annexb_data, annexb_data + len);
    } else {
        auto nals = split_annexb(annexb_data, len);
        if (nals.empty()) return nullptr;
        avcc_payload.reserve(len + 16);
        for (const auto& n : nals) {
            if (n.len == 0) continue;
            const bool h264 = codec_ == VideoCodec::H264;
            const uint8_t type = h264 ? (n.ptr[0] & 0x1F) : ((n.ptr[0] >> 1) & 0x3F);
            std::vector<uint8_t>* parameter = nullptr;
            if (!h264 && type == 32) parameter = &vps_;
            if (type == (h264 ? 7 : 33)) parameter = &sps_;
            if (type == (h264 ? 8 : 34)) parameter = &pps_;
            if (parameter) {
                size_t length = n.len;
                while (length > 1 && n.ptr[length - 1] == 0) --length;
                if (parameter->size() != length || std::memcmp(parameter->data(), n.ptr, length) != 0) {
                    parameter->assign(n.ptr, n.ptr + length);
                    params_dirty_ = true;
                }
                continue;
            }
            // Access unit delimiters and supplemental enhancement information.
            if (h264 ? (type == 9 || type == 6) : (type == 35 || type == 39 || type == 40)) continue;

            uint32_t be_len = htonl(static_cast<uint32_t>(n.len));
            const uint8_t* lbytes = reinterpret_cast<const uint8_t*>(&be_len);
            avcc_payload.insert(avcc_payload.end(), lbytes, lbytes + 4);
            avcc_payload.insert(avcc_payload.end(), n.ptr, n.ptr + n.len);
        }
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
    if (st == kVTInvalidSessionErr || st == kVTVideoDecoderMalfunctionErr) {
        // The replacement session has no references. Let the decode queue
        // request a sync frame, never retry an arbitrary delta on an empty DPB.
        reset_session();
    }
    CFRelease(sample_buf);
    if (st != noErr || (info_flags & kVTDecodeInfo_FrameDropped)) return nullptr;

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
                        uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw) {
    VideoEncodeConfig cfg{};
    cfg.width = width;
    cfg.height = height;
    cfg.fps = fps;
    cfg.bitrate_kbps = bitrate_kbps;
    cfg.codec = codec;
    cfg.prefer_hw = prefer_hw;
    return init(cfg);
}

bool MacVTEncoder::init(const VideoEncodeConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();
    width_ = cfg.width & ~1u;
    height_ = cfg.height & ~1u;
    if (width_ == 0 || height_ == 0) return false;
    fps_ = cfg.fps > 0 ? cfg.fps : 60;
    codec_ = (cfg.codec == VideoCodec::AV1) ? VideoCodec::HEVC : cfg.codec;
    main10_ = (cfg.color_depth == ColorDepth::BIT10_HDR && codec_ == VideoCodec::HEVC);
    frame_pts_ = 0;
    force_idr_ = true;
    direct_capture_ = true;
    constrain_rate_ = cfg.rc_mode == RateControlMode::CBR;

    CMVideoCodecType ctype = (codec_ == VideoCodec::HEVC) ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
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
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_AllowOpenGOP, kCFBooleanFalse);
    // ScreenCaptureKit supplies an SDR desktop, even when using HEVC Main10.
    // Keep RGB conversion and the signalled stream matrix in agreement.
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2);
    VTSessionSetProperty(session_, kVTCompressionPropertyKey_TransferFunction, kCVImageBufferTransferFunction_ITU_R_709_2);
    if (!apply_bitrate_locked(cfg.bitrate_kbps)) {
        cleanup();
        return false;
    }
    @autoreleasepool {
        constexpr unsigned gop_seconds = 2;
        VTSessionSetProperty(session_, kVTCompressionPropertyKey_ExpectedFrameRate,
                             (__bridge CFNumberRef)@(fps_));
        VTSessionSetProperty(session_, kVTCompressionPropertyKey_MaxKeyFrameInterval,
                             (__bridge CFNumberRef)@(fps_ * gop_seconds));
        VTSessionSetProperty(session_, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration,
                             (__bridge CFNumberRef)@(static_cast<double>(gop_seconds)));
    }

    CFStringRef prof = (codec_ == VideoCodec::HEVC)
                           ? (main10_ ? kVTProfileLevel_HEVC_Main10_AutoLevel : kVTProfileLevel_HEVC_Main_AutoLevel)
                           : kVTProfileLevel_H264_Main_AutoLevel;
    if (VTSessionSetProperty(session_, kVTCompressionPropertyKey_ProfileLevel, prof) != noErr && main10_) {
        main10_ = false;
        VTSessionSetProperty(session_, kVTCompressionPropertyKey_ProfileLevel,
                             kVTProfileLevel_HEVC_Main_AutoLevel);
    }
    if (VTCompressionSessionPrepareToEncodeFrames(session_) != noErr) {
        cleanup();
        return false;
    }

    encoder_name_ = (codec_ == VideoCodec::HEVC)
                        ? (main10_ ? "VideoToolbox-HEVC-Main10-SDR" : "VideoToolbox-HEVC")
                        : "VideoToolbox-H264";
    return true;
}

bool MacVTEncoder::set_bitrate(uint32_t bitrate_kbps) {
    std::lock_guard<std::mutex> lk(mu_);
    return session_ && apply_bitrate_locked(bitrate_kbps);
}

bool MacVTEncoder::apply_bitrate_locked(uint32_t bitrate_kbps) {
    @autoreleasepool {
        const auto bits = std::clamp<uint32_t>(bitrate_kbps, 1000u, 200000u) * 1000u;
        if (VTSessionSetProperty(session_, kVTCompressionPropertyKey_AverageBitRate,
                                 (__bridge CFNumberRef)@(bits)) != noErr) return false;
        if (constrain_rate_) {
            // Leave a small burst allowance for sync frames on CBR sessions.
            NSArray* limits = @[@(bits / 8.0 * 1.15), @(1.0)];
            VTSessionSetProperty(session_, kVTCompressionPropertyKey_DataRateLimits,
                                 (__bridge CFArrayRef)limits);
        }
        return true;
    }
}

void MacVTEncoder::force_keyframe() {
    force_idr_ = true;
}

void MacVTEncoder::vt_encode_callback(void* outputCallbackRefCon,
                                      void*,
                                      OSStatus status,
                                      VTEncodeInfoFlags flags,
                                      CMSampleBufferRef sampleBuffer) {
    if (status != noErr || (flags & kVTEncodeInfo_FrameDropped) || !sampleBuffer) return;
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

    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sampleBuffer);
    if (!fmt) return;
    const bool h264 = self->codec_ == VideoCodec::H264;
    auto parameter_set = h264 ? CMVideoFormatDescriptionGetH264ParameterSetAtIndex
                              : CMVideoFormatDescriptionGetHEVCParameterSetAtIndex;
    size_t count = 0;
    int length_bytes = 0;
    if (parameter_set(fmt, 0, nullptr, nullptr, &count, &length_bytes) != noErr ||
        length_bytes <= 0 || length_bytes > 4) return;
    if (is_key) {
        // Every sync packet must be independently decodable after a reset.
        if (count < (h264 ? 2u : 3u)) return;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* ptr = nullptr;
            size_t sz = 0;
            if (parameter_set(fmt, i, &ptr, &sz, nullptr, nullptr) != noErr || !ptr || !sz) return;
            annexb.insert(annexb.end(), kStartCode, kStartCode + 4);
            annexb.insert(annexb.end(), ptr, ptr + sz);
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
    while (off < total_len) {
        if (total_len - off < static_cast<size_t>(length_bytes)) return;
        uint32_t nal_len = 0;
        for (int i = 0; i < length_bytes; ++i) {
            nal_len = (nal_len << 8) | data_bytes[off++];
        }
        if (!nal_len || nal_len > total_len - off) return;
        annexb.insert(annexb.end(), kStartCode, kStartCode + 4);
        annexb.insert(annexb.end(), data_bytes + off, data_bytes + off + nal_len);
        off += nal_len;
    }

    self->pending_pkt_.data = std::move(annexb);
    self->pending_pkt_.is_keyframe = is_key;
    self->pending_pkt_.codec = self->codec_;
    // ColorDepth currently carries HDR transfer intent on the wire. The
    // bit depth itself is described by the HEVC sequence parameter set.
    self->pending_pkt_.color_depth = ColorDepth::BIT8_SDR;
    self->has_pending_pkt_ = !self->pending_pkt_.data.empty();
}

// Return a retained, encoder-owned buffer when a native surface isn't
// accepted. Lock the source only for this fallback and copy active pixels,
// never row padding or bytes outside an odd-sized capture.
static CVPixelBufferRef copy_bgra(VTCompressionSessionRef session, const CapturedFrame& frame,
                                  CVPixelBufferRef native, uint32_t width, uint32_t height) {
    CVPixelBufferRef dst = nullptr;
    CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(session);
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &dst) != kCVReturnSuccess || !dst) {
        NSDictionary* attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}};
        if (CVPixelBufferCreate(kCFAllocatorDefault, width, height, kCVPixelFormatType_32BGRA,
                                (__bridge CFDictionaryRef)attrs, &dst) != kCVReturnSuccess || !dst) return nullptr;
    }
    if (CVPixelBufferGetPixelFormatType(dst) != kCVPixelFormatType_32BGRA ||
        CVPixelBufferGetWidth(dst) != width || CVPixelBufferGetHeight(dst) != height ||
        CVPixelBufferLockBaseAddress(dst, 0) != kCVReturnSuccess) {
        CVPixelBufferRelease(dst);
        return nullptr;
    }
    const bool locked = native && CVPixelBufferLockBaseAddress(native, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess;
    const auto* src = locked ? static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(native)) : frame.bgra_data;
    auto* pixels = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(dst));
    const size_t src_stride = locked ? CVPixelBufferGetBytesPerRow(native) : frame.stride;
    const size_t dst_stride = CVPixelBufferGetBytesPerRow(dst);
    const size_t bytes = static_cast<size_t>(width) * 4;
    const bool ok = src && pixels && src_stride >= bytes && dst_stride >= bytes;
    if (ok) {
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(pixels + y * dst_stride, src + y * src_stride, bytes);
        }
    }
    if (locked) CVPixelBufferUnlockBaseAddress(native, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferUnlockBaseAddress(dst, 0);
    if (!ok) {
        CVPixelBufferRelease(dst);
        return nullptr;
    }
    return dst;
}

bool MacVTEncoder::encode(const CapturedFrame& frame, EncodedPacket& out_pkt) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!session_ || frame.width < width_ || frame.height < height_) return false;

    @autoreleasepool {
        auto native = static_cast<CVPixelBufferRef>(frame.native_pixel_buffer);
        if (native && (CVPixelBufferGetPixelFormatType(native) != kCVPixelFormatType_32BGRA ||
                       CVPixelBufferGetWidth(native) != frame.width ||
                       CVPixelBufferGetHeight(native) != frame.height ||
                       CVPixelBufferGetBytesPerRow(native) < static_cast<size_t>(frame.width) * 4)) {
            native = nullptr;
        }
        if (!native && !frame.bgra_data) return false;
        const bool direct = direct_capture_ && native && frame.width == width_ && frame.height == height_;
        CVPixelBufferRef pb = direct ? CVPixelBufferRetain(native)
                                     : copy_bgra(session_, frame, native, width_, height_);
        if (!pb) return false;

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
        if (st != noErr || VTCompressionSessionCompleteFrames(session_, pts) != noErr || !has_pending_pkt_) {
            // An undelivered coded picture can poison all subsequent deltas.
            // Retry on the next capture using the encoder's own pool.
            if (direct) direct_capture_ = false;
            force_idr_ = true;
            return false;
        }
        out_pkt = std::move(pending_pkt_);
        out_pkt.capture_ts_us = frame.capture_ts_us;
        has_pending_pkt_ = false;
        return true;
    }
}

} // namespace novadesk
